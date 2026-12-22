"""Native integration. Requires the Release CLI and the locked offline generator."""
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

from homebrew.bands import TEXT, image

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import aot
import bootstrap_session
import emit

CAPTURE = "--save-frame" in sys.argv
GPU = "--original-gpu" in sys.argv


def save_frame(data):
    """Serialize the verified homebrew buffer as a top-down, unfiltered 24-bit BMP."""
    pixels = bytearray()
    for word, in struct.iter_unpack(">H", data):
        for shift in (1, 6, 11):
            v = word >> shift & 31
            pixels.append(v << 3 | v >> 2)
    with (aot.ROOT / ".local/aot/bands.bmp").open("xb") as out:
        out.write(struct.pack("<2sIHHI", b"BM", 54 + len(pixels), 0, 0, 54))
        out.write(struct.pack("<IiiHH6I", 40, 320, -240, 1, 24, 0, len(pixels), 0, 0, 0, 0))
        out.write(pixels)


class Native(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(dir=aot.ROOT / ".local/aot")
        self.addCleanup(tmp.cleanup)
        self.rom = Path(tmp.name) / "exemplo ção.z64"
        cache = patch.object(aot, "CACHE", Path(tmp.name) / "cache")
        cache.start()
        self.addCleanup(cache.stop)

    def execute(self, reason, *words):
        self.rom.write_bytes(image(struct.pack(f">{len(words)}I", *words)))
        status, result = aot.probe("run", self.rom)
        self.assertEqual(result["execution"]["reason"], reason)
        self.assertEqual(status, 0 if reason == "breakpoint" else 3)
        return result

    def test_native_unit_cache_integrity(self):
        first = self.execute("breakpoint", 0x2402002a, 13)
        folder = aot.CACHE/first["preparation"]
        receipt = json.loads((folder/"receipt.json").read_bytes())
        obj = aot.CACHE/"units/native"/receipt["objects"][0]["key"]/("unit.obj" if aot.WIN else "unit.o")
        before = list((aot.CACHE/"units/native").iterdir())
        # Rebuild the object using cached generated C and its declarations.
        # Keeping only funcs_0.c used to fail here with a missing funcs.h.
        self.assertEqual(obj.parent.parent.resolve(), (aot.CACHE/"units/native").resolve())
        obj.unlink()
        (obj.parent/"receipt.json").unlink()
        obj.parent.rmdir()
        rom = bytearray(self.rom.read_bytes())
        rom[32] ^= 1
        self.rom.write_bytes(rom)
        original_run = subprocess.run
        def without_generator(cmd, *args, **kwargs):
            self.assertNotEqual(Path(cmd[0]), Path(emit.GENERATOR))
            return original_run(cmd, *args, **kwargs)
        with patch.object(subprocess, "run", without_generator):
            code, again = aot.probe("run", self.rom)
        self.assertEqual(code, 0, again)
        self.assertEqual(again["execution"], first["execution"])
        self.assertEqual(list((aot.CACHE/"units/native").iterdir()), before)
        self.assertNotEqual(again["preparation"], first["preparation"])
        generated, = (aot.CACHE/"units/generated").glob("*/code.c")
        original = generated.read_bytes()
        generated.write_bytes(original + b"damaged")
        rom[33] ^= 1
        self.rom.write_bytes(rom)
        with self.assertRaisesRegex(ValueError, "Damaged generated code"):
            aot.probe("run", self.rom)
        generated.write_bytes(original)
        with obj.open("ab") as stream:
            stream.write(b"damaged")
        rom[34] ^= 1
        self.rom.write_bytes(rom)
        with self.assertRaisesRegex(ValueError, "Damaged native unit"):
            aot.probe("run", self.rom)

    @unittest.skipUnless(GPU, "requires the verified Original GPU")
    def test_gpu_implementation_keeps_cpu_units(self):
        self.rom.write_bytes(image())
        compiler, spec = aot.inputs(aot.snapshot(self.rom)[0], True)
        unit = self.rom.parent/"interface.cpp"
        unit.write_text('#include "original_gpu.hpp"\nunsigned words(unsigned op) { return n64::command_words(op); }')
        includes = [("/I" if aot.WIN else "-I") + str(aot.ROOT/"src/runtime")]
        first = aot.native_unit(compiler, spec, unit, includes, [], 60)
        changed = json.loads(json.dumps(spec))
        changed["original_gpu"]["library"] = "0"*64
        with patch.object(subprocess, "run", side_effect=RuntimeError("compiler invoked")):
            self.assertEqual(aot.native_unit(compiler, changed, unit, includes, [], 60), first)
            changed["original_gpu"]["inputs"]["src/runtime/original_gpu.hpp"] = "1"*64
            with self.assertRaisesRegex(RuntimeError, "compiler invoked"):
                aot.native_unit(compiler, changed, unit, includes, [], 60)

    @unittest.skipUnless(GPU and aot.WIN, "requires Windows checkpoint compression and Original GPU")
    def test_checkpoint_renderer_cache(self):
        from checkpoint import Checkpoint
        self.rom.write_bytes(image())
        compiler, spec = aot.inputs(aot.snapshot(self.rom)[0], True)
        spec["checkpoint"] = Checkpoint.build_inputs()
        first = aot.checkpoint_unit(compiler, spec, 120)
        with patch.object(subprocess, "run", side_effect=RuntimeError("compiler invoked")):
            spec["roots"] = [0x80004000]
            self.assertEqual(aot.checkpoint_unit(compiler, spec, 120), first)
            for group, key in (("checkpoint", "rdp_journal.hpp"), ("original_gpu", "shaders")):
                changed = json.loads(json.dumps(spec))
                changed[group][key] = "0"*64
                with self.assertRaisesRegex(RuntimeError, "compiler invoked"):
                    aot.checkpoint_unit(compiler, changed, 120)
            first.write_bytes(b"damaged")
            with self.assertRaisesRegex(ValueError, "Damaged native unit"):
                aot.checkpoint_unit(compiler, spec, 120)

    @unittest.skipUnless(GPU and aot.WIN, "requires Windows checkpoint compression and Original GPU")
    def test_checkpoint_gpu_chunks(self):
        from bootstrap_gpu import LIB
        from checkpoint import Checkpoint
        self.rom.write_bytes(image())
        compiler, spec = aot.inputs(aot.snapshot(self.rom)[0], True)
        spec["checkpoint"] = Checkpoint.build_inputs()
        renderer = aot.checkpoint_unit(compiler, spec, 120)
        exe = self.rom.parent/"replay.exe"
        subprocess.run([compiler, *aot.FLAGS, "/DN64_CHECKPOINT", "/I"+str(aot.ROOT/"src/runtime"),
                        "/I"+str(aot.ROOT/"src/content"), aot.ROOT/"tests/original_gpu.cpp",
                        renderer, aot.CONTENT, LIB, "winmm.lib", "cabinet.lib", f"/Fe{exe}"],
                       cwd=exe.parent, check=True, timeout=120)
        subprocess.run([exe], cwd=exe.parent, check=True, timeout=60)

    def test_partitioned_homebrew(self):
        self.rom.write_bytes(image())
        partition = emit.resident_parts
        with patch.object(emit, "resident_parts", lambda blocks, shared: partition(blocks, shared, 6)):
            code, result = aot.probe("run", self.rom)
        self.assertEqual(code, 0, result)
        receipt = json.loads((aot.CACHE/result["preparation"]/"receipt.json").read_bytes())
        # Dispatcher, RSP, machine and at least two resident parts.
        self.assertGreaterEqual(len(receipt["objects"]), 5)
        state = result["execution"]
        self.assertEqual((state["reason"], state["retired"], state["stores"]),
                         ("breakpoint", 922575, 76800))

    def test_homebrew(self):
        rom = image()
        self.rom.write_bytes(rom)
        self.assertEqual(aot.probe("analyze", self.rom)[1]["mapped_words"], 31)
        self.assertFalse(aot.CACHE.exists())
        status, first = aot.probe("prepare", self.rom)
        self.assertEqual(status, 0)
        self.assertFalse(first["reused"])
        if not aot.WIN:
            # The C++ driver may be a symlink to a C driver (Clang).
            receipt = json.loads((aot.CACHE / first["preparation"] / "receipt.json").read_bytes())
            self.assertIn("c++", receipt["inputs"]["compiler"])
        status, result = aot.probe("run", self.rom)
        self.assertEqual(status, 0)
        self.assertTrue(result["reused"])
        state = result["execution"]
        self.assertEqual((state["reason"], state["pc"]), ("breakpoint", "0x80000430"))
        self.assertEqual((state["retired"], state["stores"]), (922575, 76800))
        self.assertEqual((state["v0"], state["v1"]), (76800, 95))
        self.assertEqual(state["vi"], dict(control=2, origin=1048576, width=320))
        pixels = b"".join(struct.pack(">H", ((x // 4 & 31) << 11) | ((y & 31) << 6) | 31)
                          for y in range(240, 0, -1) for x in range(320, 0, -1))
        self.assertEqual(state["written_bytes_at_origin"], len(pixels))
        self.assertEqual(state["origin_sha256"], hashlib.sha256(pixels).hexdigest())
        exe = aot.CACHE / result["preparation"] / aot.BINARY
        actual = subprocess.check_output([exe, "--vi-bytes"], input=TEXT, timeout=15)
        self.assertEqual(actual, pixels)
        if CAPTURE:
            save_frame(actual)
        for unit in (2, 4):
            self.rom.write_bytes(b"".join(rom[i:i+unit][::-1] for i in range(0, len(rom), unit)))
            status, other = aot.probe("run", self.rom)
            self.assertEqual(status, 0)
            self.assertEqual(result, other)
        self.rom.write_bytes(rom)
        for payload in (TEXT[:-1], TEXT + b"\0", bytes(len(TEXT))):
            run = subprocess.run([exe], input=payload, capture_output=True, timeout=15)
            self.assertEqual(run.returncode, 1)
        with exe.open("ab") as binary:
            binary.write(b"damaged")
        with self.assertRaisesRegex(ValueError, "Damaged preparation"):
            aot.probe("run", self.rom)

    def test_resume_inside_compiled_block(self):
        # After the first iteration JR enters the middle of the same
        # translated block. Replaying the prefix would reset the loop.
        for offset in (0x414, 0x418, 0x41c):
            state = self.execute("breakpoint", 0x3c088000, 0x35080000 | offset,
                                 0x24020000, 0x24030000, 0x24420001, 0x24040007,
                                 0x00000019, 0x24630001, 0x34090002, 0x10690003,
                                 0, 0x01000008, 0, 13)["execution"]
            self.assertEqual((state["v0"], state["v1"]), (1, 2))
        self.execute("unresolved native target", 0x3c088000, 0x35080401, 0x10000001, 0, 0x01000008, 0)

    def test_direct_entry_into_delay_slot(self):
        state = self.execute("breakpoint", 0x24020000, 0x10000000, 0x24420001, 13)["execution"]
        self.assertEqual(state["v0"], 2)

    def test_partial_word_and_annulled_delay_slot(self):
        # Copy 0x89abcdef through an unaligned word, then annul a faulting load.
        state = self.execute("breakpoint", 0x3c08a010, 0x3c0989ab, 0x3529cdef,
                             0xa9090001, 0xb9090004, 0x89020001, 0x99020004,
                             0x91030004, 0x55080001, 0x8d000001, 0x24000005, 13)["execution"]
        self.assertEqual((state["v0"], state["v1"]), (0xffffffff89abcdef, 0xef))
        self.assertEqual(state["retired"], 10)

    def test_cold_handoff_and_separate_receipts(self):
        rom = image()
        self.rom.write_bytes(rom)
        with self.assertRaisesRegex(ValueError, "IPL3"):
            aot.probe("analyze", self.rom, ipl3=True)
        # Read the header via SP DMEM, then check the cold flags and stack in IMEM.
        words = [0x3c08a400, 0x8d020008, 0x02754820, 0xafa9fffc, 0x8fa3fffc,
                 0x40806800, 0x40804800, 0x40805800, 0x3c08a470, 0x8d09000c,
                 0x25290014, 0xad09000c, 0xad000008, 0x3c0aa430, 0x240b010f,
                 0xad4b0000, 0x3c0ca3f8, 0x3c0d1808, 0x35ad2838, 0xad8d0008,
                 0xad800014, 0x3c0e8000, 0xad8e0004, 13]
        struct.pack_into(f">{len(words)}I", rom, 64, *words)
        self.rom.write_bytes(rom)
        status, boot = aot.probe("run", self.rom, ipl3=True)
        self.assertEqual(status, 0)
        self.assertEqual(boot["ipl3_sha256"], hashlib.sha256(rom[64:4096]).hexdigest())
        state = boot["execution"]
        self.assertEqual((state["v0"], state["v1"], state["sp"]), (0xffffffff80000400, 0, 0xa4001ff0))
        self.assertEqual((state["software_ip"], state["count_write"], state["compare"]), (0, 0, 0))
        self.assertEqual((state["ri_select"], state["dram_delay"], state["dram_id"], state["dram_refresh_row"]),
                         (20, 0x28381808, 0x80000000, 0))
        status, app = aot.probe("run", self.rom)
        self.assertEqual(status, 0)
        self.assertNotEqual(app["preparation"], boot["preparation"])
        self.assertNotIn("sp", app["execution"])
        self.assertNotIn("ri_select", app["execution"])

    def test_unknown_imem(self):
        rom = image()
        struct.pack_into(">3I", rom, 64, 0x3c08a400, 0x8d021000, 13)
        self.rom.write_bytes(rom)
        status, boot = aot.probe("run", self.rom, ipl3=True)
        self.assertEqual(status, 3)
        self.assertEqual(boot["execution"]["reason"], "unknown SP memory byte")
        self.assertEqual(boot["execution"]["detail"], "0x4001000")

    def test_pif_identity(self):
        path = self.rom.with_suffix(".bin")
        self.rom.write_bytes(image())
        for size in (1983, 1984, 1985):
            path.write_bytes(bytes(size))
            with self.assertRaisesRegex(ValueError, "Unknown PIF"):
                aot.probe("analyze", self.rom, ipl3=True, pif=path)
        with self.assertRaisesRegex(ValueError, "requires --ipl3"):
            aot.probe("run", self.rom, pif=path)

    def boot_image(self, payload):
        # Original synthetic boot. PI brings in a small application. The SP
        # executes an independent program from IMEM, then a copied stub calls
        # the cartridge entry. No proprietary firmware is needed by this test.
        rom = image(payload)
        words = [
            0x3c08a460, 0x24090400, 0xad090000, 0x3c091000, 0x35291000, 0xad090004,
            0x24090000 + len(payload)-1, 0xad09000c, 0x8d0a0010, 0x314a0001, 0x1540fffd, 0,
            0x3c0ba400, 0x3c092403, 0x35290001, 0xad691000, 0x2409000d, 0xad691004,
            0x3c0ca404, 0x24090001, 0xad890010, 0x8d8a0010, 0x314a0001, 0x1140fffd, 0,
            0x3c088000, 0x35080080, 0x8d690180, 0xad090000, 0x8d690184, 0xad090004,
            0x8d690188, 0xad090008, 0x01000008, 0,
        ]
        struct.pack_into(f">{len(words)}I", rom, 64, *words)
        struct.pack_into(">3I", rom, 0x180, 0x8d6c0008, 0x01800008, 0)
        self.rom.write_bytes(rom)

    def test_repeated_register_span(self):
        # Re-enter a resident span with a loop-carried source and consume
        # its last pending register in the branch immediately after it.
        words = [0x24020000, 0x24080005, 0x24420001, 0x24430007, 0x2508ffff,
                 0x1500fffc, 0, 13]
        self.boot_image(struct.pack(">8I", *words))
        status, result = aot.run_passes("run", self.rom, ipl3=True, passes=4)
        self.assertEqual(status, 0, result)
        state = result["execution"]
        self.assertEqual((state["v0"], state["v1"]), (5, 12))

    def test_offline_boot_transfers(self):
        self.boot_image(struct.pack(">4I", 0x3c0ca040, 0x8d820000, 0x2403002a, 13))
        for expected in ("unprepared RSP code", "unprepared physical code", "breakpoint"):
            status, run = aot.probe("run", self.rom, ipl3=True)
            state = run["execution"]
            self.assertEqual(state["reason"], expected)
            self.assertNotIn("observed_imem", state)
        self.assertEqual(status, 0)
        self.assertEqual((state["rsp_retired"], state["pi_bytes"]), (2, 16))
        self.assertTrue(state["rsp_break"])
        self.assertGreater(state["application_start"], 0)
        self.assertEqual((state["absent_reads"], state["v0"], state["v1"]), (1, 0, 42))
        self.assertEqual(run["relocation"], [0x80000080, 0x140, 12])
        self.assertTrue(aot.probe("run", self.rom, ipl3=True)[1]["reused"])
        status, short = aot.probe("run", self.rom, ipl3=True, steps=1)
        self.assertTrue(short["reused"])
        self.assertEqual(status, 3)
        self.assertEqual((short["execution"]["reason"], short["execution"]["retired"]),
                         ("instruction limit", 1))

    def test_guest_exception_in_delay_slot(self):
        # Install a 16-byte vector, then fault in a branch slot. The handler
        # reads Cause and EPC, enables CU1 and retries the original branch.
        words = [0x3c088000, 0x40806800, 0x40806000]
        for offset in range(0, 16, 4):
            words.extend((0x8d090440 + offset, 0xad090180 + offset))
        words.extend((0x10000001, 0x44800000, 13, 0, 0,
                      0x3c1a8000, 0x275a0450, 0x03400008, 0,
                      0x40026800, 0x40037000, 0x3c092000, 0x35290002, 0x40896000, 0x42000018))
        self.boot_image(struct.pack(">26I", *words))
        # Only the RSP and relocated stub require offline observations.
        # ERET can now resume at the original branch within a compiled block.
        status, result = aot.run_passes("run", self.rom, ipl3=True, passes=3)
        self.assertEqual(result["passes"], 3)
        self.assertNotIn("new_mapping_for_next_preparation", result)
        self.assertEqual(result["execution"]["reason"], "breakpoint")
        replay_status, replay = aot.probe("run", self.rom, ipl3=True)
        self.assertEqual(replay_status, status)
        self.assertTrue(replay["reused"])
        self.assertEqual(replay["execution"], result["execution"])
        state = result["execution"]
        self.assertEqual(status, 0, state)
        self.assertEqual((state["fp_faults"], state["eret"]), (1, 1))
        self.assertEqual((state["v0"], state["v1"]), (0xffffffff9000002c, 0xffffffff8000042c))
        self.assertEqual(state["cp0_status"], 0x20000000)

    def test_cpu_dp_registers(self):
        state = self.execute("breakpoint", 0x3c08a410, 0x240903c2, 0xad09000c, 0x8d02000c,
                             0x24090407, 0xad090000, 0x8d030000, 13)["execution"]
        self.assertEqual((state["v0"], state["v1"]), (0x81, 0x400))

    def test_guest_tlb_refill(self):
        # Install only the refill vector. A missing load in the branch slot
        # must set BadVAddr and BD, then resume after the guest maps page 0.
        words = [0x3c088000, 0x40806800, 0x40806000]
        for offset in range(0, 16, 4):
            words.extend((0x8d090440 + offset, 0xad090000 + offset))
        words.extend((0x10000001, 0x8c0a2400, 13, 0, 0,
                      0x3c1a8000, 0x275a0450, 0x03400008, 0,
                      0x40026800, 0x40034000, 0x40800000, 0x40802800, 0x24090007,
                      0x40891000, 0x40891800, 0x24092000, 0x40895000, 0x42000002, 0x42000018))
        self.boot_image(struct.pack(f">{len(words)}I", *words))
        status, result = aot.run_passes("run", self.rom, ipl3=True, passes=5)
        state = result["execution"]
        self.assertEqual(status, 0, state)
        self.assertEqual((state["v0"], state["v1"], state["eret"]), (0xffffffff80000008, 0x2400, 1))

    def test_empty_pi_domain(self):
        run = self.execute("breakpoint", 0x3c08bff0, 0x8d020000, 0x8d031234, 13)
        self.assertEqual((run["execution"]["v0"], run["execution"]["v1"]), (0, 0x12341234))
        self.execute("unimplemented physical address", 0x3c08bff0, 0xad000000, 13)

    def test_cold_ram_probe(self):
        # Read untouched installed RAM via KSEG1, invert and verify via KSEG0.
        self.boot_image(struct.pack(">9I", 0x3c08a030, 0x8d020000, 0x240affff, 0x004a5826,
                                    0xad0b0000, 0x3c098030, 0x8d230000, 0xad020000, 13))
        status, result = aot.run_passes("run", self.rom, ipl3=True, passes=4)
        self.assertEqual(status, 0, result)
        self.assertEqual((result["execution"]["v0"], result["execution"]["v1"]), (0, 0xffffffffffffffff))

    def test_sparse_tlb_probe(self):
        # No tag on cold boot. Install index 7 with both V bits clear.
        run = self.execute("breakpoint", 0x24082000, 0x40885000, 0x42000008, 0x40020000,
                           0x24090007, 0x40890000, 0x40802800, 0x40801000, 0x40801800,
                           0x42000002, 0x42000008, 0x40030000, 13)["execution"]
        self.assertEqual((run["v0"], run["v1"]), (0xffffffff80000000, 7))

    def test_float_conversion_and_tlb_probe(self):
        # Index 0 is global. Only its VPN matters even with an unknown initial ASID.
        state = self.execute("breakpoint", 0x40085000, 0x310800ff, 0x40802800, 0x2409001f,
                             0x240a0007, 0x408a1000, 0x408a1800, 0x3c0b8000, 0x408b5000,
                             0x40890000, 0x42000002, 0x2529ffff, 0x0521fffc, 0,
                             0x40800000, 0x240a2000, 0x408a5000, 0x42000002, 0x01484025,
                             0x40885000, 0x42000008, 0x40020000, 0x42000001, 0x40021000,
                             0x44c0f800, 0x44820000, 0x468000a0, 0x46021102, 0x24090001,
                             0x44c9f800, 0x460021a4, 0x44033000, 13)["execution"]
        self.assertEqual(state["tlb_writes"], 33)
        self.assertEqual((state["v0"], state["v1"]), (7, 49))

    def run_task(self, code, *, original_gpu=False, overlay=None):
        # DMA a new task into the same IMEM address as the boot program and
        # run it. An overlay (IMEM offset, words) then replaces part of the
        # task for a second run from IMEM 0.
        def load(offset, source, words):
            return [0x240a1000 + offset, 0xad0a0000, 0x240a0000 + source, 0xad0a0004,
                    0x240a0000 + len(words)*4-1, 0xad0a0008, 0x8d0a0018, 0x1540fffe, 0, 0]
        start = [0x240a0005, 0xad0a0010, 0x8d020010, 0x30420001, 0x1040fffd, 0]
        runs = [(0, code)] + ([overlay] if overlay else [])
        finish = [0x3c0ba400, 0x8d630020, 13, 0, 0]
        size = 3 + len(runs)*(len(start) + 10) + len(runs)-1 + len(finish)
        finish += [0] * (size % 2)
        words, source = [0x3c08a404, 0x3c09a408, 0xad200000], 0x400 + 4*(size + size % 2)
        for n, (offset, chunk) in enumerate(runs):
            words += [0xad200000] * bool(n) + load(offset, source, chunk) + start
            source += 4*len(chunk)
        words += finish + [word for _, chunk in runs for word in chunk]
        self.boot_image(struct.pack(f">{len(words)}I", *words))
        return aot.run_passes("run", self.rom, ipl3=True, passes=3 + len(runs), original_gpu=original_gpu)

    def test_rsp_task_replaces_boot_imem(self):
        # VNXOR, VOR and a vector store/load round trip, followed by a
        # scalar halfword and word transfer through DMEM back to the CPU.
        status, result = self.run_task([0x4a01086d, 0x4a0108aa, 0xe8022002, 0xc8032002,
                                        0x48021800, 0xa4020032, 0x84040032, 0xac040020, 13, 0])
        state = result["execution"]
        self.assertEqual(status, 0, state)
        self.assertEqual((state["task_loads"], state["task_instructions"]), (1, 9))
        self.assertEqual((state["sp_dma"], state["rsp_retired"]), (1, 11))
        self.assertEqual(state["v1"], 2**64-1)

    def test_rsp_delay_slot_crosses_dispatch_page(self):
        # Branch at 0xfc. Its delay slot and target are on the next page.
        code = [0]*63 + [0x10000002, 0x2402002a, 0x24020001, 0xac020020, 13]
        status, result = self.run_task(code)
        state = result["execution"]
        self.assertEqual(status, 0, state)
        self.assertEqual((state["task_instructions"], state["v1"]), (67, 42))

    def test_rsp_jump_and_link_register(self):
        # JALR $ra, $s8 to IMEM 0x14 links pc+8 and runs its delay slot.
        # Both $s8 and $ra are then stored as one word: (ra << 8) | v0.
        code = [0x241e0014, 0x03c0f809, 0x24020007, 13, 0,
                0x001f2200, 0x00822025, 0xac040020, 13, 0]
        status, result = self.run_task(code)
        state = result["execution"]
        self.assertEqual(status, 0, state)
        self.assertEqual(state["v1"], (12 << 8) | 7)

    def test_rsp_delay_slot_after_overlay_branch(self):
        # The base task first runs through its NOP at IMEM 0x0c and stores
        # 0x107. An overlay then ends with JALR $ra, $s8 at 0x0c, so the base
        # task's 0x10 becomes a delay slot: the second run must continue at
        # 0x20 and store 7, not fall through to 0x14.
        code = [0x241e0020, 0, 0, 0, 0x24020007, 0x24420100, 0xac020020, 13,
                0xac020020, 13, 0, 0]
        status, result = self.run_task(code, overlay=(8, [0, 0x03c0f809]))
        state = result["execution"]
        self.assertEqual(status, 0, state)
        self.assertEqual((state["sp_dma"], state["v1"]), (2, 7))

    def test_rsp_transpose(self):
        # DMEM 0x40..0x4f contains 01..10. LTV starts at byte 2 and
        # STV stores the same diagonal at 0x21, wrapping byte 02 to 0x20.
        code = []
        for n in range(4):
            code.extend([0x3c020102 + n*0x404, 0x34420304 + n*0x404, 0xac020040 + 4*n])
        code.extend([0x24030021, 0xc8135904, 0xe8705900, 13])
        status, result = self.run_task(code)
        self.assertEqual(status, 0, result["execution"])
        self.assertEqual(result["execution"]["v1"], 0x02030405)

    def test_rsp_load_right(self):
        # Fill v1 with FF. LRV at 0x56 - 16 with element 4 takes just
        # two bytes from 0x40. Aligned and empty loads preserve the result.
        status, result = self.run_task([0x4a01086d, 0x3c021122, 0x34423344, 0xac020040,
                                        0x24010056, 0xc8212a7f, 0xc8012804, 0xc8212b80,
                                        0xe8011608, 13])
        self.assertEqual(status, 0, result["execution"])
        self.assertEqual(result["execution"]["v1"] & 0xffffffff, 0xffff1122)

    def test_rsp_display_list_boundary(self):
        status, result = self.run_task([0x34010800, 0x40814000, 0x40814800,
                                        0x24210008, 0x40814800, 13])
        self.assertEqual(status, 3)
        state = result["execution"]
        self.assertEqual((state["reason"], state["detail"]), ("unsubmitted RDP commands", "0x800"))
        self.assertFalse(state["rsp_break"])

    def test_rsp_integer_accumulation(self):
        # Each lane starts at -1. VMUDH and VMADH add two products of +1
        # into the middle of the 48-bit accumulator before SQV.
        status, result = self.run_task([0x4a01086d, 0x4a010887, 0x4a01088f, 0xe8022002, 13, 0])
        self.assertEqual(status, 0, result["execution"])
        self.assertEqual(result["execution"]["v1"], 0x00020002)

    def test_rsp_experiments_against_aot(self):
        # A long straight-line task leaves enough room for a worker lead.
        # Its signed dot product straddles a generated dispatch page.
        code = [0x4a01086d] + [0]*445 + [0x4a010887, 0x4a01088f, 0x4a01088f,
                                          0xe8022002, 13, 0]
        with patch.dict(os.environ, N64_RSP_HLE="0", N64_RSP_PARALLEL="0"):
            status, ref = self.run_task(code)
        self.assertEqual(status, 0, ref)
        self.assertEqual(ref["execution"]["v1"], 0x00030003)
        run = subprocess.run
        for hle, worker in ((1, 0), (0, 1), (1, 1)):
            diagnostics = []
            def capture(cmd, *args, **kwargs):
                if Path(cmd[0]).name != aot.BINARY:
                    return run(cmd, *args, **kwargs)
                result = run(cmd, *args, **kwargs, stderr=subprocess.PIPE)
                diagnostics.append(result.stderr.decode(errors="replace"))
                return result
            with patch.dict(os.environ, N64_RSP_HLE=str(hle), N64_RSP_PARALLEL=str(worker)), \
                    patch.object(subprocess, "run", capture):
                status, test = aot.probe("run", self.rom, ipl3=True)
            self.assertEqual(status, 0, diagnostics)
            self.assertEqual(test["execution"], ref["execution"])
            if hle:
                self.assertRegex(diagnostics[-1], r"HLE groups [1-9]")
            if worker:
                self.assertRegex(diagnostics[-1], r"advanced boundaries [1-9]")

    def test_rsp_reciprocal(self):
        # Reciprocal of zero returns 0x7fffffff. Read the latched high
        # half into lane 1, preserving the low result in lane 0.
        status, result = self.run_task([0x4a01086c, 0x4a0100b0, 0x4a0108b2, 0xe8022002, 13, 0])
        self.assertEqual(status, 0, result["execution"])
        self.assertEqual(result["execution"]["v1"] & 0xffffffff, 0xffff7fff)

    @unittest.skipUnless(GPU, "requires --original-gpu and a Vulkan device")
    def test_texture_dependencies(self):
        from bootstrap_gpu import LIB
        exe = self.rom.parent / ("dependencies.exe" if aot.WIN else "dependencies")
        include = "/I" if aot.WIN else "-I"
        output = ["winmm.lib", f"/Fe{exe}"] if aot.WIN else ["-ldl", "-o", exe]
        subprocess.run(["clang-cl.exe" if aot.WIN else "c++", *aot.FLAGS,
                        ("/D" if aot.WIN else "-D") + "N64_ORIGINAL_GPU",
                        include+str(aot.ROOT/"src/runtime"), include+str(aot.ROOT/"src/content"),
                        include+str(aot.SOURCE/"include"), aot.ROOT/"tests/runtime_variants.cpp",
                        aot.ROOT/"src/runtime/machine.cpp", aot.CONTENT, LIB, *output],
                       cwd=exe.parent, check=True, timeout=120)
        subprocess.run([exe], cwd=exe.parent, check=True, timeout=60)

    @unittest.skipUnless(GPU, "requires --original-gpu and a Vulkan device")
    def test_rsp_original_gpu(self):
        # The last 48 bytes of this task are an RDP fill and FullSync.
        task = [0x34010478, 0x40814000, 0x24210030, 0x40814800, 13, 0,
                0x3f10013f, 0x1000, 0x2d000000, (320 << 14) | (240 << 2),
                0x2f300000, 0, 0x37000000, 0xf80107c1,
                0x36000000 | (319 << 14) | (239 << 2), 0, 0x29000000, 0]
        status, result = self.run_task(task, original_gpu=True)
        state = result["execution"]
        self.assertEqual(status, 0, state)
        self.assertEqual((state["rdp_commands"], state["full_syncs"]), (6, 1))
        self.assertEqual(state["rdp_changed_bytes"], 320 * 240 * 2)
        self.assertEqual(state["dp_current"], state["dp_end"])
        task[6] = 0x01000000  # internal renderer controls are never guest commands
        status, result = self.run_task(task, original_gpu=True)
        self.assertEqual(status, 3)
        self.assertEqual(result["execution"]["reason"], "unsupported RDP command")

    def scan_after_fill(self, write):
        # An RDP fill of a 320x240 16-bit image at 0x1000, then VI scans it.
        # `write` stores two white pixels at line 120, column 160 never, before
        # the first scanned field, or right after it; the run stops before the next.
        vi = {0: 0x320e, 1: 0x1000, 2: 320, 3: 2, 5: 0x03e52239, 6: 525, 7: 0xc15, 8: 0x0c150c15,
              9: 0x006c02ec, 10: 0x002501ff, 11: 0x000e0204, 12: 0x200, 13: 0x400}
        setup = [0x3c08a440]
        for index, value in vi.items():
            setup += [0x3c090000 | value >> 16, 0x35290000 | value & 0xffff, 0xad090000 | index*4]
        # Spin until VI_CURRENT decreases: a field ended and was scanned.
        wait = [0x8d0a0010, 0x01405825, 0x8d0a0010, 0x014b602b, 0x1180fffc, 0]
        store = [0x3c0e8001, 0x240dffff, 0xadcd3d40]
        cpu = setup + (store if write == "before" else []) + wait + (store if write == "after" else [])
        head = [0x3c08a404, 0x3c09a408, 0xad200000, 0x240a1000, 0xad0a0000]
        tail = [0x8d0a0018, 0x1540fffe, 0, 0, 0x240a0005,
                0xad0a0010, 0x8d020010, 0x30420001, 0x1040fffd, 0, *cpu, 13, 0, 0]
        tail += [0] * ((len(head) + 4 + len(tail)) % 2)  # DP addresses are doubleword aligned.
        task_at = 0x400 + 4*(len(head) + 4 + len(tail))
        task = [0x34010000 | task_at + 24, 0x40814000, 0x24210030, 0x40814800, 13, 0,
                0x3f10013f, 0x1000, 0x2d000000, (320 << 14) | (240 << 2),
                0x2f300000, 0, 0x37000000, 0xf80107c1,
                0x36000000 | (319 << 14) | (239 << 2), 0, 0x29000000, 0]
        words = head + [0x240a0000 | task_at, 0xad0a0004, 0x240a0000 + len(task)*4-1, 0xad0a0008] + tail + task
        self.boot_image(struct.pack(f">{len(words)}I", *words))
        status, result = aot.run_passes("run", self.rom, ipl3=True, passes=4, original_gpu=True)
        self.assertEqual(status, 0, result)
        state = result["execution"]
        self.assertEqual((state["full_syncs"], state["vi_scans"], state["scan_height"]), (1, 1, 240), state)
        return state

    @unittest.skipUnless(GPU, "requires --original-gpu")
    def test_cpu_write_waits_for_deferred_scanout(self):
        plain, before, after = (self.scan_after_fill(write) for write in (None, "before", "after"))
        self.assertNotEqual(before["scan_sha256"], plain["scan_sha256"])
        # The field scanned before the store shows the RDP fill.
        self.assertEqual(after["scan_sha256"], plain["scan_sha256"])
        if after.get("deferred_scans"):
            self.assertEqual((plain["scan_write_waits"], after["scan_write_waits"]), (0, 1))

    @unittest.skipUnless(GPU and bootstrap_session.RECEIPT.is_file(),
                         "requires the locked SDL session and --original-gpu")
    def test_sdl_session_preserves_guest_result(self):
        self.boot_image(struct.pack(">2I", 0x2402002a, 13))
        status, baseline = aot.run_passes("run", self.rom, ipl3=True, passes=4, original_gpu=True)
        self.assertEqual(status, 0, baseline)
        with patch.dict(os.environ, {"SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy"}):
            code, played = aot.probe("run", self.rom, ipl3=True, original_gpu=True, play=True)
        self.assertEqual(code, 0, played)
        self.assertEqual(played["execution"], baseline["execution"])
        exe = aot.CACHE / played["preparation"] / aot.BINARY
        invalid = subprocess.run([exe, "--steps", "1", "--play"], input=b"", timeout=10)
        self.assertEqual(invalid.returncode, 2)  # Refuse before reading the ROM.
        self.assertNotEqual(played["preparation"], baseline["preparation"])
        self.assertEqual(played["execution"]["v0"], 42)

    def test_div_s_masked_zero(self):
        # DIV.S overwrites its first operand, then CVT.D.S consumes the signed infinity.
        state = self.execute("breakpoint", 0x3c080100, 0x35080804, 0x44c8f800,
                             0x3c093f80, 0x3c0a8000, 0x44890000, 0x448a1000, 0x46020003,
                             0x44020000, 0x4443f800, 0x46000121, 13)["execution"]
        self.assertEqual((state["v0"], state["v1"]), (0xffffffffff800000, 0x01008824))
        self.assertEqual(state["fcsr"], 0x01000824)

    def test_masked_float_overflow_and_infinity(self):
        def program(sign=0, enables=0x800):
            return [0x3c080100, 0x35080000 | enables, 0x44c8f800,
                    0x3c097f7f | (sign << 15), 0x3529ffff, 0x3c0a40a0,
                    0x44890000, 0x448a1000, 0x46020102]
        for sign in (0, 1):
            state = self.execute("breakpoint", *program(sign), 0x44022000, 0x4443f800, 13)["execution"]
            self.assertEqual(state["v0"], 0xffffffffff800000 if sign else 0x7f800000)
            self.assertEqual(state["v1"], 0x01005814)
        for exponent, result, control in ((0x7280, 0x7f7fffff, 0x01001804),
                                          (0x7300, 0x7f800000, 0x01005814)):
            words = program()
            words[5], words[8] = 0x3c0a0000 | exponent, 0x46020100
            state = self.execute("breakpoint", *words, 0x44022000, 0x4443f800, 13)["execution"]
            self.assertEqual((state["v0"], state["v1"]), (result, control))
        state = self.execute("breakpoint", *program(), 0x46022200, 0x46081283, 0x46004304,
                             0x4608103c, 0x44025000, 0x4443f800, 13)["execution"]
        self.assertEqual((state["v0"], state["v1"]), (0, 0x01800814))
        for enable in (0x80, 0x200):
            self.execute("enabled overflow or inexact exception", *program(enables=0x800 | enable), 13)

    def test_single_underflow_flush(self):
        def program(sign, control=0x0800, factor=0x3f000000):
            return [0x3c080100, 0x35080000 | control, 0x44c8f800,
                    0x3c090080 | (sign << 15), 0x3c0a0000 | (factor >> 16),
                    0x354a0000 | (factor & 65535), 0x44890000, 0x448a1000,
                    0x46020102, 0x44022000, 0x4443f800, 13]
        for sign in (0, 1):
            state = self.execute("breakpoint", *program(sign))["execution"]
            self.assertEqual(state["v0"], 0xffffffff80000000 if sign else 0)
            self.assertEqual(state["v1"], 0x0100380c)
        rounded = self.execute("breakpoint", *program(0, factor=0x3f7fffff))["execution"]
        self.assertEqual((rounded["v0"], rounded["v1"]), (0x00800000, 0x01001804))
        for enable in (0x0080, 0x0100):
            self.execute("unsupported single underflow", *program(0, 0x0800 | enable))
        # FS clear keeps the unsupported unimplemented-operation path explicit.
        code = program(0)
        code[0] = 0x3c080000
        self.execute("unsupported single underflow", *code)

    @unittest.skipUnless(GPU and bootstrap_session.RECEIPT.is_file(),
                         "requires the locked SDL session and --original-gpu")
    def test_sdl_keeps_completed_sram_when_preparation_is_needed(self):
        words = [0x3c08a460, 0x24090400, 0xad090000, 0x3c090800, 0xad090004,
                 0x24090007, 0xad090008, 0x8d0a0010, 0x314a0001, 0x1540fffd, 0,
                 0x3c088000, 0x8d190448, 0x0320f809, 0, 13, 0x2402002a, 13, 0x80000440]
        self.boot_image(struct.pack(">19I", *words))
        sha = hashlib.sha256(self.rom.read_bytes()).hexdigest()
        target = self.rom.parent/"isolated"
        with patch.object(aot.sram, "BOARDS", {sha}), patch.object(aot.sram, "SAVES", target), \
                patch.dict(os.environ, {"SDL_VIDEODRIVER": "dummy", "SDL_AUDIODRIVER": "dummy"}):
            for expected in ("unprepared RSP code", "unprepared physical code"):
                _, prepared = aot.probe("run", self.rom, ipl3=True, original_gpu=True)
                self.assertEqual(prepared["execution"]["reason"], expected)
            code, stopped = aot.probe("run", self.rom, ipl3=True, original_gpu=True, play=True)
            self.assertEqual(code, 3, stopped)
            self.assertTrue(stopped["new_mapping_for_next_preparation"])
            self.assertEqual(stopped["execution"]["sram_writes"], 1)
            self.assertEqual((target/(sha+".sra")).read_bytes(), struct.pack(">2I", *words[:2])+bytes(32760))

    def test_rate_arithmetic(self):
        # Divide 7.0 by 2.0, compare against 7.0, then read an unsigned quotient.
        state = self.execute("breakpoint", 0x44c0f800, 0x3c0840e0, 0x3c094000, 0x44880000,
                             0x44891000, 0x46020103, 0x4600203c, 0x44022000,
                             0x2408ffff, 0x24090002, 0x0109001b, 0x00001812, 13)["execution"]
        self.assertEqual((state["v0"], state["v1"]), (0x40600000, 0x7fffffff))
        self.assertEqual(state["fcsr"], 0x800000)
        masked = self.execute("breakpoint", 0x24081804, 0x44c8f800, 0x4442f800, 13)
        self.assertEqual(masked["execution"]["v0"], 0x1804)
        self.execute("unsupported FPU exception cause", 0x24081080, 0x44c8f800, 13)

    def test_sp_dma_queue(self):
        # Transfer the program into DMEM, then immediately queue the
        # first eight bytes back to a different address in RDRAM.
        state = self.execute("breakpoint", 0x3c08a404, 0x24090100, 0x240a0400,
                             0xad090000, 0xad0a0004, 0x240b007f, 0xad0b0008,
                             0x240a0600, 0xad090000, 0xad0a0004, 0xad00000c,
                             0x8d020014, 0x8d0a0018, 0x1540fffe, 0, 0x3c0c8000,
                             0x8d830600, 13)["execution"]
        self.assertEqual((state["v0"], state["v1"]), (1, 0x3c08a404))
        self.assertEqual(state["sp_dma"], 2)

    def test_pi_halfword_read(self):
        # Read six bytes from cartridge offset 0x105a. The destination
        # register advances by eight, but the final two bytes stay intact.
        words = [0x3c08a460, 0x3c0d8000, 0x24091234, 0xada90604,
                 0x24090600, 0xad090000, 0x3c091000, 0x3529105a, 0xad090004,
                 0x24090005, 0xad09000c, 0x8d0a0010, 0x314a0001, 0x1540fffd, 0,
                 0xdda20600, 0x8d030000, 13, 0, 0, 0, 0, 0xaabb1122, 0x33445566]
        self.boot_image(struct.pack(">24I", *words))
        status, run = aot.run_passes("run", self.rom, ipl3=True, passes=3)
        state = run["execution"]
        self.assertEqual(status, 0, state)
        self.assertEqual((state["v0"], state["v1"], state["pi_bytes"]), (0x1122334455661234, 0x608, 102))
        self.execute("unaligned PI transfer", *words[:9], 0x24090004, 0xad09000c, 13)
        self.execute("unaligned PI transfer", *words[:4], 0x24090602, *words[5:11], 13)

    def test_sram_dma_and_restart(self):
        # The first read goes to scratch RDRAM. Write the first eight
        # program bytes back to the same SRAM offset and boot again.
        def transfer(dram, register):
            return [0x240a0000 | dram, 0xad0a0000, 0xad090004, 0xad0b0000 | register,
                    0x8d0c0010, 0x318c0001, 0x1580fffd, 0]
        code = ([0x3c08a460, 0x3c090800, 0x240b0007] + transfer(0x600, 12) +
                [0x3c0d8000, 0x8da20600, 0x240c0002, 0xad0c0010] +
                transfer(0x400, 8) + [0x3c0ea430, 0x8dc30008, 13])
        self.execute("unknown cartridge storage", *code)
        sha = hashlib.sha256(self.rom.read_bytes()).hexdigest()
        target = self.rom.parent / "isolated"
        with patch.object(aot.sram, "BOARDS", {sha}), patch.object(aot.sram, "SAVES", target):
            first = self.execute("breakpoint", *code)["execution"]
            self.assertEqual((first["v0"], first["v1"] & 16), (0, 16))
            self.assertEqual((first["sram_reads"], first["sram_writes"]), (1, 1))
            raw = (target / (sha + ".sra")).read_bytes()
            self.assertEqual(raw, struct.pack(">2I", *code[:2]) + bytes(32760))
            second = self.execute("breakpoint", *code)
            self.assertTrue(second["reused"])
            self.assertEqual(second["execution"]["v0"], code[0])

    def test_overlapping_native_overlays(self):
        self.check_overlays(False)

    def test_one_native_overlay_at_two_addresses(self):
        self.check_linked_overlay(False)

    def test_reject_changed_overlay_at_new_address(self):
        self.check_linked_overlay(True)

    def check_linked_overlay(self, corrupt):
        # Save the outer return address, make a local JAL and finish the
        # pointer in its delay slot. The second allocation needs a HI16 carry.
        link = 0x80800000
        def body(base):
            return struct.pack(">8I", 0x03e07825, 0x3c020000 | ((base+0x8020) >> 16),
                               0x0c000000 | ((base+24) >> 2 & 0x3ffffff),
                               0x24420000 | ((base+32) & 0xffff), 0x01e00008, 0,
                               0x03e00008, 0x24420001) + bytes(32)
        image = body(link) + struct.pack(">9I", 64, 0, 0, 0, 3, 0x45000004, 0x44000008, 0x4600000c, 36)
        stream = b"Yaz0" + struct.pack(">I8x", len(image)) + b"".join(
            b"\xff" + image[i:i+8] for i in range(0, len(image), 8))
        words, records = [], []
        bases = [0x80007000, 0x80008000]
        for base in bases:
            words.extend([0x3c088000, 0x35080000 | (base & 0xffff)])
            for i, (word,) in enumerate(struct.iter_unpack(">I", body(base))):
                words.extend([0x3c090000 | (word >> 16), 0x35290000 | (word & 0xffff), 0xad090000 | (4*i)])
            words.extend([0x0100f809, 0])
            if base == bases[0]:
                words.append(0x00401825)
            text, fields = aot.overlay_text(image, body(base))
            records.append([base, 512, hashlib.sha256(text).hexdigest(), fields])
        if corrupt:
            # Change an unexecuted word after the first successful binding.
            words.extend([0x24090001, 0xad09003c, 0x0100f809, 0])
        words.append(13)
        payload = struct.pack(f">{len(words)}I", *words).ljust(480, bytes(1))
        payload += struct.pack(">8I", 256, 356, 4608, 4608+len(stream), 256, 356, link, link+100)
        self.boot_image(payload + stream + bytes(-len(stream) % 8))
        aot.run_passes("run", self.rom, ipl3=True, passes=2)
        path = next(aot.CACHE.glob("*/boot.json"))
        evidence = aot.read_boot(path)
        # Only the first address was observed during preparation.
        evidence.update(roots=bases[:1], modules=records[:1])
        aot.write_boot(path, evidence)
        code, result = aot.probe("run", self.rom, ipl3=True)
        if corrupt:
            self.assertEqual(code, 3)
            self.assertEqual(result["execution"]["reason"], "unresolved native target")
            self.assertEqual(result["execution"]["detail"], hex(bases[1]))
            return
        self.assertEqual(code, 0, result["execution"])
        self.assertEqual((result["linked_loads"], result["linked_units"]), (1, 1))
        self.assertEqual(result["execution"]["v1"], 0xffffffff80007021)
        self.assertEqual(result["execution"]["v0"], 0xffffffff80008021)
        receipt = json.loads((aot.CACHE/result["preparation"]/"receipt.json").read_bytes())
        self.assertEqual(len(receipt["objects"]), 4)
        evidence.update(roots=bases, modules=records)
        aot.write_boot(path, evidence)
        code, known = aot.probe("run", self.rom, ipl3=True)
        self.assertEqual(code, 0, known["execution"])
        self.assertEqual((known["linked_loads"], known["linked_units"]), (2, 1))
        for key in ("retired", "v0", "v1", "stores", "rsp_retired"):
            self.assertEqual(known["execution"][key], result["execution"][key])
        second = json.loads((aot.CACHE/known["preparation"]/"receipt.json").read_bytes())
        self.assertEqual(second["objects"], receipt["objects"])
        evidence.update(roots=[], modules=[])
        aot.write_boot(path, evidence)
        code, unseen = aot.probe("run", self.rom, ipl3=True, precompile_overlays=True)
        self.assertEqual(code, 0, unseen["execution"])
        self.assertEqual((unseen["linked_loads"], unseen["inventory_images"]), (0, 1))
        self.assertEqual(unseen["execution"]["retired"], known["execution"]["retired"])
        self.assertEqual(unseen["execution"]["v0"], known["execution"]["v0"])
        self.assertEqual(unseen["execution"]["v1"], known["execution"]["v1"])
        third = json.loads((aot.CACHE/unseen["preparation"]/"receipt.json").read_bytes())
        self.assertEqual(third["objects"], receipt["objects"])

    @unittest.skipUnless(GPU and aot.WIN, "requires Windows checkpoint compression and Original GPU")
    def test_checkpoint_across_overlay_discovery(self):
        self.check_overlays(True)

    def check_overlays(self, restore):
        from checkpoint import Checkpoint
        checkpoint = Checkpoint(self.rom.parent) if restore else None
        # The guest installs two different routines at the same address.
        # Each adds to V0 and returns. A third, unprepared image must stop.
        words = [0x3c088000, 0x35082000, 0x24020000, 0x3c0a03e0, 0x354a0008]
        for value in (1, 2, 4):
            words.extend([0x3c092442, 0x35290000 | value, 0xad090000, 0xad0a0004,
                          0xad000008, 0x0100f809, 0])
        words.extend([13, 0])
        payload = struct.pack(f">{len(words)}I", *words)
        records = []
        for value in (1, 2, 4):
            text = struct.pack(">3I", 0x24420000 | value, 0x03e00008, 0)
            image_data = text + struct.pack(">6I", 12, 0, 0, 0, 0, 24)
            records.append([0x80002000, len(payload), hashlib.sha256(text).hexdigest(), []])
            payload += b"Yaz0" + struct.pack(">I8x", len(image_data)) + b"".join(
                b"\xff" + image_data[i:i+8] for i in range(0, len(image_data), 8))
        self.boot_image(payload.ljust((len(payload)+7) & ~7, bytes(1)))
        aot.run_passes("run", self.rom, ipl3=True, passes=2, original_gpu=restore)
        path = next(aot.CACHE.glob("*/boot.json"))
        evidence = aot.read_boot(path)
        evidence.update(roots=[0x80002000], modules=records[:2])
        aot.write_boot(path, evidence)
        status, result = aot.probe("run", self.rom, ipl3=True, original_gpu=restore,
                                   checkpoint=checkpoint, final=False)
        state = result["execution"]
        self.assertEqual(status, 3, state)
        self.assertEqual((state["reason"], state["detail"]), ("unresolved native target", "0x80002000"))
        self.assertEqual(state["v0"], 3)
        self.assertEqual(state["modules_checked"], 2)
        before = json.loads((aot.CACHE/result["preparation"]/"receipt.json").read_bytes())["objects"]
        evidence["modules"] = records
        aot.write_boot(path, evidence)
        status, again = aot.probe("run", self.rom, ipl3=True, original_gpu=restore, checkpoint=checkpoint)
        if checkpoint:
            self.assertEqual(checkpoint.restores, 1)
        self.assertEqual(status, 0, again)
        self.assertEqual(again["execution"]["v0"], 7)
        after = json.loads((aot.CACHE/again["preparation"]/"receipt.json").read_bytes())["objects"]
        # The core, RSP, two overlays, idle loop and optional journal adapter
        # must all survive the addition of a third CPU overlay.
        self.assertEqual(len(before), 5 + int(restore))
        self.assertEqual(len(after), len(before) + 1)
        self.assertEqual(before[0], after[0], "Adding an overlay rebuilt the resident CPU unit")
        self.assertTrue(all(obj in after for obj in before))

    def test_cp0_compare_read_preserves_pending_timer(self):
        # Set Compare to Count + 1. The match occurs on MFC0 Compare.
        # Observe IP7 before and after an explicit MTC0 Compare.
        state = self.execute("breakpoint", 0x40806800, 0x3c098000, 0x35280001,
                             0x40885800, 0x40894800, 0, 0x40025800, 0x40036800,
                             0x40805800, 0x401d6800, 13)["execution"]
        self.assertEqual(state["v0"], 0xffffffff80000001)
        self.assertEqual(state["v1"] & 0x8000, 0x8000)
        self.assertEqual(state["sp"] & 0x8000, 0)
        self.assertEqual(state["compare"], 0)

    def test_audio_fifo(self):
        # Queue the first four program words as PCM while disabled. The
        # second transfer must raise AI again after the first acknowledgement.
        words = [0x3c08a450, 0x2409000f, 0xad090010, 0x24090400, 0xad090000,
                 0x240a0008, 0xad0a0004, 0xad00000c, 0x25290008, 0xad090000,
                 0xad0a0004, 0x8d02000c, 0x240b0001, 0xad0b0008, 0x8d0a0004,
                 0x1540fffe, 0, 0x3c0ca430, 0x8d830008, 13]
        state = self.execute("breakpoint", *words)["execution"]
        self.assertEqual(state["v0"] & 0xffffffff, 0xc1100001)
        self.assertEqual(state["v1"] & 4, 4)
        self.assertEqual(state["stereo_pairs"], 4)
        self.assertEqual(state["pcm_sha256"], hashlib.sha256(struct.pack(">4I", *words[:4])).hexdigest())

    def test_eeprom_dma_and_restart(self):
        def transfer(reg):
            return [0xad090000, 0xad0a0000 | reg, 0x8d0d0018, 0x31ad0001, 0x15a0fffd, 0, 0xad000018]
        # Read block 63 on boot, then write that block from the second packet.
        code = [0x3c08a480, 0x24090500, 0x3c0a1fc0, 0x354a07c0, 0x3c0b8000]
        code += transfer(16) + transfer(4) + [0x8d620508, 0x24090540]
        code += transfer(16) + transfer(4) + [0x91630550, 13]
        def packet(command):
            return (bytes(4)+command+b"\xfe").ljust(63, bytes(1))+b"\x01"
        data = struct.pack(f">{len(code)}I", *code).ljust(256, bytes(1))
        payload = bytes.fromhex("0123456789abcdef")
        self.rom.write_bytes(image(data+packet(bytes.fromhex("0208043f")+bytes(8))+
                                   packet(bytes.fromhex("0a01053f")+payload+bytes(1))))
        sha = hashlib.sha256(self.rom.read_bytes()).hexdigest()
        folder = self.rom.parent/"media"
        with patch.object(aot.sram, "EEPROM_BOARDS", {sha}), patch.object(aot.sram, "SAVES", folder):
            for expected in (0xffffffffffffffff, 0x01234567):
                status, result = aot.probe("run", self.rom)
                self.assertEqual(status, 0, result)
                state = result["execution"]
                self.assertEqual((state["v0"], state["v1"]), (expected, 0))
                self.assertEqual((state["eeprom_reads"], state["eeprom_writes"]), (1, 1))
                self.assertEqual((folder/(sha+".eep")).read_bytes(), bytes([255])*504+payload)

    def test_controller_dma(self):
        # Write and read a PIF packet, polling SI busy and acknowledging both
        # interrupts. Keep the command buffer away from the translated code.
        setup = [0x3c08a480, 0x24090500, 0x3c0a1fc0, 0x354a07c0, 0x3c0b8000, 0x3c0ca430]
        def transfer(reg):
            return [0xad090000, 0xad0a0000 | reg, 0x8d0d0018, 0x31ad0001, 0x15a0fffd, 0,
                    0x8d8d0008, 0x31ad0002, 0x15a00002, 0, 13, 0xad000018]
        words = setup + transfer(16) + transfer(4) + [0x8d620504, 0x9163050a, 13]
        def check(packet, control=1):
            data = struct.pack(f">{len(words)}I", *words).ljust(256, bytes(1))
            self.rom.write_bytes(image(data + packet.ljust(63, bytes(1)) + bytes([control])))
            return aot.probe("run", self.rom)
        status, run = check(bytes.fromhex("ff010300000000ff") * 4 + bytes([254]))
        state = run["execution"]
        self.assertEqual(status, 0, state)
        self.assertEqual((state["si_dma"], state["pad_identifications"]), (2, 1))
        self.assertEqual((state["v0"], state["v1"]), (0x050002ff, 0x83))
        status, run = check(bytes.fromhex("ff010401fffffffffe"))
        self.assertEqual(status, 0)
        self.assertEqual((run["execution"]["v0"], run["execution"]["pad_polls"]), (0, 1))
        status, run = check(bytes.fromhex("ff010301000000fe"))
        self.assertEqual((status, run["execution"]["reason"]), (3, "invalid controller response extent"))
        status, run = check(bytes([254]), control=2)
        self.assertEqual((status, run["execution"]["reason"]), (3, "unsupported PIF control flags"))

    def test_floating_move_in_likely_slot(self):
        state = self.execute("breakpoint", 0x44c0f800, 0x3c083f80, 0x44880000, 0x46000032,
                             0x45030001, 0x46000086, 0x46001107, 0x44022000,
                             0x46002185, 0x44033000, 13)["execution"]
        self.assertEqual((state["v0"], state["v1"]), (0xffffffffbf800000, 0x3f800000))

    def test_mixed_precision_and_square_root(self):
        state = self.execute("breakpoint", 0x44c0f800, 0x3c084110, 0x44880000,
                             0x46000084, 0x46001121, 0x460001a1, 0x46243203,
                             0x462042a0, 0x44025000, 0x46244202, 0x4620428d,
                             0x44035000, 13)["execution"]
        self.assertEqual((state["v0"], state["v1"], state["fcsr"]), (0x40400000, 9, 0))
        self.execute("negative square root", 0x44c0f800, 0x3c08bf80, 0x44880000, 0x46000084, 13)

    def test_speculative_code_and_unknown_data(self):
        # The target has been prepared but not executed. Modifying even a
        # single non-leading byte must invalidate the entire instruction.
        self.execute("changed prepared word", 0x3c088000, 0xa1000413, 0x10000001, 0,
                     0x2402002a, 13)
        result = self.execute("unknown initial GPR", 0x3c088020, 0x8d090000, 0x11200001, 0, 13)
        self.assertEqual(result["execution"]["opaque_loads"], 1)

    def test_integer_and_control_registers(self):
        state = self.execute("breakpoint", 0x2408fff9, 0x24090002, 0x0109001a, 0x00001012,
                             0x00001810, 0x40086000, 0x40886000, 0x44c9f800, 13)["execution"]
        self.assertEqual((state["v0"], state["v1"]), (2**64-3, 2**64-1))
        self.assertEqual((state["cp0_status"], state["fcsr"]), (0x34000000, 2))

    def test_signed_doubleword_division(self):
        state = self.execute("breakpoint", 0x2408fff9, 0x24090002, 0x0109001e, 0x00001012,
                             0x00001810, 13)["execution"]
        self.assertEqual((state["v0"], state["v1"]), (2**64-3, 2**64-1))
        # INT64_MIN / -1 does not trap: LO keeps the dividend, HI is zero.
        state = self.execute("breakpoint", 0x3c088000, 0x0008403c, 0x2409ffff, 0x0109001e,
                             0x00001012, 0x00001810, 13)["execution"]
        self.assertEqual((state["v0"], state["v1"]), (2**63, 0))
        self.execute("zero divisor", 0x24080001, 0x0100001e, 13)

    def test_protected_code_and_invalidation(self):
        first = self.execute("write to translated code", 0x3c08a000, 0xad000400, 13)
        second = self.execute("unaligned access", 0x3c08a000, 0x8d000401, 13)
        self.assertNotEqual(first["preparation"], second["preparation"])
        self.assertFalse(second["reused"])

    def test_opaque_register_moves(self):
        # A PIF status spill and reload can pass through ADDU with r0.
        result = self.execute("breakpoint", 0x3c08bfc0, 0x8d0907fc, 0x35290008,
                              0x01205021, 0x3c0b8010, 0xad6a0000, 0x8d6c0000,
                              0x000c6821, 0xad0d07fc, 13)
        self.assertTrue(result["execution"]["pif_terminated"])
        self.execute("unknown initial GPR", 0x03e05021, 0x11400001, 0, 13)
        self.execute("unknown initial GPR", 0x24090001, 0x03e95021, 13)

    def test_unknown_spill(self):
        result = self.execute("unknown RDRAM byte", 0x3c08a010, 0xad1f0000, 0x8d020000, 13)
        self.assertEqual(result["execution"]["unknown_stores"], 1)
        self.assertNotIn("v0", result["execution"])

    def test_overflow_and_instruction_limit(self):
        self.execute("integer overflow", 0x3c088000, 0x00080022, 13)
        self.execute("integer overflow", 0x3c087fff, 0x3508ffff, 0x21000001, 13)
        loop = self.execute("instruction limit", 0x1000ffff, 0)
        self.assertEqual(loop["execution"]["retired"], 2000000)

    def test_mapped_pi_page(self):
        # Enter the initial alias, DMA a second page to PA 0x4000 and
        # execute it via a different TLB slot at VA 0x6000.
        code = [0x40800000, 0x40802800, 0x24080007, 0x40881000, 0x40801800,
                0x24092000, 0x40895000, 0x42000002, 0x24092430, 0x01200008, 0, 0,
                0x3c08a460, 0x24094000, 0xad090000, 0x3c091000, 0x35292000, 0xad090004,
                0x24090fff, 0xad09000c, 0x8d0a0010, 0x314a0001, 0x1540fffd, 0,
                0x24080001, 0x40880000, 0x24080107, 0x40881000, 0x24096000, 0x40895000,
                0x42000002, 0x01200008, 0]
        payload = struct.pack(f">{len(code)}I", *code).ljust(4096, bytes(1))
        self.boot_image(payload + struct.pack(">2I", 0x2402002a, 13).ljust(4096, bytes(1)))
        status, result = aot.run_passes("run", self.rom, ipl3=True, passes=7)
        state = result["execution"]
        self.assertEqual(status, 0, state)
        self.assertEqual((state["v0"], state["pc"]), (42, "0x6004"))
        self.assertGreater(result["passes"], 1)
        self.assertLess(result["passes"], 7)
        self.assertEqual(list(aot.CACHE.glob("*/" + aot.BINARY)),
                         [aot.CACHE/result["preparation"]/aot.BINARY])
        status, warm = aot.run_passes("run", self.rom, ipl3=True, passes=7)
        self.assertEqual(status, 0)
        self.assertTrue(warm["reused"])
        self.assertEqual(warm["execution"], state)

    def pi_delay_slot(self, branch, *following):
        # DMA two pages to PA 0x4000 and map them at VA 0x6000/0x7000.
        # The transfer at 0x6ffc may execute or annul the word at 0x7000.
        code = [0x40800000, 0x40802800, 0x24080007, 0x40881000, 0x40801800,
                0x24092000, 0x40895000, 0x42000002, 0x24092430, 0x01200008, 0, 0,
                0x3c08a460, 0x24094000, 0xad090000, 0x3c091000, 0x35292000, 0xad090004,
                0x24091fff, 0xad09000c, 0x8d0a0010, 0x314a0001, 0x1540fffd, 0,
                0x24080001, 0x40880000, 0x24080107, 0x40881000, 0x24080147, 0x40881800,
                0x24096000, 0x40895000, 0x42000002, 0x01200008, 0]
        payload = struct.pack(f">{len(code)}I", *code).ljust(4096, bytes(1))
        first = struct.pack(">3I", 0x08001bff, 0, 13).ljust(4092, bytes(1))
        second = struct.pack(f">{len(following)}I", *following).ljust(4096, bytes(1))
        self.boot_image(payload + first + struct.pack(">I", branch) + second)
        status, result = aot.run_passes("run", self.rom, ipl3=True, passes=8)
        state = result["execution"]
        self.assertEqual(status, 0, state)
        return state.get("v0"), state["pc"]

    def test_pi_delay_slot_across_pages(self):
        self.assertEqual(self.pi_delay_slot(0x1000fc02, 0x2402002a, 13), (42, "0x6008"))

    def test_pi_likely_annuls_break_across_pages(self):
        # BNEL zero,zero annuls BREAK even after the second page is known.
        self.assertEqual(self.pi_delay_slot(0x54000002, 13, 0x2402002a, 13), (42, "0x7008"))

    def test_pi_likely_takes_break_across_pages(self):
        # BEQL zero,zero must execute the very same BREAK in its delay slot.
        self.assertEqual(self.pi_delay_slot(0x50000002, 13, 0x2402002a, 13), (None, "0x7000"))

    def test_pi_slot_enters_application_alias(self):
        # Map the PI destination at 0x2000 and the initial application's
        # second physical page at 0x3000. Enter the alias before DMA.
        setup = [0x40800000, 0x40802800, 0x24080107, 0x40881000, 0x24080047, 0x40881800,
                 0x24092000, 0x40895000, 0x42000002, 0x24093004, 0x01200008, 0]
        dma = [0x2402002a, 0x3c08a460, 0x24094000, 0xad090000, 0x3c091000, 0x35293000, 0xad090004,
               0x24090fff, 0xad09000c, 0x8d0a0010, 0x314a0001, 0x1540fffd, 0,
               0x24092000, 0x01200008, 0]
        payload = struct.pack(">12I", *setup).ljust(0xc00, bytes(1)) + struct.pack(">16I", *dma)
        # The last branch takes its ADDIU slot from the verified alias.
        page = struct.pack(">3I", 0x08000bff, 0, 13).ljust(4092, bytes(1))
        self.boot_image(payload.ljust(8192, bytes(1)) + page + struct.pack(">I", 0x1000fc02))
        status, result = aot.run_passes("run", self.rom, ipl3=True, passes=8)
        state = result["execution"]
        self.assertEqual(status, 0, state)
        self.assertEqual((state["v0"], state["pc"]), (42, "0x2008"))

    def test_ipl3_mapped_application(self):
        # Keep the relocated boot stub and the application's TLB alias live
        # in the same preparation. Only the fetch address changes.
        code = [0x40800000, 0x40802800, 0x24080007, 0x40881000, 0x40801800,
                0x24092000, 0x40895000, 0x42000002, 0x24092430, 0x01200008, 0, 0,
                0x2402002a, 13]
        self.boot_image(struct.pack(">14I", *code))
        status, result = aot.run_passes("run", self.rom, ipl3=True, passes=5)
        self.assertEqual(status, 0, result)
        self.assertEqual(result["execution"]["v0"], 42)
        self.assertEqual(result["execution"]["pc"], "0x2434")
        self.assertEqual(result["execution"]["tlb_writes"], 1)

    def test_page_observation_and_revalidation(self):
        # Map the even 4 KiB page at 0x2000 to physical zero, then jump through it.
        words = [0x40800000, 0x40802800, 0x24080007, 0x40881000, 0x40801800,
                 0x24092000, 0x40895000, 0x42000002, 0x24092430, 0x01200008, 0, 0,
                 0x2402002a, 13]
        # Put another valid instruction at a different backing address to test a stale map.
        words += [13] * (1024 - len(words)) + words
        first = self.execute("unprepared physical code", *words)
        self.assertEqual(first["execution"]["fetch_page"], [8192, 0, 4096])
        self.assertTrue(first["new_mapping_for_next_preparation"])
        final = self.execute("breakpoint", *words)
        self.assertEqual(final["execution"]["v0"], 42)
        self.assertEqual(final["execution"]["tlb_writes"], 1)
        self.assertNotEqual(first["preparation"], final["preparation"])
        evidence = aot.CACHE / first["preparation"] / "fetch.json"
        evidence.write_text("[8192,4096,4096]", encoding="ascii")
        self.execute("changed code mapping", *words)


if __name__ == "__main__":
    if GPU:
        sys.argv.remove("--original-gpu")
    if CAPTURE:
        sys.argv.remove("--save-frame")
    unittest.main()
