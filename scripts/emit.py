"""Offline lowering of discovered blocks into N64Recomp spans and native transfers."""
import hashlib
import subprocess

from bootstrap_aot import GENERATOR
from mips import HEADER_SIZE, IPL3_ENTRY, signed


def mask(regs):
    return sum(1 << reg for reg in set(regs) if reg)


def enter(pc, reads=(), dest=0):
    return f"MACHINE.enter(0x{pc:08x}u, {mask(reads)}u, {mask([dest])}u);"


def transfer(block, slot):
    ins = block.control
    kind = ins.control()
    rs, rt = f"ctx->r{ins.rs}", f"ctx->r{ins.rt}"
    fallthrough = f"0x{ins.pc+8:08x}u"
    if kind == "branch":
        op = ins.op & 15
        reads = (ins.rs, ins.rt) if op in (4, 5) else (ins.rs,)
        cond = {4: f"{rs} == {rt}", 5: f"{rs} != {rt}", 6: f"int64_t({rs}) <= 0",
                7: f"int64_t({rs}) > 0", 1: f"int64_t({rs}) " + (">= 0" if ins.rt & 1 else "< 0")}[op]
        yield enter(ins.pc, () if op in (4, 5) and ins.rs == ins.rt else reads)
        yield f"const bool taken = {cond};"
        likely = ins.op >= 20 or (op == 1 and ins.rt >= 2)
        yield ("if (taken) { " + slot + " }") if likely else slot
        yield f"next = taken ? 0x{block.target:08x}u : {fallthrough};"
    else:
        indirect = kind in ("jr", "jalr")
        link = 31 if kind == "jal" else ins.rd if kind == "jalr" else 0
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
            yield f"next = 0x{block.target:08x}u;"


