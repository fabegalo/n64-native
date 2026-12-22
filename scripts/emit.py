"""Offline lowering of discovered blocks into N64Recomp spans and native transfers."""
import hashlib
import json
import re
import shutil
import struct
import subprocess
import tempfile
import time
from collections import Counter
from pathlib import Path

from bootstrap_aot import GENERATOR, sha
from mips import HEADER_SIZE, IPL3_ENTRY, WINDOW, signed
from rsp import generate_rsp


def mask(regs):
    return sum(1 << reg for reg in set(regs) if reg)


def search_anchors(plans):
    # Common function prologues can exhaust the bounded full-text search.
    # Count each native image once, regardless of observed allocation count.
    unique = {p[-1]: p for p in plans.values()}
    counts = Counter(word for _, text, *_ in unique.values()
                     for word, in struct.iter_unpack(">I", text))
    result = {}
    for key, (base, text, _, reloc, _, _) in unique.items():
        candidates = ((counts[word], i*4, word) for i, (word,) in enumerate(struct.iter_unpack(">I", text))
                      if word and base+i*4 not in reloc)
        best = min(candidates, default=None)
        if best:
            result[key] = best[1:]
    return result


def guest(pc, origin):
    if origin is None:
        return f"0x{pc:08x}u"
    return f"(MACHINE.running_variant->base + {pc-origin}u)"


def instruction_entry(origin):
    def enter(pc, reads=(), dest=0):
        return f"MACHINE.enter({guest(pc, origin)}, {mask(reads)}u, {mask([dest])}u);"
    return enter


def register_spans(instructions, origin=None):
    """Guard pure scalar runs without crossing memory accesses or arithmetic traps."""
    guards = {}
    start = 0
    for index, ins in enumerate([*instructions, None]):
        if ins and (ins.op in (9, 10, 11, 12, 13, 14, 15, 25) or
                    ins.op == 0 and ins.fn in (0, 2, 3, 4, 6, 7, 0x21, 0x23, 0x24, 0x25,
                                               0x26, 0x27, 0x2a, 0x2b, 0x2d, 0x2f,
                                               0x38, 0x3a, 0x3b, 0x3c, 0x3e, 0x3f)):
            continue
        if index - start >= 3:
            reads = completed = last = 0
            for op in instructions[start:index]:
                sources, dest = op.operands()
                completed |= last
                reads |= mask(sources) & ~completed
                last = mask([dest])
                guards[op.pc] = ""
            pc = instructions[start].pc
            address = f"{pc}u" if origin is None else guest(pc, origin)
            guards[pc] = (f"grouped = MACHINE.enter_span({address}, {index-start}u, "
                          f"{reads}u, {completed}u, {last}u); ")
        start = index+1
    return guards


def transfer(block, slot, origin=None, fixups=()):
    enter = instruction_entry(origin)
    slot = "MACHINE.in_slot = true; " + slot + " MACHINE.in_slot = false;"
    ins = block.control
    kind = ins.control()
    rs, rt = f"ctx->r{ins.rs}", f"ctx->r{ins.rt}"
    fallthrough = guest(ins.pc+8, origin)
    if block.target is not None:
        relative = kind not in ("j", "jal") or ins.pc in fixups
        target = guest(block.target, origin if relative else None)
    if kind == "bc1":
        yield enter(ins.pc) + " MACHINE.check_fp();"
        yield f"const bool taken = MACHINE.fp_condition() == {ins.rt & 1};"
        yield ("if (taken) { " + slot + " }") if ins.likely() else slot
        yield f"next = taken ? {target} : {fallthrough};"
    elif kind == "branch":
        op = ins.op & 15
        reads = (ins.rs, ins.rt) if op in (4, 5) else (ins.rs,)
        cond = {4: f"{rs} == {rt}", 5: f"{rs} != {rt}", 6: f"int64_t({rs}) <= 0",
                7: f"int64_t({rs}) > 0", 1: f"int64_t({rs}) " + (">= 0" if ins.rt & 1 else "< 0")}[op]
        yield enter(ins.pc, () if op in (4, 5) and ins.rs == ins.rt else reads)
        yield f"const bool taken = {cond};"
        yield ("if (taken) { " + slot + " }") if ins.likely() else slot
        yield f"next = taken ? {target} : {fallthrough};"
    else:
        indirect = kind in ("jr", "jalr")
        link = 31 if kind in ("jal", "bal") else ins.rd if kind == "jalr" else 0
        yield enter(ins.pc, (ins.rs,) if indirect else (), link)
        if indirect:
            yield f"const gpr target = {rs};"
        if link:
            yield f"ctx->r{link} = gpr(int32_t({fallthrough}));"
        yield slot
        if indirect:
            yield 'if (target != gpr(int32_t(target))) MACHINE.halt("noncanonical jump", uint32_t(target));'
            yield "next = uint32_t(target);"
        else:
            yield f"next = {target};"
    if (not block.body and block.target == block.start and block.slot and block.slot.word == 0 and
            (kind == "j" or ins.op == 4 and ins.rs == ins.rt)):
        yield "MACHINE.idle();"


