"""Offline discovery and source-lock regressions. Does not fetch tools or run native code."""
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
import zipfile
from unittest.mock import call, patch

from homebrew.bands import ENTRY, TEXT

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import mips
import aot
import overlays
import rsp
import emit
import bootstrap_aot
import bootstrap_gpu
import client
from checkpoint import Checkpoint
from bootstrap_aot import LOCK, validate_sources


def analyze(*words):
    return mips.discover(ENTRY, struct.pack(f">{len(words)}I", *words))


class Discovery(unittest.TestCase):
    def test_parallel_preparation_stops_queued_compiles_on_failure(self):
        from threading import Event

        units = [Path(f"resident_{i}.cpp") for i in range(24)]
        started = []
        last = Event()

        def compile_unit(compiler, spec, unit, *args):
            started.append(unit)
            if unit == units[0]:
                # Ordered result collection is blocked behind this slower unit.
                last.wait(0.25)
                return Path("first.obj")
            if unit == units[-1]:
                last.set()
            raise subprocess.TimeoutExpired(["c++", str(unit)], 600)

        with tempfile.TemporaryDirectory() as tmp, patch.object(aot, "CACHE", Path(tmp)), \
                patch.object(aot, "generate", return_value=units), \
                patch.object(aot, "native_unit", side_effect=compile_unit):
            with self.assertRaises(subprocess.TimeoutExpired) as failure:
                aot.prepare("c++", {}, ENTRY, TEXT, {}, {}, {}, b"", None, None)
            self.assertEqual(failure.exception.cmd[0], "c++")
            self.assertLessEqual(len(started), 4)
            self.assertFalse(any(Path(tmp).iterdir()))

    def test_host_sdk_does_not_invalidate_cpu_units(self):
        expected = bootstrap_aot.toolchain_lock()
        data = json.loads(LOCK.read_bytes())
        with tempfile.TemporaryDirectory() as tmp, patch.object(bootstrap_aot, "LOCK", Path(tmp)/"lock.json"):
            data["achievements"]["adapter"]["commit"] = "0" * 40
            bootstrap_aot.LOCK.write_text(json.dumps(data))
            self.assertEqual(bootstrap_aot.toolchain_lock(), expected)
            data["n64recomp_sources"][0]["commit"] = "0" * 40
            bootstrap_aot.LOCK.write_text(json.dumps(data))
            self.assertNotEqual(bootstrap_aot.toolchain_lock(), expected)

    def test_achievements_follow_interactive_sessions_only(self):
        with patch.object(aot, "WIN", True), patch.object(aot, "INSTALLED", True):
            self.assertTrue(aot.achievements_enabled(True, None))
            self.assertFalse(aot.achievements_enabled(False, None))
            self.assertFalse(aot.achievements_enabled(True, False))

    @patch("client.select_compiler")
    @patch("client.find_build_tools")
    def test_launcher_prepares_the_interactive_variant_without_shell_paths(self, _tools, _compiler):
        with tempfile.TemporaryDirectory() as tmp, patch.object(client, "ensure") as ensure, \
                patch.object(aot, "run_passes",
                             return_value=(0, dict(passes=3, execution=dict(reason="instruction limit")))) as run:
            rom = Path(tmp) / "Tést & %PATH% !.z64"
            rom.write_bytes(b"test")
            with patch.dict(os.environ, N64_NATIVE_ROM=str(rom), N64_NATIVE_ACTION="prepare", N64_NATIVE_PIF=""):
                self.assertEqual(client.main(), 0)
                discovery, prepared = run.call_args_list
                self.assertEqual(discovery.args, ("run", rom))
                self.assertFalse(discovery.kwargs["publish_save"] or "play" in discovery.kwargs)
                self.assertEqual(prepared, call("prepare", rom, pif=None, ipl3=True, original_gpu=True, play=True))
                self.assertEqual(ensure.call_count, 3)
                # A session never starts discovery on its own.
                run.reset_mock()
                os.environ["N64_NATIVE_ACTION"] = "run"
                self.assertEqual(client.main(), 0)
                run.assert_called_once_with("run", rom, pif=None, ipl3=True, original_gpu=True, play=True)
                ensure.reset_mock()
                os.environ["N64_NATIVE_ACTION"] = "unknown"
                with self.assertRaises(ValueError):
                    client.main()
                ensure.assert_not_called()

    @patch("client.ensure")
    @patch("client.select_compiler")
    @patch("client.find_build_tools")
    def test_launcher_only_recovers_from_guest_timeout(self, _tools, _compiler, _ensure):
        with tempfile.TemporaryDirectory() as tmp:
            rom = Path(tmp) / "test.z64"
            rom.write_bytes(b"test")
            with patch.dict(os.environ, N64_NATIVE_ROM=str(rom), N64_NATIVE_ACTION="prepare", N64_NATIVE_PIF=""), \
                    patch.object(aot, "run_passes") as run:
                for cmd in ([Path("clang-cl.exe"), "/c", "resident_0.cpp"],
                            [emit.GENERATOR, "recomp.toml"], [aot.CLI, "inspect", rom]):
                    with self.subTest(cmd=cmd):
                        run.reset_mock()
                        failure = subprocess.TimeoutExpired(cmd, 600)
                        run.side_effect = [failure, (0, {})]
                        with self.assertRaises(subprocess.TimeoutExpired) as raised:
                            client.main()
                        self.assertIs(raised.exception, failure)
                        run.assert_called_once()
                run.reset_mock()
                probe = [Path(tmp) / aot.BINARY, "--steps", "800000000"]
                run.side_effect = [subprocess.TimeoutExpired(probe, 260), (0, {})]
                self.assertEqual(client.main(), 0)
                self.assertEqual(run.call_count, 2)
                self.assertEqual(run.call_args, call("prepare", rom, pif=None, ipl3=True, original_gpu=True, play=True))

    def test_pinned_llvm_rejects_changed_tools(self):
        import bootstrap_llvm
        with tempfile.TemporaryDirectory() as tmp, patch.object(bootstrap_llvm, "TOOLCHAINS", Path(tmp)/"out"), \
                patch.object(bootstrap_llvm, "host", return_value="windows-x64"):
            existing = Path(tmp)/"llvm"
            (existing/"bin").mkdir(parents=True)
            (existing/"lib/clang").mkdir(parents=True)
            tools = bootstrap_llvm.pins()["tools"]
            for name in tools:
                (existing/"bin"/name).write_bytes(name.encode())
            with self.assertRaisesRegex(ValueError, "do not match"):
                bootstrap_llvm.install(existing)
            self.assertFalse(bootstrap_llvm.prefix().exists())
            lock = bootstrap_llvm.pins()
            lock["hosts"]["windows-x64"]["tools"] = {
                name: bootstrap_llvm.digest(existing/"bin"/name) for name in tools}
            with patch.object(bootstrap_llvm, "pins", return_value=lock):
                target = bootstrap_llvm.install(existing)
                self.assertEqual(bootstrap_llvm.install(), target)
                (target/"bin/clang-cl.exe").write_bytes(b"changed")
                with self.assertRaisesRegex(ValueError, "Damaged compiler"):
                    bootstrap_llvm.install()

    @patch("client.shutil.which", return_value="tool")
    def test_launcher_reuses_verified_tools_only(self, which):
        with tempfile.TemporaryDirectory() as tmp, patch.object(bootstrap_gpu, "RECEIPT", Path(tmp)/"tools.json"), \
                patch.object(client.subprocess, "run") as run:
            client.ensure(bootstrap_gpu, lambda: {})
            self.assertEqual(run.call_count, 1)
            bootstrap_gpu.RECEIPT.write_text("{}", encoding="ascii")
            client.ensure(bootstrap_gpu, lambda: {})
            self.assertEqual(run.call_count, 1)
            client.ensure(bootstrap_gpu, lambda: {"different": True})
            self.assertEqual(run.call_count, 2)
            which.return_value = None
            with self.assertRaisesRegex(ValueError, "glslc"):
                client.ensure(bootstrap_gpu, lambda: {"different": True})
            self.assertEqual(run.call_count, 2)

    def test_posix_achievements_require_the_native_archive(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(aot, "WIN", False), \
                patch.object(aot, "INSTALLED", False), patch.object(aot, "RELEASE", Path(tmp)):
            root = Path(tmp)
            self.assertFalse(aot.achievements_enabled(True, None))
            header, library = root/"native_achievements.hpp", root/"libNativeAchievements.a"
            header.write_bytes(b"header")
            library.write_bytes(b"library")
            (root/"native-achievements.txt").write_text(
                "\n".join([str(header), aot.sha(header), str(library), aot.sha(library)]), encoding="utf-8")
            self.assertTrue(aot.achievements_enabled(True, None))
            self.assertFalse(aot.achievements_enabled(False, None))
            self.assertFalse(aot.achievements_enabled(True, False))
            self.assertEqual(aot.achievements_sdk()[:2], (root, library))
            library.write_bytes(b"corrupt")
            with self.assertRaisesRegex(ValueError, "SDK changed"):
                aot.achievements_sdk()

    def test_achievements_require_interactive_session_and_consistent_sdk(self):
        with self.assertRaisesRegex(ValueError, "requires --play"):
            aot.probe("run", Path("absent"), achievements=True)
        with self.assertRaisesRegex(ValueError, "single interactive pass"):
            aot.run_passes("run", Path("absent"), play=True, achievements=True, passes=2)
        with tempfile.TemporaryDirectory() as tmp, patch.object(aot, "WIN", True), patch.object(aot, "RELEASE", Path(tmp)):
            with self.assertRaisesRegex(ValueError, "NativeAchievements_DIR"):
                aot.achievements_sdk()
            root = Path(tmp)
            header, library = root/"native_achievements.hpp", root/"NativeAchievements.lib"
            header.write_bytes(b"header")
            library.write_bytes(b"library")
            (root/"native-achievements.txt").write_text(
                "\n".join([str(header), aot.sha(header), str(library), aot.sha(library)]), encoding="utf-8")
            folder, chosen, identity = aot.achievements_sdk()
            self.assertEqual((folder, chosen), (root, library))
            self.assertEqual(identity["adapter"], aot.sha(aot.ROOT/"src/runtime/achievements.hpp"))
            for file in (header, library):
                contents = file.read_bytes()
                file.write_bytes(b"different")
                with self.assertRaisesRegex(ValueError, "SDK changed"):
                    aot.achievements_sdk()
                file.write_bytes(contents)

    def test_resident_partition(self):
        blocks = {pc: mips.Block(pc, [], pc) for pc in (12, 4, 0, 8)}
        self.assertEqual(emit.resident_parts(blocks, {4}), {})
        self.assertEqual(emit.resident_parts(blocks, {4}, budget=1),
                         {0: 0, 4: 0, 8: 1, 12: 2})

        header = '#include "funcs.h"\n'
        a = "RECOMP_FUNC void span_a() {\n}\n"
        b = "RECOMP_FUNC void span_b() {\n}\n"
        owners = {"span_a": 1, "span_b": 0}
        groups = emit.split_spans(header + a + b, owners, 2)
        self.assertEqual(["".join(g) for g in groups], [header + b, header + a])
        for invalid in (a, a + a, a + b + b.replace("span_b", "span_c")):
            with self.assertRaisesRegex(ValueError, "N64Recomp span"):
                emit.split_spans(header + invalid, owners, 2)

    def test_portable_shader_header(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(bootstrap_gpu, "GPU", Path(tmp)), \
                patch.object(bootstrap_gpu, "WIN", False):
            header = Path(tmp) / "shaders/slangmosh.hpp"
            header.parent.mkdir()
            lock = {"original_gpu_shader_header_sha256": hashlib.sha256(b"verified").hexdigest()}
            with self.assertRaisesRegex(ValueError, "Missing or invalid"):
                bootstrap_gpu.prepare_shaders(lock)
            header.write_bytes(b"verified")
            bootstrap_gpu.prepare_shaders(lock)
            header.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "Missing or invalid"):
                bootstrap_gpu.prepare_shaders(lock)
            self.assertEqual(header.read_bytes(), b"changed")

    def test_rsp_dot_contract(self):
        def word(fn, s=1, d=3):
            return (18 << 26) | (16 << 21) | (2 << 16) | (s << 11) | (d << 6) | fn
        def generated(words):
            return "\n".join(rsp.generate_rsp({}, [(0, words)]))
        for op in (0, 7):
            prefix = [word(op), word(op+8)]
            code = generated(prefix+[word(op+8)])
            self.assertIn("allow_rsp_hle && rsp_dot", code)
            self.assertIn(f"rsp_multiply<{op}, 0>", code)
            for stop in (word(op+8, s=3), word(op+8, d=4), word(op), 13):
                self.assertNotIn("rsp_dot", generated(prefix+[stop]))
            self.assertNotIn("rsp_dot", "\n".join(rsp.generate_rsp(
                {4*i: w for i,w in enumerate(prefix+[word(op+8)])})))

    def test_register_span_dependencies(self):
        # r2 <- r8, r3 <- r2, r2 <- r3. Neither intermediate is an input.
        run = [0x25020001, 0x24430002, 0x24620003]
        for barrier in (0x8d020000, 0xad020000, 0x21020001, 0x01091020):
            code = [mips.Insn(4*i, word) for i, word in enumerate(run+[barrier]+run)]
            groups = emit.register_spans(code)
            self.assertEqual(set(groups), {0, 4, 8, 16, 20, 24})
            self.assertIn("enter_span(0u, 3u, 256u, 12u, 4u)", groups[0])
            self.assertIn("enter_span(16u, 3u, 256u, 12u, 4u)", groups[16])

    def test_local_registers_keep_precise_entries(self):
        source = "grouped = MACHINE.enter_span(4096u, 3u, 256u, 12u, 4u); "
        for i, (dest, src) in enumerate(((2, 8), (3, 2), (2, 3))):
            if i:
                source += f"resume_{4096+4*i:x}: "
            source += "if (!grouped) { MACHINE.enter(0u, 0u, 0u); }\n    // addiu\n"
            source += f"    ctx->r{dest} = ADD32(ctx->r{src}, 1);\n"
        lowered = emit.local_registers(source)
        self.assertIn("gpr local8 = ctx->r8;", lowered)
        self.assertIn("local2 = ADD32(local3, 1);", lowered)
        self.assertIn("ctx->r2 = local2;", lowered)
        self.assertNotIn("local2 = ctx->r2;", lowered)
        self.assertEqual(lowered.count("MACHINE.enter("), 3)
        self.assertIn("resume_1004:", lowered)
        self.assertTrue(lowered.endswith("span_end_1000: ;\n"))
        relocated = source.replace("enter_span(4096u,", "enter_span((MACHINE.running_variant->base + 16u),")
        self.assertIn("goto span_end_10;", emit.local_registers(relocated))
        self.assertIn("MACHINE.running_variant->base + 16u", emit.local_registers(relocated))
        unknown = source.replace("ctx->r3 =", "ctx->f3 =")
        self.assertEqual(emit.local_registers(unknown), unknown)

    def test_cartridge_overlay_inventory(self):
        # Two independent tables join a physical file to its link address.
        # The low operand changes sign at the second allocation.
        link, base = 0x80800000, 0x80107ff0
        text = struct.pack(">4I", 0x3c088080, 0x25080020, 0x0c200004, 0) + bytes(48)
        footer = struct.pack(">9I", 64, 0, 0, 16, 3, 0x45000000, 0x46000004, 0x44000008, 36)
        image = text + footer
        stream = b"Yaz0" + struct.pack(">I8x", len(image)) + b"".join(
            b"\xff" + image[i:i+8] for i in range(0, len(image), 8))
        file = struct.pack(">4I", 256, 256+len(image), 64, 64+len(stream))
        descriptor = struct.pack(">4I", 256, 256+len(image), link, link+len(image)+16)
        rom = file + descriptor + bytes(32) + stream
        def inspect(data):
            return overlays.catalog(data, aot.decode_yaz0, aot.overlay_text)
        self.assertEqual(inspect(rom), [dict(rom=64, link=link, size=116, text=64,
                                             sha256=hashlib.sha256(text).hexdigest())])
        self.assertEqual(inspect(rom[:-1]), [])
        self.assertEqual(inspect(rom[:32]+struct.pack(">4I", 256, 356, base, base+116)+rom[48:]), [])
        self.assertEqual(inspect(bytes(16)+rom[16:]), [])
        self.assertEqual(overlays.relocate(image, link, link), text)
        expected = struct.pack(">3I", 0x3c088011, 0x25088010, 0x0c042000) + text[12:]
        self.assertEqual(overlays.relocate(image, link, base), expected)
        for bad in (image[:-1], image[:-12]+struct.pack(">I", 0x46000000)+image[-8:],
                    image[:4]+struct.pack(">I", 0x25290020)+image[8:]):
            with self.assertRaises(ValueError):
                overlays.relocate(bad, link, base)

    def test_boot_observations_survive_host_changes_only(self):
        spec = dict(image="a"*64, pif={"sha256": "b"*64}, handoff="IPL3", boot_flag=63,
                    version="first", compiler="one", sram_size=32768)
        with tempfile.TemporaryDirectory() as tmp, patch.object(aot, "CACHE", Path(tmp)):
            path = aot.boot_path(spec)
            self.assertEqual(aot.read_boot(path), {})
            observed = dict(roots=[0x80001000], tasks=[[0, [13]]])
            aot.write_boot(path, observed)
            rebuilt = dict(spec, version="second", compiler="two")
            self.assertNotEqual(aot.cache_path(spec), aot.cache_path(rebuilt))
            self.assertEqual(aot.read_boot(aot.boot_path(rebuilt)), observed)
            for key, value in dict(image="c"*64, pif=None, handoff="other", boot_flag=145,
                                   sram_size=None).items():
                other = aot.boot_path({**spec, key: value})
                self.assertEqual(aot.read_boot(other), {})
                other.parent.mkdir()
                other.write_bytes(path.read_bytes())
                with self.assertRaisesRegex(ValueError, "mismatched"):
                    aot.read_boot(other)
            path.write_bytes(path.read_bytes().replace(b"[13]", b"[14]"))
            with self.assertRaisesRegex(ValueError, "Damaged"):
                aot.read_boot(path)

    def test_checkpoint_requires_exact_machine_and_cold_equivalence(self):
        with tempfile.TemporaryDirectory() as folder:
            cp = Checkpoint(Path(folder))
            args = [Path(folder)/"probe", "--steps", "20"]
            modes = []

            def execute(command, *, env, **kwargs):
                import subprocess
                mode = next((key for key in ("N64_RECORD", "N64_RESTORE") if key in env), "cold")
                modes.append(mode)
                if mode == "N64_RECORD":
                    Path(env[mode]).write_bytes(b"snapshot")
                return subprocess.CompletedProcess(command, 3, b"state")

            with patch("checkpoint.subprocess.run", side_effect=execute):
                cp.execute(args, b"inputs", 1, {"compiler": 1}, False)
                cp.execute(args, b"new save", 1, {"compiler": 1}, False)
                cp.execute(args, b"inputs", 1, {"compiler": 2}, False)
                restored = cp.execute(args, b"inputs", 1, {"compiler": 1}, True)
                cp.confirm(restored)
                self.assertEqual(modes, ["N64_RECORD", "cold", "cold", "N64_RESTORE", "cold"])
                changed = cp.execute(args, b"inputs", 1, {"compiler": 1}, True)
                changed.stdout += b"changed"
                with self.assertRaisesRegex(ValueError, "differs from full boot"):
                    cp.confirm(changed)
                cp.path.write_bytes(b"corrupted")
                with self.assertRaisesRegex(ValueError, "Changed preparation"):
                    cp.execute(args, b"inputs", 1, {"compiler": 1}, True)

    def test_checkpoint_is_offline_only(self):
        for options in (dict(play=True), dict(ipl3=False), dict(original_gpu=False), dict(passes=1)):
            with self.assertRaisesRegex(ValueError, "offline"):
                aot.run_passes("run", Path("absent"), checkpoints=True,
                               **(dict(ipl3=True, passes=2, original_gpu=True) | options))

    def test_locked_source_patch_ignores_user_git_settings(self):
        # Git for Windows enables core.autocrlf by default. A package can also be
        # extracted inside an unrelated repository.
        settings = dict(GIT_CONFIG_COUNT="1", GIT_CONFIG_KEY_0="core.autocrlf", GIT_CONFIG_VALUE_0="true")
        digest = lambda data: hashlib.sha256(data).hexdigest()
        for repository in (False, True):
            with self.subTest(repository=repository), patch.dict(os.environ, settings), \
                    tempfile.TemporaryDirectory() as temp:
                if repository:
                    subprocess.run(["git", "init", "-q", temp], check=True)
                root, revision = Path(temp).resolve()/"package", "1"*40
                (root/"downloads").mkdir(parents=True)
                archive = root/"downloads"/(revision+".zip")
                with zipfile.ZipFile(archive, "w") as output:
                    output.writestr("fixture-"+revision+"/source.cpp", b"old\n")
                    output.writestr("fixture-"+revision+"/LICENSE", b"terms\n")
                change = root/"source.patch"
                change.write_bytes(b"--- a/source.cpp\n+++ b/source.cpp\n@@ -1 +1 @@\n-old\n+new\n")
                spec = dict(project="test/fixture", commit=revision, sha256=digest(archive.read_bytes()),
                            license_file="LICENSE", license_sha256=digest(b"terms\n"),
                            patches=[dict(path="source.patch", sha256=digest(change.read_bytes()),
                                          files={"source.cpp": dict(before=digest(b"old\n"), after=digest(b"new\n"))})])
                with patch.object(bootstrap_aot, "ROOT", root), patch.object(bootstrap_aot, "TOOLS", root):
                    bootstrap_aot.materialize(spec, root/"source")
                self.assertEqual((root/"source/source.cpp").read_bytes(), b"new\n")

    def test_locked_source_patch_is_idempotent_and_rejects_changes(self):
        # Use Git defaults for this isolated fixture, including under Windows CTest.
        with patch.dict(os.environ, GIT_CONFIG_COUNT="0"), tempfile.TemporaryDirectory(dir=aot.ROOT/".local") as temp:
            folder = Path(temp)
            revision = "1"*40
            downloads = folder/"downloads"
            downloads.mkdir()
            archive = downloads/(revision+".zip")
            license = b"synthetic source fixture\n"
            with zipfile.ZipFile(archive, "w") as output:
                output.writestr("fixture-"+revision+"/source.cpp", b"old\n")
                output.writestr("fixture-"+revision+"/LICENSE", license)
            patch_file = folder/"source.patch"
            patch_file.write_text("--- a/source.cpp\n+++ b/source.cpp\n@@ -1 +1 @@\n-old\n+new\n", newline="\n")
            digest = lambda data: hashlib.sha256(data).hexdigest()
            spec = dict(project="test/fixture", commit=revision, sha256=digest(archive.read_bytes()),
                        license_file="LICENSE", license_sha256=digest(license),
                        patches=[dict(path=patch_file.relative_to(aot.ROOT).as_posix(),
                                      sha256=digest(patch_file.read_bytes()),
                                      files={"source.cpp":dict(before=digest(b"old\n"),after=digest(b"new\n"))})])
            destination = folder/"source"
            with patch.object(bootstrap_aot, "TOOLS", folder):
                bootstrap_aot.materialize(spec, destination)
                bootstrap_aot.materialize(spec, destination)
                self.assertEqual((destination/"source.cpp").read_bytes(), b"new\n")
                self.assertEqual((destination/"LICENSE").read_bytes(), license)
                patch_file.write_text(patch_file.read_text()+"damaged", newline="\n")
                with self.assertRaisesRegex(ValueError, "Invalid locked source patch"):
                    bootstrap_aot.materialize(spec, destination)
                spec["patches"][0]["sha256"] = digest(patch_file.read_bytes())
                (destination/"source.cpp").write_bytes(b"local edit\n")
                with self.assertRaisesRegex(ValueError, "Local change in pinned source"):
                    bootstrap_aot.materialize(spec, destination)

    def test_idle_requires_empty_static_self_branch(self):
        for words, expected in (((0x1000ffff, 0), True),
                                (((2 << 26) | ((ENTRY >> 2) & 0x3ffffff), 0), True),
                                ((0x1100ffff, 0), False),
                                ((0x1000ffff, 0x24020001), False),
                                ((0, 0x1000fffe, 0), False)):
            block = analyze(*words)[ENTRY]
            self.assertEqual("MACHINE.idle();" in list(emit.transfer(block, "nop;")), expected)

    def test_stripped_homebrew(self):
        blocks = mips.discover(ENTRY, TEXT)
        info = mips.summary(blocks)
        self.assertEqual(info["calls"], [hex(ENTRY + 64)])
        self.assertEqual(info["mapped_words"], 31)
        self.assertEqual(info["boundaries"], {hex(ENTRY+48): "breakpoint"})
        addresses = {i.pc for b in blocks.values() for i in b.body}
        self.assertFalse(addresses.intersection(range(ENTRY+52, ENTRY+64, 4)))
        self.assertEqual(blocks[ENTRY+72].target, ENTRY+72)

    def test_fallthrough_keeps_existing_target(self):
        blocks = analyze(0x11000002, 0, 0x24020003, 0x24030004, 13)
        self.assertEqual(blocks[ENTRY+8].end, ENTRY+12)
        target = blocks[ENTRY+12]
        self.assertEqual(target.stop, "breakpoint")
        self.assertEqual(len(target.body), 1)

    def test_backward_split_and_unconditional_transfer(self):
        blocks = analyze(0x24020001, 0x24420001, 0x1000fffe, 0, 0xffffffff)
        self.assertEqual(list(blocks), [ENTRY, ENTRY+4])
        self.assertEqual(blocks[ENTRY+4].target, ENTRY+4)
        self.assertEqual(blocks[ENTRY].end, ENTRY+4)

    def test_pi_likely_slot_discovery(self):
        # Discovery of the adjacent page must keep a branch-likely executable.
        adjacent = struct.pack(">I", 13).ljust(4096, bytes(1))
        for word in (0x54000002, 0x50000002, 0x04020002, 0x45030002):
            page = bytes(4092) + struct.pack(">I", word)
            for tail in (None, adjacent):
                block = mips.discover(0x6000, page, virtual_page=True, next_page=tail)[0x6000]
                self.assertEqual(block.control.word, word)
                self.assertEqual(block.slot and block.slot.word, 13 if tail else None)
        # Ordinary branches cannot annul a missing or unsupported instruction.
        page = bytes(4092) + struct.pack(">I", 0x10000002)
        block = mips.discover(0x6000, page, virtual_page=True, next_page=adjacent)[0x6000]
        self.assertIn("delay slot", block.stop)

    def test_slots_and_indirect_control(self):
        self.assertIn("delay slot", analyze(0x10000001)[ENTRY].stop)
        self.assertIn("delay slot", analyze(0x10000000, 0)[ENTRY+4].stop)
        self.assertIn("delay slot", analyze(0x10000002, 0x03e00008)[ENTRY].stop)
        self.assertIsNone(analyze(0x03e00008, 0)[ENTRY].target)
        self.assertEqual(analyze(0x3c088001, 0x2508fff0, 0x01000008, 0)[ENTRY].target, 0x8000fff0)

    def test_bounded_switch(self):
        # SLTIU, BEQ, SLL (slot), LUI, ADDU, LW, JR. A default case
        # precedes the two handlers and their table of absolute addresses.
        code = [0x2ca10002, 0x10200006, 0x00057880, 0x3c018000, 0x002f0821,
                0x8c2f042c, 0x01e00008, 0, 13, 13, 13, ENTRY+36, ENTRY+40]
        found = analyze(*code)
        self.assertEqual(set(found), {ENTRY, ENTRY+12, ENTRY+32, ENTRY+36, ENTRY+40})
        self.assertIsNone(found[ENTRY+12].target)
        swapped = code.copy()
        swapped[4:6] = [0x01e14021, 0x8d0f042c]  # addu t0,t7,at / lw t7,offset(t0)
        self.assertEqual(set(analyze(*swapped)), set(found))
        swapped[5] = code[5]
        self.assertNotIn(ENTRY+36, analyze(*swapped))
        backward = code.copy()
        backward[1] = 0x1020fffe
        self.assertIn(ENTRY+36, analyze(*backward))
        separate = code[:2] + [0x00a01025] + code[2:]
        separate[1] = 0x10200007
        separate[6] = 0x8c2f0430
        separate[-2:] = [ENTRY+40, ENTRY+44]
        self.assertIn(ENTRY+40, analyze(*separate))
        separate[2] = 0x00402825  # overwrite the checked index
        self.assertNotIn(ENTRY+40, analyze(*separate))
        for index, bad in ((0, 0x2ca10101), (2, 0x00057840), (4, 0x002e0821), (12, ENTRY+41)):
            broken = code.copy()
            broken[index] = bad
            self.assertNotIn(ENTRY+36, analyze(*broken))

    def test_scheduled_switch_guard(self):
        # The comparison stays live through an unrelated move and spill.
        code = [0x2ca10002, 0x00808025, 0xafbf001c, 0x10200007, 0x30e600ff,
                0x00057880, 0x3c018000, 0x002f0821, 0x8c2f0438, 0x01e00008,
                0, 13, 13, 13, ENTRY+48, ENTRY+52]
        self.assertTrue({ENTRY+48, ENTRY+52}.issubset(analyze(*code)))
        for word in (0x00802825, 0x00800825, 0x10000002):
            # Changing the index, changing the predicate or crossing a branch
            # invalidates the inference, even when the table looks plausible.
            broken = code.copy()
            broken[1] = word
            self.assertNotIn(ENTRY+48, analyze(*broken))

    def test_guarded_callback_table(self):
        # Read a byte, exit for index 1, reject indices >= 3, then call
        # via a table of absolute addresses. The middle entry is null.
        code = [0x3c138000, 0x26730440, 0x24120001, 0x92020000,
                0x1052000a, 0x2c410003, 0x10200008, 0x00027080,
                0x026e7821, 0x8df90000, 0x02202025, 0x02002825,
                0x0320f809, 0, 13, 13, ENTRY+76, 0, ENTRY+80, 13, 13]
        found = analyze(*code)
        self.assertTrue({ENTRY+76, ENTRY+80}.issubset(found))
        self.assertIsNone(found[ENTRY+32].target)
        swapped = code.copy()
        swapped[8] = 0x01d37821
        self.assertEqual(set(analyze(*swapped)), set(found))
        for index, value in ((2, 0x24120000), (4, 0x10520002), (5, 0x2c410101),
                             (10, 0x0220c825), (17, ENTRY+76), (18, ENTRY+81)):
            broken = code.copy()
            broken[index] = value
            self.assertNotIn(ENTRY+76, analyze(*broken))

    def test_invalid_loads_and_limits(self):
        for entry, data in ((ENTRY, b""), (ENTRY, b"123"), (ENTRY+1, TEXT),
                            (0x803ffffc, TEXT), (0x400, TEXT)):
            with self.subTest(entry=entry), self.assertRaises(ValueError):
                mips.discover(entry, data)
        with patch.object(mips, "WORD_LIMIT", 2):
            blocks = analyze(0, 0x10000001, 0, 13)
            self.assertEqual(blocks[ENTRY].stop, "static discovery limit")
            self.assertEqual(mips.summary(blocks)["mapped_words"], 1)

    def test_declared_text_includes_unreached_callbacks(self):
        for kwargs in ({}, {"original_gpu": True}, {"ipl3": True}, {"original_gpu": True, "ipl3": True,
                         "steps": 10}):
            with self.assertRaisesRegex(ValueError, "--play requires"):
                aot.probe("run", None, play=True, **kwargs)
        words = [0x03e00008, 0, 0x24020007, 0x24420001, 0x03e00008, 0, 0x48000000]
        text = struct.pack(">7I", *words)
        self.assertNotIn(ENTRY+8, mips.discover(ENTRY, text))
        graph = mips.discover(ENTRY, text, overlay_targets=mips.text_entries(ENTRY, text))
        addresses = {i.pc for b in graph.values() for i in b.body}
        self.assertIn(ENTRY+8, addresses)
        self.assertIn(ENTRY+12, addresses)
        self.assertTrue(any(b.stop for b in graph.values() if b.end == ENTRY+24))
        self.assertTrue(all(ENTRY <= pc <= ENTRY+len(text) for pc in graph))

    def test_boot_application_placeholder_keeps_real_code(self):
        pc = ENTRY
        real = mips.Block(pc, [mips.Insn(pc, 0)], pc+4)
        other = mips.Block(pc, [mips.Insn(pc, 0x24020001)], pc+4)
        missing = mips.Block(pc, [], pc, stop="target outside aligned initial load")
        self.assertIs(emit.merge_blocks({pc: real}, {pc: missing})[pc], real)
        self.assertIs(emit.merge_blocks({pc: missing}, {pc: real})[pc], real)
        with self.assertRaisesRegex(ValueError, "Conflicting"):
            emit.merge_blocks({pc: real}, {pc: other})

    def test_resident_preparation_leaves_unmapped_gaps(self):
        # The initial load and a verified module have independent entries.
        image = struct.pack(">4I", 0x03e00008, 0, 0x03e00008, 0) + bytes(16)
        image += struct.pack(">3I", 0x24020001, 0x03e00008, 0)
        modules = [(ENTRY+32, 12, "verified")]
        roots, words = aot.resident_entries(ENTRY, image, modules)
        self.assertEqual(words, 11)
        self.assertTrue(all(ENTRY <= pc < ENTRY+44 for pc in roots))
        # The initial region ends at the first mapped module. A later gap
        # must be skipped even when its bytes decode as scalar instructions.
        modules.append((ENTRY+64, 12, "verified"))
        image += bytes(20) + struct.pack(">3I", 0x24020002, 0x03e00008, 0)
        roots, words = aot.resident_entries(ENTRY, image, modules)
        self.assertEqual(words, 14)
        self.assertFalse(any(ENTRY+44 <= pc < ENTRY+64 for pc in roots))
        self.assertIn(ENTRY+64, roots)
        with patch.object(aot, "EXTRA_LIMIT", 0), patch.object(aot, "WORD_LIMIT", 2):
            with self.assertRaisesRegex(ValueError, "budget"):
                aot.resident_entries(ENTRY, image, modules)

    def test_overlay_edges_do_not_consume_observation_slots(self):
        data = struct.pack(">I", 13) * 256
        targets = list(range(ENTRY+4, ENTRY+len(data), 4))
        blocks = mips.discover(ENTRY, data, overlay_targets=targets)
        self.assertEqual(len(blocks), 256)
        with self.assertRaisesRegex(ValueError, "observed"):
            mips.discover(ENTRY, data, roots=targets)
        with self.assertRaisesRegex(ValueError, "observed"):
            aot.variant_images(ENTRY, data, [], targets[:mips.ROOT_LIMIT+1])
        for pc in (ENTRY-4, ENTRY+1, ENTRY+len(data)):
            with self.assertRaisesRegex(ValueError, "address"):
                mips.discover(ENTRY, data, overlay_targets=[pc])
        with patch.object(mips, "WORD_LIMIT", 4), self.assertRaises(ValueError):
            mips.discover(ENTRY, data, overlay_targets=targets)

    def test_mapping_is_clipped_to_the_loaded_bytes(self):
        page = mips.mapped_window(ENTRY, 4096, [0x2000, 0, 4096])
        self.assertEqual(page, (0x2400, 0, 3072))
        for bad in ([0, 0, 8192], [1, 0, 4096], [0, 4096, 4096], [0x80000000, 0, 4096]):
            with self.assertRaises(ValueError):
                mips.mapped_window(ENTRY, 12, bad)

    def test_generated_cache_publication_retries_transient_denial(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(emit.time, "sleep") as sleep:
            work = Path(tmp)
            generated = work/"generated"
            generated.mkdir()
            (generated/"funcs_0.c").write_bytes(b"MACHINE.enter(")
            (generated/"funcs.h").write_bytes(b"header")
            rename = Path.rename
            def delayed(stage, target):
                if not sleep.called:
                    raise PermissionError()
                return rename(stage, target)

            with patch.object(emit, "GENERATOR", generated/"funcs.h"), \
                    patch.object(emit.subprocess, "run"), patch.object(Path, "rename", delayed):
                emit.generated_code(work, {}, b"image", 1, work/"cache")
                sleep.assert_called_once()
                (generated/"funcs_0.c").write_bytes(b"")
                emit.generated_code(work, {}, b"image", 1, work/"cache")
                self.assertEqual((generated/"funcs_0.c").read_bytes(), b"MACHINE.enter(")
            with patch.object(Path, "rename", side_effect=PermissionError):
                sleep.reset_mock()
                with self.assertRaises(PermissionError):
                    emit.publish_directory(work/"cache", generated)
                sleep.assert_not_called()
                with self.assertRaises(PermissionError):
                    emit.publish_directory(work/"cache", work/"absent")
                self.assertEqual(sleep.call_count, 7)

    def test_concurrent_native_publication(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(aot, "CACHE", Path(tmp)):
            source = Path(tmp)/"unit.cpp"
            source.write_text("void f() {}")
            rename = Path.rename

            def publish(stage, folder):
                rename(stage, folder)
                raise FileExistsError()

            def compile_object(cmd, **kwargs):
                path = Path(cmd[-1][3:] if aot.WIN else cmd[-1])
                path.write_bytes(b"native")
                return aot.subprocess.CompletedProcess(cmd, 0)

            with patch.object(Path, "rename", publish), patch.object(aot.subprocess, "run", compile_object):
                args = ("cc", {"code": {}}, source, [], [], 1)
                obj = aot.native_unit(*args)
                self.assertEqual(obj.read_bytes(), b"native")
                obj.write_bytes(b"changed")
                with self.assertRaisesRegex(ValueError, "Damaged native unit"):
                    aot.native_unit(*args)

    def test_raw_pi_transfer_identity_and_gap(self):
        code = struct.pack(">2I", 0x2402002a, 13)
        cart = struct.pack(">I", 13).ljust(mips.WINDOW, bytes(1)) + code
        base = ENTRY + mips.WINDOW + 256
        digest = hashlib.sha256(code).hexdigest()
        stop = dict(reason="unprepared physical code", application_start=1, pc=hex(base),
                    raw_load=[base, mips.WINDOW, len(code), digest],
                    dma_sources=[[mips.WINDOW, len(cart)]])
        data = bytes(8) + struct.pack(">I", ENTRY)
        for bad in (dict(dma_sources=[]), dict(pc=hex(base-4))):
            self.assertFalse(aot.boot_evidence({**stop, **bad}, data, {}, True, mips.WINDOW, cart))
        observed = {}
        self.assertTrue(aot.boot_evidence(stop, data, observed, True, mips.WINDOW, cart))
        image, modules = aot.module_image(ENTRY, cart, [], observed["raw_modules"])
        blocks = mips.discover(ENTRY, image, modules=modules, roots=[base])
        self.assertIn(base, blocks)
        self.assertNotIn(base-4, blocks)
        with self.assertRaisesRegex(ValueError, "module identity"):
            aot.module_image(ENTRY, cart[:-1]+bytes(1), [], observed["raw_modules"])

    def test_pi_page_requires_complete_identity(self):
        cart = bytes(4096)
        data = bytes(8)+struct.pack(">I", ENTRY)
        stop = dict(reason="unprepared physical code", pc="0x6004", detail="0x4004",
                    application_start=1, fetch_page=[0x6000, 0x4000, 4096],
                    pi_page=[0, hashlib.sha256(cart).hexdigest()])
        observed = dict(app_page=[0x2000, 0, 4096])
        for bad in (dict(pc="0x6008"), dict(pi_page=[0, "f"*64]), dict(detail="0x4008")):
            self.assertFalse(aot.boot_evidence({**stop, **bad}, data, observed, True, len(cart), cart))
        self.assertTrue(aot.boot_evidence(stop, data, observed, True, len(cart), cart))
        self.assertFalse(aot.boot_evidence(stop, data, observed, True, len(cart), cart))

    def test_boot_alias_requires_matching_live_bytes_and_address(self):
        cart = struct.pack(">4I", 0, 13, 0, 0)
        data = bytes(8) + struct.pack(">I", ENTRY)
        stop = dict(reason="unprepared physical code", application_start=1, pc="0x2404",
                    detail="0x404", fetch_page=[0x2000, 0, 4096], copy_bytes=12,
                    copy_sha256=hashlib.sha256(cart[4:]).hexdigest())
        for bad in (dict(pc="0x2408"), dict(copy_sha256="0"*64), dict(detail="0x408")):
            self.assertFalse(aot.boot_evidence({**stop, **bad}, data, {}, True, len(cart), cart))
        observed = {}
        self.assertTrue(aot.boot_evidence(stop, data, observed, True, len(cart), cart))
        self.assertEqual(observed, dict(app_page=[0x2000, 0, 4096], mapped_roots=[0x2404]))
        self.assertFalse(aot.boot_evidence(stop, data, observed, True, len(cart), cart))

    def test_extend_only_an_executed_boundary(self):
        data = struct.pack(">4I", 0, 0x10000001, 0, 13)
        with patch.object(mips, "WORD_LIMIT", 2):
            blocks = mips.discover(ENTRY, data)
            state = {}
            stop = dict(reason="static discovery limit", application_start=10, pc=hex(ENTRY))
            self.assertFalse(aot.boot_evidence(stop, b"", state, blocks))
            stop["pc"] = hex(ENTRY+4)
            self.assertTrue(aot.boot_evidence(stop, b"", state, blocks))
            self.assertEqual(state["extra_words"], 8192)
            state["extra_words"] = 32768
            self.assertTrue(aot.boot_evidence(stop, b"", state, blocks))
            self.assertEqual(state["extra_words"], mips.EXTRA_LIMIT)
            self.assertFalse(aot.boot_evidence(stop, b"", state, blocks))
            extended = mips.discover(ENTRY, data, extra_words=state["extra_words"])
            self.assertEqual(extended[ENTRY+12].stop, "breakpoint")
            for invalid in (True, -1, mips.EXTRA_LIMIT + 1):
                with self.assertRaises(ValueError):
                    mips.discover(ENTRY, data, extra_words=invalid)

    def test_source_lock(self):
        sources = json.loads(LOCK.read_bytes())["n64recomp_sources"]
        validate_sources(sources)
        with self.assertRaises(ValueError):
            validate_sources(sources[:-1])
        for field in ("license", "commit", "sha256", "license_sha256", "license_file"):
            with self.assertRaises(ValueError):
                validate_sources([dict(sources[0], **{field: "invalid"}), *sources[1:]])

    def test_bounded_observations(self):
        for pc in (ENTRY - 4, ENTRY + 2, ENTRY + len(TEXT)):
            with self.assertRaises(ValueError):
                mips.discover(ENTRY, TEXT, roots=[pc])
        with self.assertRaises(ValueError):
            mips.discover(mips.IPL3_ENTRY, bytes([1]) * 4032, (ENTRY, 4032, 4), ipl3=True)
        for table in ({1: 0}, {4096: 0}, {0: -1}, {0: 1 << 32}):
            with self.assertRaises(ValueError):
                rsp.generate_rsp(table)
        for task in ([0, []], [1, [0]], [4092, [0, 0]], [0, [-1]]):
            with self.assertRaises(ValueError):
                rsp.generate_rsp({}, [task])
        obs = {}
        stop = dict(detail="0x0", reason="unprepared RSP code")
        self.assertTrue(aot.boot_evidence(dict(stop, observed_imem=[13]), b"", obs))
        with self.assertRaisesRegex(ValueError, "Conflicting"):
            aot.boot_evidence(dict(stop, observed_imem=[0]), b"", obs)
        task = dict(stop, reason="unprepared RSP task", task_base=0, task_words=[1, 13])
        self.assertTrue(aot.boot_evidence(task.copy(), b"", obs))
        self.assertFalse(aot.boot_evidence(task.copy(), b"", obs))
        self.assertEqual(obs["rsp"], {"0": 13})
        self.assertEqual(obs["tasks"], [[0, [1, 13]]])

    def test_overlay_anchor_avoids_common_and_relocated_words(self):
        first = (0x8000, struct.pack(">4I", 1, 2, 3, 0), {}, {0x8004: (5, 0)}, [], "a")
        other = (0x9000, struct.pack(">2I", 1, 4), {}, {}, [], "b")
        self.assertEqual(emit.search_anchors({1: first, 2: other, 3: first}),
                         {"a": (8, 3), "b": (4, 4)})

    def test_interrupted_discovery_preserves_existing_preparation(self):
        def interrupted(*args, staging, **kwargs):
            (staging/"pending").mkdir()
            (staging/"pending"/aot.BINARY).write_bytes(b"pending")
            raise ValueError("invalid report")

        with tempfile.TemporaryDirectory() as tmp, patch.object(aot, "CACHE", Path(tmp)):
            prior = aot.CACHE/"published"
            prior.mkdir()
            (prior/aot.BINARY).write_bytes(b"verified")
            with patch.object(aot, "probe", interrupted), self.assertRaisesRegex(ValueError, "invalid report"):
                aot.run_passes("run", None, ipl3=True, passes=2)
            self.assertEqual(list(aot.CACHE.iterdir()), [prior])
            self.assertEqual((prior/aot.BINARY).read_bytes(), b"verified")

    def test_pass_bounds(self):
        for action, boot in (("analyze", True), ("prepare", False), ("run", False)):
            with self.assertRaisesRegex(ValueError, "precompile-overlays"):
                aot.probe(action, None, ipl3=boot, precompile_overlays=True)
        for steps in (0, 800_000_001, True):
            with self.assertRaisesRegex(ValueError, "steps"):
                aot.probe("run", None, ipl3=True, steps=steps)
        with self.assertRaisesRegex(ValueError, "save-scan"):
            aot.probe("run", None, save_scan=True)
        for action, count in (("run", 0), ("run", 65), ("prepare", 2), ("analyze", 3)):
            with self.assertRaisesRegex(ValueError, "passes"):
                aot.run_passes(action, None, passes=count)

    def test_verified_scan(self):
        rgba = bytes(range(16))
        frame = dict(scan_width=2, scan_height=2, scan_sha256=hashlib.sha256(rgba).hexdigest())
        with tempfile.TemporaryDirectory() as folder, patch.object(aot, "CACHE", Path(folder)/"cache"):
            self.assertIsNone(aot.save_scanout({}, b""))
            with self.assertRaisesRegex(ValueError, "readback"):
                aot.save_scanout(frame, rgba[::-1])
            path = Path(aot.save_scanout(frame, rgba))
            self.assertEqual(str(path), aot.save_scanout(frame, rgba))
            image = path.read_bytes()
            self.assertEqual(zlib.decompress(image[image.index(b"IDAT")+4:]),
                             bytes([0,0,1,2,4,5,6,0,8,9,10,12,13,14]))
            path.write_bytes(b"user")
            with self.assertRaisesRegex(ValueError, "overwrite"):
                aot.save_scanout(frame, rgba)
            self.assertEqual(path.read_bytes(), b"user")

    def test_session_exit_and_binary_payload(self):
        def child(code, report):
            return aot.subprocess.CompletedProcess(["probe"], code, report)

        for code, reason in ((0, "session closed"), (0, "breakpoint"), (3, "instruction limit")):
            report = json.dumps({"reason": reason}).encode()
            data = report + b"\n\0\n\xff"
            self.assertEqual(aot.session_output(child(code, data)), ({"reason": reason}, b"\0\n\xff"))
            for invalid in (child(3-code, data), child(-1, data), child(code, report),
                            child(code, b"{}\n"), child(code, b"[]\n")):
                with self.assertRaises(ValueError):
                    aot.session_output(invalid)

    def test_atomic_sram(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "isolated.sra"
            original, replacement = bytes(32768), bytes([1]) * 32768
            aot.sram.save(path, None, original)
            with self.assertRaisesRegex(ValueError, "changed"):
                aot.sram.save(path, None, replacement)
            with patch.object(Path, "replace", side_effect=OSError("simulated failure")):
                with self.assertRaises(OSError):
                    aot.sram.save(path, original, replacement)
            self.assertEqual(list(Path(tmp).iterdir()), [path])
            self.assertEqual(path.read_bytes(), original)
            aot.sram.save(path, original, replacement)
            self.assertEqual(aot.sram.read(path), replacement)
            path.write_bytes(b"truncated")
            with self.assertRaisesRegex(ValueError, "Invalid SRAM"):
                aot.sram.read(path)

    def test_save_after_reader_releases_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            for size, suffix in ((32768, ".sra"), (512, ".eep")):
                path = Path(tmp) / ("isolated" + suffix)
                original, updated = bytes(size), b"x" * size
                path.write_bytes(original)
                with path.open("rb") as reader, patch.object(
                        aot.sram.time, "sleep", side_effect=lambda _: reader.close()) as wait:
                    aot.sram.save(path, original, updated, size)
                    if os.name == "nt":
                        self.assertTrue(wait.called)
                    else:
                        wait.assert_not_called()
                        self.assertEqual(reader.read(), original)
                self.assertEqual(path.read_bytes(), updated)

    def test_save_retry_preserves_other_writer_and_bounds_wait(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "isolated.eep"
            busy = PermissionError("busy")
            busy.winerror = 32
            other = b"y" * 512
            with patch.object(Path, "replace", side_effect=busy), patch.object(
                    aot.sram.time, "sleep") as wait:
                with self.assertRaises(PermissionError):
                    aot.sram.save(path, None, bytes(512), 512)
                self.assertEqual(wait.call_count, 5)
                self.assertEqual(list(Path(tmp).iterdir()), [])
                wait.side_effect = lambda _: path.write_bytes(other)
                with self.assertRaisesRegex(ValueError, "changed"):
                    aot.sram.save(path, None, bytes(512), 512)
            self.assertEqual(path.read_bytes(), other)
            self.assertEqual(list(Path(tmp).iterdir()), [path])

    def test_overlapping_predecessor_and_delay(self):
        # One path lands on the instruction executed in another jump's slot.
        blocks = analyze(0x11000002, 0, 0x10000002, 0x2402002a, 13, 13)
        self.assertEqual(blocks[ENTRY+8].slot, blocks[ENTRY+12].body[0])
        self.assertEqual(blocks[ENTRY+12].stop, "breakpoint")
        # Reverse the discovery order. The branch targets its own slot.
        blocks = analyze(0x10000000, 0x24420001, 13)
        self.assertEqual(blocks[ENTRY].slot, blocks[ENTRY+4].body[0])
        self.assertEqual(blocks[ENTRY+4].stop, "breakpoint")

    def test_vector_candidates(self):
        words = [0x3c1a8000, 0x275a0600, 0x03400008, 0]
        self.assertEqual(mips.vector_stubs(ENTRY, struct.pack(">4I", *words)), [ENTRY])
        for index, value in enumerate((0x3c008000, 0x275b0600, 0x0340f809, 0x24020001)):
            changed = words.copy()
            changed[index] = value
            self.assertEqual(mips.vector_stubs(ENTRY, struct.pack(">4I", *changed)), [])

    def test_module_recovery(self):
        # Literal bytes followed by overlapping short and long copies.
        data = b"abcd" * 16
        compressed = b"Yaz0" + struct.pack(">I8x", 64) + bytes.fromhex("f0 61626364 2003 0003 26")
        cart = bytes(128) + compressed
        self.assertEqual(aot.decode_yaz0(cart, 128), data)
        for malformed in (compressed[:-1], compressed[:16] + bytes(4), compressed[:-1] + b"z"):
            with self.assertRaises(ValueError):
                aot.decode_yaz0(malformed, 0)
        header = struct.pack(">8xI", ENTRY)
        observation = {}
        stop = dict(reason="changed application code", pc=hex(ENTRY + 16), dma_sources=[[0, len(cart)]],
                    code_sha256=hashlib.sha256(data).hexdigest())
        self.assertTrue(aot.boot_evidence(stop, header, observation, None, len(cart), cart))
        self.assertEqual(aot.module_image(ENTRY, cart, observation["modules"])[0], bytes(16) + data)
        with self.assertRaisesRegex(ValueError, "identity"):
            aot.module_image(ENTRY, cart.replace(b"abcd", b"abce"), observation["modules"])
        stop["dma_sources"][0][1] += len(compressed)
        self.assertFalse(aot.boot_evidence(stop, header, {}, None, len(cart), cart + compressed))

    def test_indirect_target_inside_mio0_image(self):
        # The guest decompresses an image and calls into its middle.
        base = ENTRY + 0x40000
        text = bytes(range(256)) * 2 + struct.pack(">16I", *range(0x24010001, 0x24010011)) + bytes(64)
        controls = bytes([0xff]) * (len(text)//8)
        stream = b"MIO0" + struct.pack(">III", len(text), 16+len(controls), 16+len(controls)) + controls + text
        cart = bytes(64) + stream
        self.assertEqual(aot.decode_mio0(cart, 64, len(cart)), text)
        header = struct.pack(">8xI", ENTRY)
        target = base + 512
        live = b"data" + text[4:]
        stop = dict(reason="unresolved native target", pc=hex(ENTRY), detail=hex(target), application_start=1,
                    dma_sources=[[64, len(cart)]], observed_start=base, observed_text=live.hex(),
                    code_sha256=hashlib.sha256(text[512:576]).hexdigest())
        evidence = {}
        self.assertTrue(aot.boot_evidence(dict(stop), header, evidence, True, 64, cart))
        self.assertEqual(evidence["cart_loads"],
                         [[base, 64, len(cart), True, hashlib.sha256(text).hexdigest()]])
        # The observed window must reproduce the reported fetch hash.
        forged = dict(stop, code_sha256=hashlib.sha256(bytes(64)).hexdigest())
        self.assertNotIn("cart_loads", self._evidence(forged, header, cart))
        # A window found twice in one image is ambiguous.
        twice = text + text[512:576]
        controls = bytes([0xff]) * (len(twice)//8)
        stream = b"MIO0" + struct.pack(">III", len(twice), 16+len(controls), 16+len(controls)) + controls + twice
        self.assertNotIn("cart_loads", self._evidence(dict(stop, dma_sources=[[64, 64+len(stream)]]),
                                                      header, bytes(64) + stream))

    def _evidence(self, stop, header, cart):
        evidence = {}
        aot.boot_evidence(stop, header, evidence, True, 64, cart)
        return evidence

    def test_large_overlay_and_unmapped_gap(self):
        # The call is far from either end of the text. The leading JAL is
        # relocated, and the observation starts on an unaligned byte.
        base = ENTRY + 0x20000
        original = struct.pack(">I", 0x0c200000) + bytes(88972)
        text = struct.pack(">I", 0x0c080100) + original[4:]
        image = original + struct.pack(">7I", len(text), 0, 0, 0, 1, 0x44000000, 28)
        cart = b"Yaz0" + struct.pack(">I8x", len(image)) + b"".join(
            b"\xff" + image[i:i+8] for i in range(0, len(image), 8))
        header = struct.pack(">8xI", ENTRY)
        stop = dict(reason="unresolved native target", pc=hex(ENTRY), detail=hex(base+8192), application_start=1,
                    dma_sources=[[0, len(cart)]], observed_start=base-3,
                    observed_text=(b"xyz"+text).hex(), code_sha256=hashlib.sha256(bytes(64)).hexdigest())
        evidence = {}
        self.assertTrue(aot.boot_evidence(stop.copy(), header, evidence, True, 64, cart))
        self.assertEqual(evidence["modules"][0][:3], [base, 0, hashlib.sha256(text).hexdigest()])
        variants = [(base, text, evidence["modules"][0][2], {})]
        for altered in (text[:-4], text[:-1]+b"!", b"!" + text[1:]):
            bad = dict(stop, observed_text=(b"xyz"+altered).hex())
            self.assertFalse(aot.boot_evidence(bad, header, {}, True, 64, cart, variants))
        gap = dict(stop, detail=hex(base-32), observed_start=base-64, observed_text=bytes(128).hex())
        self.assertFalse(aot.boot_evidence(gap, header, {}, True, 64, cart, variants))
        known = dict(stop, dma_sources=[])
        self.assertTrue(aot.boot_evidence(known, header, {}, True, 64, cart, variants))
        self.assertIsNone(aot.overlay_offsets(bytes(len(text))+image[len(text):],
                                              bytes(2*len(text)), len(text)))

    def test_indirect_overlay_uses_target_and_declared_fixups(self):
        base = ENTRY + 32
        text = bytes(64) + struct.pack(">4I", 0x3c088080, 0x25080100, 0x0c200000, 0)
        live = bytes(64) + struct.pack(">4I", 0x3c08803b, 0x25084500, 0x0c0ed100, 0)
        footer = struct.pack(">9I", len(text), 0, 0, 0, 3, 0x45000040, 0x46000044, 0x44000048, 36)
        original = text + footer
        compressed = b"Yaz0" + struct.pack(">I8x", len(original)) + b"".join(
            b"\xff" + original[i:i+8] for i in range(0, len(original), 8))
        header = struct.pack(">8xI", ENTRY)
        stop = dict(reason="unresolved native target", pc=hex(ENTRY), detail=hex(base),
                    dma_sources=[[0, len(compressed)]], observed_start=base,
                    observed_text=live.hex(), code_sha256=hashlib.sha256(live[:64]).hexdigest())
        evidence = {}
        self.assertTrue(aot.boot_evidence(stop, header, evidence, True, len(compressed), compressed))
        self.assertNotIn("observed_text", stop)
        self.assertEqual(evidence["roots"], [base])
        loaded, ranges = aot.module_image(ENTRY, compressed, evidence["modules"])
        self.assertEqual(loaded[32:], live)
        self.assertEqual(ranges[0][:2], [base, 80])
        # A target inside the text includes relocated instructions in
        # its first 64 bytes. Hash the live window, then verify all text.
        inner = dict(stop, detail=hex(base+16), observed_text=live.hex(), observed_start=base,
                     code_sha256=hashlib.sha256(live[16:]).hexdigest())
        other = {}
        self.assertTrue(aot.boot_evidence(inner.copy(), header, other, True, len(compressed), compressed))
        self.assertEqual(other["modules"], evidence["modules"])
        self.assertEqual(other["roots"], [base+16])
        # The same DMA source can be relocated again at a different base.
        second = base + 0x1000
        relocated = live[:68] + struct.pack(">I", 0x25085500) + live[72:]
        # Sixteen intervening transfers no longer include the compressed image.
        move = dict(stop, detail=hex(second), observed_start=second, observed_text=relocated.hex(),
                    dma_sources=[[4, 8]]*16)
        self.assertEqual(evidence["yaz0_sources"], [0])
        self.assertFalse(aot.boot_evidence(move.copy(), header, {}, True, 0, compressed))
        with self.assertRaisesRegex(ValueError, "PI source"):
            aot.boot_evidence(move.copy(), header, dict(yaz0_sources=[4]), True, 0, compressed)
        # An identical older image at a second observed source is ambiguous.
        duplicate = dict(yaz0_sources=[0, len(compressed)])
        self.assertFalse(aot.boot_evidence(move.copy(), header, duplicate, True, 0, compressed*2))
        corrupt = dict(move, observed_text=(relocated[:-1] + b"\x01").hex())
        self.assertFalse(aot.boot_evidence(corrupt, header, evidence, True, 0, compressed))
        self.assertTrue(aot.boot_evidence(move.copy(), header, evidence, True, 0, compressed))
        self.assertFalse(aot.boot_evidence(move.copy(), header, evidence, True, 0, compressed))
        self.assertEqual(evidence["roots"], [base, second])
        self.assertEqual([m[:2] for m in evidence["modules"]], [[base, 0], [second, 0]])
        self.assertNotEqual(evidence["modules"][0][2], evidence["modules"][1][2])
        self.assertFalse(aot.boot_evidence(dict(inner, code_sha256="0"*64), header, {}, True,
                                           len(compressed), compressed))
        for offset in (0, 64, 68, 72):
            altered = bytearray(live)
            altered[offset] ^= 0x80
            with self.assertRaisesRegex(ValueError, "Unexplained"):
                aot.overlay_text(original, altered)


if __name__ == "__main__":
    unittest.main()