def generate(work, entry, data, blocks, mapping=None):
    skip = HEADER_SIZE if entry == IPL3_ENTRY else 0
    funcs, hooks, cases, protection = [[], []], [], [], []
    if mapping:
        va, offset, length = mapping
        protection.append(f"state.mapped_start = {va}u; state.mapped_size = {length}u; "
                          f"state.mapped_physical = {entry - 0x80000000 + offset}u;")

    def mapped(pc):
        return bool(mapping and va <= pc < va + length)

    def scalar_span(instructions):
        start = instructions[0].pc
        name = f"span_{start:08x}"
        funcs[mapped(start)].append(f'{{name="{name}",vram={start},size={len(instructions)*4}}}')
        for ins in instructions:
            guard = enter(ins.pc, *ins.operands())
            if ins.op in (40, 41, 43):
                guard = enter(ins.pc, [ins.rs]) + f" MACHINE.store_source({ins.rt});"
            if ins.op == 8:
                guard += f" MACHINE.check_add(ctx->r{ins.rs}, {signed(ins.imm)});"
            hooks.append(f'{{func="{name}",before_vram={ins.pc},text="{guard}"}}')
        return f"{name}(state.ram.data(), ctx);"

    def span(instructions):
        # The pinned generator emits "0 = expr" for writes to $zero. Discard the
        # result while retaining the bus read or possible arithmetic exception.
        parts, run = [], []
        for ins in instructions:
            reads, dest = ins.operands()
            add = ins.op == 0 and ins.fn == 0x20
            # Upstream stack analysis assumes a nonnegative, word-aligned frame offset.
            stack = ins.rs == 29 and ins.op in (35, 43) and (signed(ins.imm) < 0 or ins.imm % 4)
            if (not add and not stack and ins.op not in (16, 34, 38, 42, 46)
                    and (dest or not ins.word or ins.op in (40, 41, 43))):
                run.append(ins)
                continue
            if run:
                parts.append(scalar_span(run))
                run = []
            if stack:
                address = f"ctx->r29 + gpr({signed(ins.imm)})"
                parts.append(enter(ins.pc, [29], dest))
                if ins.op == 43:
                    parts.append(f"MACHINE.store_source({ins.rt}); "
                                 f"MACHINE.write<int32_t>({address}, int32_t(ctx->r{ins.rt}));")
                else:
                    assign = f"ctx->r{dest} = " if dest else ""
                    parts.append(f"{assign}MACHINE.read<int32_t>({address});")
                continue
            if add:
                parts.append(enter(ins.pc, reads, dest))
                assign = f"ctx->r{dest} = " if dest else ""
                parts.append(f"{assign}MACHINE.check_add(ctx->r{ins.rs}, int32_t(ctx->r{ins.rt}));")
                continue
            if ins.op == 16:
                parts.append(enter(ins.pc, (), dest))
                if ins.rs == 16:
                    parts.append("MACHINE.tlb_write();")
                elif ins.rs == 4:
                    parts.append(f"MACHINE.write_cp0({ins.rd}, {ins.rt}, ctx->r{ins.rt});")
                elif dest:
                    parts.append(f"ctx->r{ins.rt} = MACHINE.read_entry_hi();")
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
                parts.append(f"MACHINE.read<{loads[ins.op]}>(ctx->r{ins.rs} + gpr({signed(ins.imm)}));")
        if run:
            parts.append(scalar_span(run))
        return " ".join(parts)

    dispatch = []
    for block in blocks.values():
        name = f"block_{block.start:08x}"
        dispatch.append(f"case 0x{block.start:08x}u: next = {name}(state); break;")
        cases.append(f"static N64_NOINLINE uint32_t {name}(n64::Machine& state) {{")
        cases.append("recomp_context* ctx = &state; uint32_t next;")
        if block.body:
            cases.append(span(block.body))
        extent = len(block.body) * 4
        if block.control:
            extent += 8
            cases.extend(transfer(block, span([block.slot])))
        elif block.stop:
            if not block.end & 3 and (entry <= block.end < entry + len(data) - skip or mapped(block.end)):
                extent += 4
            cases.append(enter(block.end))
            if block.stop == "target outside aligned initial load" and not block.end & 3:
                cases.append("MACHINE.unprepared();")
            else:
                cases.append(f'MACHINE.halt("{block.stop}");')
        else:
            cases.append(f"next = 0x{block.end:08x}u;")
        if extent:
            address = entry + offset + block.start - va if mapped(block.start) else block.start
            protection.append(f"state.protect(0x{address:08x}u, {extent});")
        cases.append("}" if block.stop else "return next; }")

    if not any(funcs):
        raise ValueError(f"No scalar span at entry {entry:#x}: {blocks[entry].stop}")
    # Input names and generated C identifiers are independent of user paths and header strings.
    def section(name, base, rom, size, spans):
        return (f'[[section]]\nname="{name}"\nrom={rom}\nvram={base}\nsize={size}\n'
                + "functions=[\n" + ",\n".join(spans) + "\n]\n")

    symbols = section("initial", entry, skip, len(data) - skip, funcs[0])
    if funcs[1]:
        symbols += section("mapped", va, offset, length, funcs[1])
    files = {"symbols.toml": symbols,
             "recomp.toml": '[input]\nrom_file_path="image.bin"\nsymbols_file_path="symbols.toml"\n'
                            'output_func_path="generated"\nfunctions_per_output_file=4096\n'
                            '[patches]\nhook=[\n' + ",\n".join(hooks) + "\n]\n"}
    for name, text in files.items():
        (work / name).write_text(text, encoding="ascii")
    (work / "image.bin").write_bytes(data)
    subprocess.run([GENERATOR, "recomp.toml"], cwd=work, stdout=subprocess.DEVNULL, check=True, timeout=60)
    generated = work / "generated/funcs_0.c"
    if generated.read_bytes().count(b"MACHINE.enter(") != len(hooks) or (work / "generated/funcs_1.c").exists():
        raise ValueError("Incomplete N64Recomp output")
    program = ['#include "generated/funcs_0.c"', *cases, 'static void execute(n64::Machine& state) {',
               f'state.load(0x{entry:08x}u, {len(data)}, "{hashlib.sha256(data).hexdigest()}");',
               *protection, f'uint32_t next = 0x{entry:08x}u;',
               'for (;;) { switch (next) {', *dispatch,
               'default: state.halt("unresolved native target", next);', '} } }']
    (work / "program.inc").write_text("\n".join(program), encoding="ascii")