def native_dispatch(blocks, tag, entry, size, linked=False, overlay_floor=None):
    pages = {}
    missing = []
    for pc, block in blocks.items():
        if block.stop == "target outside aligned initial load" and not block.body:
            missing.append((pc, f"{tag}block_{pc:08x}"))
            continue
        page = pages.setdefault(pc >> 12, ["nullptr"] * 1024)
        page[(pc >> 2) & 1023] = f"{tag}block_{pc:08x}"
    rows = ['using Block = uint32_t(*)(n64::Machine&);']
    for page, functions in sorted(pages.items()):
        rows.append(f'static const Block page_{page:x}[1024] = {{' + ','.join(functions) + '};')
    # Two-level lookup avoids a giant sparse switch for every guest branch.
    regions = {}
    for page in pages:
        regions.setdefault(page >> 16, []).append(page)
    for region, numbers in sorted(regions.items()):
        first, last = min(numbers), max(numbers)
        names = [f'page_{p:x}' if p in pages else 'nullptr' for p in range(first, last+1)]
        rows.append(f'static const Block* const region_{region:x}[] = {{' + ','.join(names) + '};')
    rows.append('for (;;) {')
    if linked:
        rows += [f'if (next - state.running_variant->base >= {size}u) return next;',
                 f'next = next - state.running_variant->base + {entry}u;']
    rows.append('if (!(next & 3)) {')
    for region, numbers in sorted(regions.items()):
        first, last = min(numbers), max(numbers)
        rows += [f'if (next >= {first << 12}u && uint64_t(next) < {(last+1) << 12}ull) {{',
                 f'auto page = region_{region:x}[(next - {first << 12}u) >> 12];',
                 'if (page) if (auto block = page[(next >> 2) & 1023]) { next = block(state); continue; }', '}']
    rows.append('}')
    if tag:
        rows.append(f'if (uint32_t(next - {entry}u) >= {size}u) return next;')
    else:
        rows += ['for (const auto& variant : state.variants)',
                 '    if (uint32_t(next - variant.base) < variant.size) return next;']
        if overlay_floor is not None:
            # Resolve before a missing-target block advances the guest clock.
            rows += [f'if (state.app_started && next >= {overlay_floor}u && next < 0x80000000u + state.ram_size)',
                     '    state.halt("unresolved native target", next);']
    if missing:
        rows += ['static const struct Missing { uint32_t pc; Block block; } missing[] = {',
                 *(f'{{{pc}u,{name}}},' for pc, name in sorted(missing)), '};',
                 'auto absent = std::lower_bound(std::begin(missing), std::end(missing), next,',
                 '    [](const Missing& item, uint32_t pc) { return item.pc < pc; });',
                 'if (absent != std::end(missing) && absent->pc == next) { next = absent->block(state); continue; }']
    return rows


def merge_blocks(boot, application):
    outside = "target outside aligned initial load"
    result = {**boot, **application}
    for pc in boot.keys() & application.keys():
        if application[pc].stop == outside:
            result[pc] = boot[pc]
        elif boot[pc].stop != outside:
            raise ValueError("Conflicting load addresses")
    return result


def local_registers(source):
    """Specialize verified straight-line N64Recomp assignments, keeping resume labels intact."""
    lines = source.splitlines(keepends=True)
    start = re.compile(r"grouped = MACHINE\.enter_span\((?:\(MACHINE\.running_variant->base \+ )?(\d+)u\)?, (\d+)u, .*?\); ")
    assignment = re.compile(r"    ctx->r([1-9]\d?) = ([^;{}]+);\s*")
    register = re.compile(r"ctx->r(\d+)\b")
    for i, line in enumerate(lines):
        if "grouped = MACHINE.enter_span" not in line:
            continue
        match = start.search(line)
        if not match:
            continue
        pc, count = map(int, match.groups())
        if not 3 <= count <= 64 or i+3*count > len(lines):
            continue
        body, inputs, outputs = [], set(), set()
        for j in range(i, i+3*count, 3):
            # Only consume the locked generator's one-assignment form. Other
            # shapes (including zero-register writes) retain the regular path.
            op = assignment.fullmatch(lines[j+2])
            if (not op or not lines[j+1].lstrip().startswith("//") or
                    "if (!grouped) { MACHINE.enter(" not in lines[j] or
                    (j != i and "enter_span(" in lines[j])):
                break
            dest, expr = op.groups()
            if "ctx" in register.sub("", expr):
                break
            inputs.update(set(register.findall(expr)) - outputs)
            outputs.add(dest)
            body.append(register.sub(r"local\1", lines[j+2].strip()))
        else:
            label = f"span_end_{pc:x}"
            init = [f"gpr local{r}" + (f" = ctx->r{r};" if r in inputs else ";")
                    for r in sorted(inputs | outputs)]
            commit = [f"ctx->r{r} = local{r};" for r in sorted(outputs)]
            fast = " ".join(["if (grouped) {", *init, *body, *commit, f"goto {label};", "} "])
            lines[i] = line[:match.end()] + fast + line[match.end():]
            lines[i+3*count-1] += f"    {label}: ;\n"
    return "".join(lines)


def publish_directory(stage, target):
    """Atomically rename a staged directory. On Windows a scanner or indexer
    can briefly hold a new file and deny the rename. Retry only that case."""
    for attempt in range(8):
        try:
            return stage.rename(target)
        except PermissionError:
            if attempt == 7 or target.exists():
                raise
            time.sleep(0.05 * 2**attempt)


def generated_code(work, files, image, hooks, cache):
    generated = work / "generated/funcs_0.c"
    key = hashlib.sha256(("headers-v1:" + sha(GENERATOR) + json.dumps(files, sort_keys=True)).encode() + image).hexdigest()
    saved = cache / "generated" / key if cache else None
    if saved and saved.exists():
        hashes = json.loads((saved/"hashes.json").read_bytes())
        if (saved.is_symlink() or set(hashes) != {"code.c", "funcs.h"} or
                any((saved/name).is_symlink() or sha(saved/name) != digest for name, digest in hashes.items())):
            raise ValueError("Damaged generated code cache")
        generated.parent.mkdir(exist_ok=True)
        shutil.copyfile(saved/"code.c", generated)
        shutil.copyfile(saved/"funcs.h", generated.parent/"funcs.h")
    else:
        subprocess.run([GENERATOR, "recomp.toml"], cwd=work, stdout=subprocess.DEVNULL, check=True, timeout=120)
    if generated.read_bytes().count(b"MACHINE.enter(") != hooks or (work/"generated/funcs_1.c").exists():
        raise ValueError("Incomplete N64Recomp output")
    if saved and not saved.exists():
        saved.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=saved.parent) as temp:
            stage = Path(temp)/"output"
            stage.mkdir()
            shutil.copyfile(generated, stage/"code.c")
            shutil.copyfile(generated.parent/"funcs.h", stage/"funcs.h")
            (stage/"hashes.json").write_text(json.dumps({name: sha(stage/name) for name in ("code.c", "funcs.h")}),
                                            encoding="ascii")
            publish_directory(stage, saved)


def resident_parts(blocks, shared, budget=16384):
    """Keep a branch and its independently reachable delay slot together."""
    if sum(len(b.body) + 1 for b in blocks.values()) <= budget:
        return {}
    parts = {}
    index = size = 0
    for pc in sorted(blocks):
        if size >= budget and pc not in shared:
            index += 1
            size = 0
        parts[pc] = index
        size += len(blocks[pc].body) + 1
    return parts


def split_spans(source, owners, count):
    """Partition only complete definitions from the pinned generator."""
    header, *functions = source.split("RECOMP_FUNC void ")
    groups = [[header] for _ in range(count)]
    seen = set()
    for function in functions:
        name = function.partition("(")[0]
        if name not in owners or name in seen:
            raise ValueError("Unexpected N64Recomp span")
        seen.add(name)
        groups[owners[name]].append("RECOMP_FUNC void " + function)
    if len(seen) != len(owners):
        raise ValueError("Missing N64Recomp span")
    return groups


def generate(work, entry, data, blocks, mapping=None, imem=b"", rsp_words=None, cart=b"", boot_flag=None,
             application=None, vectors=(), image=b"", modules=(), tasks=(), variants=(), tag="", cache=None,
             plans=None, relocations=None, app_mapping=None, pi_pages=(), raw_images=()):
    origin = entry if relocations is not None else None
    fixups = relocations or {}
    resume_pc = ("MACHINE.resume_pc" if origin is None else
                 f"(MACHINE.resume_pc ? MACHINE.resume_pc - MACHINE.running_variant->base + {entry}u : 0u)")

    enter = instruction_entry(origin)

    def displacement(ins):
        if ins.pc in fixups:
            return f"int16_t(RELOC_LO16(0, {fixups[ins.pc][1]-entry}u))"
        return signed(ins.imm)
    skip = HEADER_SIZE if entry == IPL3_ENTRY else 0
    funcs, hooks, cases, protection = [[], [], [], []], [], [], []
    app = None
    if application:
        app = int.from_bytes(data[8:12], "big")
        blocks = merge_blocks(blocks, application)
        protection.append(f"state.app_entry = {app}u; state.app_size = {min(WINDOW, len(cart))}u;")
        for start, length, digest in modules:
            protection.append(f'state.modules.push_back({{{start}u, {length}u, "{digest}"}});')
    shared = {b.slot.pc for b in blocks.values() if b.slot and b.slot.pc in blocks}
    partition = resident_parts(blocks, shared) if not tag else {}
    bodies = [[] for _ in range(max(partition.values(), default=-1) + 1)]
    prototypes, owners = [], {}
    emitted = set()
    if mapping:
        va, offset, length = mapping
        if skip:
            protection.append(f"state.expect_copy({va}u, {offset + skip}u, {length}u);")
        else:
            protection.append(f"state.mapped_start = {va}u; state.mapped_size = {length}u; "
                              f"state.mapped_physical = {entry - 0x80000000 + offset}u;")

    def mapped(pc):
        return bool(mapping and va <= pc < va + length)

    if app_mapping:
        alias, source, extent = app_mapping
        protection.append(f"state.mapped_start = {alias}u; state.mapped_size = {extent}u; "
                          f"state.mapped_physical = {app - 0x80000000 + source}u;")

    def aliased(pc):
        return app_mapping and alias <= pc < alias + app_mapping[2]

    def in_app(pc):
        return app is not None and app <= pc < app + len(image)

    def scalar_span(instructions):
        start = instructions[0].pc
        name = f"{tag}span_{start:08x}"
        if partition and owners.setdefault(name, part) != part:
            raise ValueError("Shared scalar span crosses CPU units")
        if start in emitted:
            if start not in shared or len(instructions) != 1:
                raise ValueError("Unexpected overlapping scalar span")
            return f"{name}(state.ram.data(), ctx);"
        emitted.add(start)
        section_index = 3 if aliased(start) else 2 if in_app(start) else mapped(start)
        funcs[section_index].append(f'{{name="{name}",vram={start},size={len(instructions)*4}}}')
        groups = register_spans(instructions, origin) if (not tag or origin is not None) and len(instructions) >= 3 else {}
        for ins in instructions:
            guard = enter(ins.pc, *ins.operands())
            if ins.op in (40, 41, 43):
                guard = enter(ins.pc, [ins.rs]) + f" MACHINE.store_source({ins.rt});"
            if ins.op == 8:
                guard += f" MACHINE.check_add(ctx->r{ins.rs}, {signed(ins.imm)});"
            if ins.op == 13:
                guard = enter(ins.pc, (), ins.rt) + f" MACHINE.before_ori({ins.rs}, {ins.imm});"
            if ins.op == 12:
                guard = enter(ins.pc, (), ins.rt) + f" MACHINE.mask_source({ins.rs}, {ins.imm});"
            if ins.op == 0 and ins.fn == 0x25 and ins.rs and ins.rt:
                guard = enter(ins.pc, (), ins.rd) + f" MACHINE.or_sources({ins.rs}, {ins.rt});"
            if ins.op == 0 and ins.fn in (0x21, 0x25, 0x2d) and not (ins.rs and ins.rt):
                guard = enter(ins.pc, (), ins.rd) + f" MACHINE.move_source({ins.rs or ins.rt});"
            if ins.pc in groups:
                guard = groups[ins.pc] + "if (!grouped) { " + guard + " }"
            # ERET may return to any instruction in a compiled scalar span.
            # Emit only static entries, preserving the guard at every label.
            if len(instructions) > 1:
                if ins.pc == start:
                    jumps = " ".join(f"case {i.pc}u: goto resume_{i.pc:x};" for i in instructions[1:])
                    guard = f"if (MACHINE.resume_pc) switch ({resume_pc}) {{ {jumps} }} " + guard
                    if groups:
                        guard = "bool grouped = false; " + guard
                else:
                    guard = f"resume_{ins.pc:x}: " + guard
            hooks.append(f'{{func="{name}",before_vram={ins.pc},text="{guard}"}}')
        return f"{name}(state.ram.data(), ctx);"

    def span(instructions):
        if len(instructions) > 1 and instructions[0].pc in shared:
            return (f"if ({resume_pc} <= {instructions[0].pc}u) {{ " + span(instructions[:1]) +
                    " } " + span(instructions[1:]))
        # The pinned generator emits "0 = expr" for writes to $zero. Discard the
        # result while retaining the bus read or possible arithmetic exception.
        parts, run = [], []
        def group(last):
            if len(instructions) > 1:
                if parts:
                    parts.append("}")
                parts.append(f"if ({resume_pc} <= {last}u) {{")
        for ins in instructions:
            reads, dest = ins.operands()
            add = ins.op == 0 and ins.fn in (0x20, 0x22)
            # Upstream stack analysis assumes a nonnegative, word-aligned frame offset.
            stack = ins.rs == 29 and ins.op in (35, 43) and (signed(ins.imm) < 0 or ins.imm % 4)
            hilo = ins.op == 0 and ins.fn in (0x10, 0x11, 0x12, 0x13, 0x18, 0x19, 0x1a, 0x1b, 0x1d, 0x1e, 0x1f)
            if (not add and not stack and not hilo and ins.op not in (16, 17, 34, 38, 42, 46, 47, 49, 53, 55, 57, 61, 63)
                    and (dest or not ins.word or ins.op in (40, 41, 43))):
                run.append(ins)
                continue
            if run:
                group(run[-1].pc)
                parts.append(scalar_span(run))
                run = []
            group(ins.pc)
            if hilo:
                parts.append(enter(ins.pc, reads, dest))
                if ins.fn in (0x10, 0x12):
                    if dest:
                        parts.append(f"ctx->r{dest} = MACHINE.product({int(ins.fn == 0x10)});")
                    continue
                if ins.fn in (0x11, 0x13):
                    reg = "hi" if ins.fn == 0x11 else "lo"
                    parts.append(f"ctx->{reg} = ctx->r{ins.rs}; MACHINE.{reg}_known = true;")
                    continue
                if ins.fn in (0x1a, 0x1b):
                    typ = "int32_t" if ins.fn == 0x1a else "uint32_t"
                    parts.append(f"MACHINE.divide({typ}(ctx->r{ins.rs}), {typ}(ctx->r{ins.rt}));")
                    continue
                if ins.fn in (0x18, 0x19):
                    typ = "int32_t" if ins.fn == 0x18 else "uint32_t"
                    parts.append(f"{{ gpr p = gpr({typ}(ctx->r{ins.rs})) * {typ}(ctx->r{ins.rt}); "
                                 "ctx->hi = gpr(int32_t(p >> 32)); ctx->lo = gpr(int32_t(p)); }")
                elif ins.fn == 0x1e:
                    # INT64_MIN / -1 leaves LO = INT64_MIN and HI = 0.
                    parts.append(f'if (!ctx->r{ins.rt}) MACHINE.halt("zero divisor");')
                    parts.append(f"{{ int64_t q, r; DDIV(int64_t(ctx->r{ins.rs}), int64_t(ctx->r{ins.rt}), &q, &r); "
                                 "ctx->lo = gpr(q); ctx->hi = gpr(r); }")
                else:
                    op = "DMULTU" if ins.fn == 0x1d else "DDIVU"
                    if op == "DDIVU":
                        parts.append(f'if (!ctx->r{ins.rt}) MACHINE.halt("zero unsigned divisor");')
                    parts.append(f"{op}(ctx->r{ins.rs}, ctx->r{ins.rt}, &ctx->lo, &ctx->hi);")
                parts.append("MACHINE.hi_known = MACHINE.lo_known = true;")
                continue
            if stack or ins.op in (47, 55, 63):
                address = f"ctx->r{ins.rs} + gpr({displacement(ins)})"
                parts.append(enter(ins.pc, [ins.rs], dest))
                typ = "uint64_t" if ins.op in (55, 63) else "int32_t"
                if ins.op == 47:
                    parts.append(f"MACHINE.cache_hit({address}, {ins.rt});")
                elif ins.op in (43, 63):
                    parts.append(f"MACHINE.store_source({ins.rt}); "
                                 f"MACHINE.write<{typ}>({address}, {typ}(ctx->r{ins.rt}));")
                else:
                    assign = f"ctx->r{dest} = " if dest else ""
                    parts.append(f"{assign}MACHINE.read<{typ}>({address});")
                continue
            if add:
                parts.append(enter(ins.pc, reads, dest))
                assign = f"ctx->r{dest} = " if dest else ""
                right = f"int32_t(ctx->r{ins.rt})"
                if ins.fn == 0x22:
                    right = f"-int64_t({right})"
                parts.append(f"{assign}MACHINE.check_add(ctx->r{ins.rs}, {right});")
                continue
            if ins.op == 16:
                parts.append(enter(ins.pc, (), dest))
                if ins.rs == 16:
                    operation = {1: "read", 2: "write", 8: "probe"}[ins.fn]
                    parts.append(f"MACHINE.tlb_{operation}();")
                elif ins.rs == 4:
                    parts.append(f"MACHINE.write_cp0({ins.rd}, {ins.rt}, ctx->r{ins.rt});")
                elif dest:
                    parts.append(f"ctx->r{ins.rt} = MACHINE.read_cp0({ins.rd});")
                continue
            if ins.op in (49, 53, 57, 61) or (ins.op == 17 and ins.rs in (0, 4)):
                parts.append(enter(ins.pc, reads, dest) + " MACHINE.check_fp();")
                reg = ins.rd if ins.op == 17 else ins.rt
                width = 64 if ins.op in (53, 61) else 32
                args = f"{reg}, ctx->f{reg}, ctx->f{reg & ~1}"
                addr = f"ctx->r{ins.rs} + gpr({displacement(ins)})"
                if ins.op in (49, 53) or (ins.op == 17 and ins.rs == 4):
                    value = f"ctx->r{ins.rt}" if ins.op == 17 else f"MACHINE.read<uint{width}_t>({addr})"
                    parts.append(f"MACHINE.set_fp<{width}>({args}, {value});")
                else:
                    value = f"MACHINE.get_fp<{width}>({args})"
                    if ins.op != 17:
                        parts.append(f"MACHINE.write<uint{width}_t>({addr}, {value});")
                    elif dest:
                        parts.append(f"ctx->r{dest} = gpr(int32_t({value}));")
                continue
            if ins.op == 17 and ins.rs in (16, 17) and ins.fn in (5, 6, 7):
                parts.append(enter(ins.pc) + " MACHINE.check_fp();")
                width = 32 if ins.rs == 16 else 64
                fd = ins.word >> 6 & 31
                value = f"MACHINE.get_fp<{width}>({ins.rd}, ctx->f{ins.rd}, ctx->f{ins.rd & ~1})"
                if ins.fn != 6:
                    value = f"MACHINE.change_sign<{width}, {int(ins.fn == 7)}>({value})"
                parts.append(f"MACHINE.set_fp<{width}>({fd}, ctx->f{fd}, ctx->f{fd & ~1}, {value});")
                continue
            if ins.op == 17 and ins.rs in (16, 17, 20):
                parts.append(enter(ins.pc) + " MACHINE.check_fp();")
                width = 64 if ins.rs == 17 else 32
                values = [f"MACHINE.get_fp<{width}>({r}, ctx->f{r}, ctx->f{r & ~1})" for r in (ins.rd, ins.rt)]
                fd = ins.word >> 6 & 31
                if ins.fn in (0x32, 0x3c, 0x3e):
                    parts.append(f"MACHINE.compare_fp<{ins.fn}, {ins.rs}>({values[0]}, {values[1]});")
                else:
                    arg = ", " + values[1] if ins.fn <= 3 else ""
                    out = 64 if ins.fn == 33 or (width == 64 and ins.fn <= 4) else 32
                    parts.append(f"MACHINE.set_fp<{out}>({fd}, ctx->f{fd}, ctx->f{fd & ~1}, "
                                 f"MACHINE.calculate_fp<{ins.fn}, {ins.rs}>({values[0]}{arg}));")
                continue
            if ins.op == 17:
                parts.append(enter(ins.pc, reads, dest) + " MACHINE.check_fp();")
                assign = f"ctx->r{dest} = " if dest else ""
                parts.append(f"{assign}MACHINE.fpu_control({int(ins.rs == 6)}, ctx->r{ins.rt});")
                continue
            if ins.op in (34, 38, 42, 46):
                store = ins.op in (42, 46)
                left = ins.op in (34, 42)
                parts.append(enter(ins.pc, reads, dest))
                assign = f"ctx->r{dest} = " if dest else ""
                parts.append(f"{assign}MACHINE.partial_word<{int(store)}, {int(left)}>("
                             f"ctx->r{ins.rs} + gpr({signed(ins.imm)}), {ins.rt}, ctx->r{ins.rt});")
                continue
            loads = {32: "int8_t", 33: "int16_t", 35: "int32_t", 36: "uint8_t", 37: "uint16_t"}
            parts.append(enter(ins.pc, reads if ins.op == 8 or ins.op in loads else ()))
            if ins.op == 8:
                parts.append(f"MACHINE.check_add(ctx->r{ins.rs}, {signed(ins.imm)});")
            if ins.op in loads:
                parts.append(f"MACHINE.read<{loads[ins.op]}>(ctx->r{ins.rs} + gpr({displacement(ins)}));")
        if run:
            group(run[-1].pc)
            parts.append(scalar_span(run))
        if len(instructions) > 1:
            parts.append("}")
        return " ".join(parts)

    ranges = []
    trailing_slot = b""
    for block in blocks.values():
        name = f"{tag}block_{block.start:08x}"
        signature = f"N64_NOINLINE uint32_t {name}(n64::Machine& state)"
        if partition:
            part = partition[block.start]
            cases = bodies[part]
            prototypes.append(signature + ";")
        else:
            signature = "static " + signature
        cases.append(signature + " {")
        cases.append("recomp_context* ctx = &state; uint32_t next;")
        if block.body:
            ranges.append((block.start, block.end))
            cases.append(f"if ({resume_pc} < {block.end}u) {{")
            cases.append(span(block.body))
            cases.append("}")
        extent = len(block.body) * 4
        if block.control and block.control.control() == "eret":
            extent += 4
            cases.append(enter(block.end))
            cases.append("next = MACHINE.exception_return();")
        elif block.control:
            extent += 8
            if block.slot is None:
                # Fetch in delay-slot context so a TLB miss sets BD and EPC.
                # A branch-likely that annuls its slot never probes the page.
                slot = enter(block.end + 4) + " MACHINE.unprepared();"
            else:
                if block.slot.pc == entry + len(data) and tag and entry < 0x80000000:
                    trailing_slot = struct.pack(">I", block.slot.word)
                if block.slot.operands() is None:
                    slot = enter(block.slot.pc) + f' MACHINE.halt("{block.slot.reason()}");'
                else:
                    slot = span([block.slot])
            cases.extend(transfer(block, slot, origin, fixups))
        elif (tag and entry < 0x80000000 and block.stop == "target outside aligned initial load"
              and block.end == entry + len(data)):
            # A sequential fallthrough can enter another prepared page.
            # Return before entering it so its fetch retires only once.
            cases.append(f"return {block.end}u;")
        elif block.stop:
            if not block.end & 3 and (entry <= block.end < entry + len(data) - skip or mapped(block.end)):
                extent += 4
            cases.append(enter(block.end))
            if block.stop == "target outside aligned initial load" and not block.end & 3:
                cases.append("MACHINE.unprepared();")
            else:
                cases.append(f'MACHINE.halt("{block.stop}");')
        else:
            cases.append(f"next = {guest(block.end, origin)};")
        if extent and not in_app(block.start) and not aliased(block.start) and not (skip and mapped(block.start)):
            address = entry + offset + block.start - va if mapped(block.start) else block.start
            protection.append(f"state.protect(0x{address:08x}u, {extent});")
        cases.append("}" if block.stop else "return next; }")

    if not any(funcs):
        raise ValueError(f"No scalar span for image at {entry:#x}")
    # Input names and generated C identifiers are independent of user paths and header strings.
    def section(name, base, rom, size, spans):
        return (f'[[section]]\nname="{name}"\nrom={rom}\nvram={base}\nsize={size}\n'
                + "functions=[\n" + ",\n".join(spans) + "\n]\n")

    symbols = section("initial", entry, skip, len(data) - skip + len(trailing_slot), funcs[0])
    if fixups:
        types = {4: "R_MIPS_26", 5: "R_MIPS_HI16", 6: "R_MIPS_LO16"}
        symbols += "relocs=[\n" + ",\n".join(
            f'{{vram={pc},target_vram={target},type="{types[kind]}"}}'
            for pc, (kind, target) in sorted(fixups.items())) + "\n]\n"
    if funcs[1]:
        symbols += section("mapped", va, offset + skip, length, funcs[1])
    if funcs[2]:
        symbols += section("application", app, len(data), len(image), funcs[2])
    if funcs[3]:
        symbols += section("application_alias", alias, len(data)+source, app_mapping[2], funcs[3])
    # The generator opens its next file as soon as it reaches the count.
    # Validate the entire image before partitioning for the host compiler.
    per_file = sum(map(len, funcs)) + 1
    files = {"symbols.toml": symbols,
             "recomp.toml": '[input]\nrom_file_path="image.bin"\nsymbols_file_path="symbols.toml"\n'
                            f'output_func_path="generated"\nfunctions_per_output_file={per_file}\n'
                            '[patches]\nhook=[\n' + ",\n".join(hooks) + "\n]\n"}
    for name, text in files.items():
        (work / name).write_text(text, encoding="ascii")
    payload_image = data + image if app else data + trailing_slot
    (work / "image.bin").write_bytes(payload_image)
    generated_code(work, files, payload_image, len(hooks), cache)
    if not tag or origin is not None:
        generated = work / "generated/funcs_0.c"
        source_text = local_registers(generated.read_text(encoding="ascii"))
        if not partition:
            generated.write_text(source_text, encoding="ascii")
            del source_text
    payload = data + imem
    def loaded(value):
        if origin is None:
            return value
        return f"{value} - {entry}u + state.running_variant->base"

    resume = []
    if ranges:
        resume.extend(['static constexpr struct Range { uint32_t start, end; } ranges[] = {',
                       *(f"{{{first}u, {last}u}}," for first, last in sorted(ranges)), '};',
                       'auto it = std::upper_bound(std::begin(ranges), std::end(ranges), next,',
                       '    [](uint32_t pc, Range b) { return pc < b.start; });',
                       'if (!(next & 3) && it != std::begin(ranges) && next <= (--it)->end) {',
                       f'    state.resume_pc = {loaded("next")}; state.quiet_until = 0; next = {loaded("it->start")}; continue;',
                       '}'])
    if app and app > 0x80000400:
        # A title may DMA a separate executable below the initial image.
        # Fetch it through the normal bus and expose its verified PI source.
        resume.append(f"if (state.app_started && next >= 0x80000400u && next < {app}u && !(next & 3)) "
                      "{ state.enter(next, 0, 0); state.unprepared(); }")
    resume.append(f'state.halt("unresolved native target", {loaded("next")});')
    lower = (app + len(image) + 3) & ~3 if plans else None
    dispatch = native_dispatch(blocks, tag, entry, len(data)-skip, origin is not None, lower)
    if app_mapping:
        # Leave the resident dispatcher before executing a refill page.
        # An unobserved address still takes a real instruction fetch and
        # can raise a guest TLB exception before offline discovery.
        dispatch.insert(dispatch.index("for (;;) {")+1,
                        f"if (state.app_started && next < 0x80000000u && next - {alias}u >= {app_mapping[2]}u) {{ "
                        "if (state.loaded_module(next)) return next; "
                        "state.enter(next, 0, 0); state.unprepared(); }")
    if tag:
        macros = []
        if origin is not None:
            macros = ['#define RELOC_HI16(s,o) ((MACHINE.running_variant->base + (o) + 0x8000u) >> 16)',
                      '#define RELOC_LO16(s,o) ((MACHINE.running_variant->base + (o)) & 0xffffu)']
        return [*macros, f'#include "{tag}/generated/funcs_0.c"', *cases,
                f'uint32_t {tag}dispatch(n64::Machine& state, uint32_t next) {{',
                *dispatch, *resume, '} }']

    core = work/"cpu.cpp"
    chunks = []
    if partition:
        groups = split_spans(source_text, owners, len(bodies))
        for i, (functions, body) in enumerate(zip(groups, bodies)):
            # The .c include and funcs.h are both hashed by native_unit.
            path = generated.parent/f"resident_{i}.c"
            path.write_text("".join(functions), encoding="ascii")
            unit = work/f"resident_{i}.cpp"
            unit.write_text("\n".join(['#include "machine.hpp"', f'#include "generated/{path.name}"',
                                       *body]), encoding="ascii")
            chunks.append(unit)
        del groups, source_text, bodies, owners, partition
        cases = prototypes
    else:
        cases.insert(0, '#include "generated/funcs_0.c"')
    core.write_text("\n".join(['#include "machine.hpp"', *cases,
                    'uint32_t cpu_dispatch(n64::Machine& state, uint32_t next) {',
                    *dispatch, *resume, '} }']), encoding="ascii")
    # A newly observed CPU overlay does not change the RSP program.
    rsp = work/"rsp.cpp"
    rsp.write_text("\n".join(['#include "machine.hpp"', *generate_rsp(rsp_words or {}, tasks)]),
                   encoding="ascii")
    units = [core, rsp, *chunks]
    declarations = ['uint32_t cpu_dispatch(n64::Machine&, uint32_t);']
    select, catalog, recover = [], [], []
    if pi_pages:
        from mips import discover, text_entries, ROOT_LIMIT
        if len(pi_pages) > ROOT_LIMIT or not app_mapping:
            raise ValueError("Invalid PI page inventory")
        registered = {}
        # A PI page can end immediately before the initial application's
        # verified TLB alias. Machine::enter still checks the mapping and bytes.
        if not alias % 4096 and app_mapping[2] >= 4096:
            offset = app_mapping[1]
            registered[alias] = image[offset:offset+4096]
        for base, source, digest in sorted(pi_pages, reverse=True):
            text = cart[source:source+4096]
            if (source < 0 or base in registered or not (base+4096 <= alias or base >= alias+app_mapping[2])
                    or hashlib.sha256(text).hexdigest() != digest):
                raise ValueError("Invalid PI page identity")
            # Descending order makes the next virtual page available only
            # after checking its own PI source and digest.
            graph = discover(base, text, virtual_page=True, overlay_targets=text_entries(base, text),
                             next_page=registered.get(base + 4096))
            registered[base] = text
            name = f"page_{base:08x}_"
            folder = work/name
            folder.mkdir()
            translated = generate(folder, base, text, graph, tag=name, cache=cache)
            unit = work/(name+".cpp")
            unit.write_text("\n".join(['#include "machine.hpp"', *translated]), encoding="ascii")
            units.append(unit)
            declarations.append(f'uint32_t {name}dispatch(n64::Machine&, uint32_t);')
            protection.append(f'{{ auto first = state.cartridge.begin()+state.dmem_size+{source}u; '
                              f'state.modules.insert(state.modules.begin(), n64::Machine::Module{{{base}u, '
                              f'4096u, "{digest}", std::vector<uint8_t>(first, first+4096)}}); }}')
            select.append(f'if (state.app_started && next - {base}u < 4096u) {{ '
                          f'next = {name}dispatch(state, next); continue; }}')
    if variants or plans:
        anchors = search_anchors(plans or {})
        select.append('switch (state.select_variant(next)) {')
        compiled = set()
        entries = [(base, digest) for base, _, digest, _ in variants]
        entries.extend(k for k in plans or () if k[0] is None)
        for i, (base, digest) in enumerate(entries, 1):
            reloc = None
            if base is not None:
                _, text, _, graph = variants[i-1]
                name = f"overlay_{base:08x}_{digest}_"
                prefix = int.from_bytes(text[:4], "big")
                # A whole raw PI image may include data after its code.
                data = "true" if (base, digest) in raw_images else "false"
                protection.append(f'state.variants.push_back({{{base}u, {len(text)}u, "{digest}", {{}}, false, '
                                  f'{prefix}u, false, {data}}});')
            if plans and (base, digest) in plans:
                base, text, graph, reloc, checks, key = plans[base, digest]
                name = f"linked_{key}_"
            select.append(f'case {i}: next = {name}dispatch(state, next); continue;')
            if name in compiled:
                continue
            compiled.add(name)
            if reloc is not None and key in anchors:
                anchor, word = anchors[key]
                declarations.append(f'static constexpr std::array<n64::LinkedText::Fixup, {len(checks)}> fixes_{i} = {{{{')
                declarations.extend(f'{{{at}u,{raw}u,{kind}u,{offset}u}},' for at, raw, kind, offset in checks)
                declarations.append('}};')
                catalog.append(f'{{{i}u,{len(text)}u,{anchor}u,{word}u,"{hashlib.sha256(text).hexdigest()}",fixes_{i}}},')
            folder = work / name
            folder.mkdir()
            translated = generate(folder, base, text, graph, tag=name, cache=cache, relocations=reloc)
            unit = work/(name+".cpp")
            unit.write_text("\n".join(['#include "machine.hpp"', *translated]), encoding="ascii")
            units.append(unit)
            declarations.append(f'uint32_t {name}dispatch(n64::Machine&, uint32_t);')
        select.append('}')
    if catalog:
        declarations.insert(0, '#include "linked.hpp"')
        declarations += ['static constexpr n64::LinkedText catalog[] = {', *catalog, '};']
        protection.append('n64::Bindings bindings;')
        select[0] = 'switch (bindings.select(state, next)) {'
        recover = ['} catch (const n64::Halt& stop) {',
                   'if (std::string_view(stop.reason) != "unresolved native target" ||',
                   f'    !bindings.bind(state, stop.detail, {lower}u, catalog)) throw;',
                   'next = stop.detail;']
    program = [*declarations,
               'static void execute(n64::Machine& state) {',
               f'state.load(0x{entry:08x}u, {len(payload)}, {len(cart)}, "{hashlib.sha256(payload+cart).hexdigest()}");',
               *([f"state.r22 = {boot_flag}; state.known |= 1u << 22;"] if boot_flag is not None else []),
               *protection, f'uint32_t next = 0x{entry:08x}u;',
               '#ifdef N64_CHECKPOINT',
               'if (restoring) n64::offline::transfer(state, next, journal, restoring, true);',
               '#endif',
               'for (;;) { try {', *select, 'next = cpu_dispatch(state, next);',
               '} catch (n64::ExceptionVector) {',
               'next = state.select_vector({' + ','.join(f'{pc}u' for pc in vectors) + '});', *recover, '} } }']
    (work / "program.inc").write_text("\n".join(program), encoding="ascii")
    return units
