"""Generate a closed native dispatch table for observed RSP IMEM words."""
from mips import Insn, signed


def instruction(i):
    rs, rt = f"sp.get({i.rs})", f"sp.get({i.rt})"

    def put(expr):
        return f"sp.put({i.rt}, {expr});"

    if not i.word:
        return ""
    if i.op == 0 and i.fn in (0, 2, 3, 4, 6, 7):
        shift = "<<" if i.fn in (0, 4) else ">>"
        value = f"int32_t({rt})" if i.fn in (3, 7) else rt
        amount = f"({rs} & 31)" if i.fn >= 4 else i.word >> 6 & 31
        return f"sp.put({i.rd}, {value} {shift} {amount});"
    if i.op == 0 and i.fn in (32, 33, 34, 35, 36, 37, 38, 39, 42, 43):
        symbol = {32: "+", 33: "+", 34: "-", 35: "-", 36: "&", 37: "|", 38: "^",
                  39: "|", 42: "<", 43: "<"}[i.fn]
        if i.fn == 42:
            rs, rt = f"int32_t({rs})", f"int32_t({rt})"
        complement = "~" if i.fn == 39 else ""
        return f"sp.put({i.rd}, {complement}({rs} {symbol} {rt}));"
    if i.op == 0 and i.fn == 8 and not (i.word & 0x1fffc0):
        return f"sp.next = {rs} & 4092;"
    if i.op == 0 and i.fn == 9 and not (i.word & 0x1f07c0):
        # JALR reads its target before linking, even when rd equals rs.
        return f"{{ const uint32_t target = {rs} & 4092; sp.put({i.rd}, {(i.pc+8) & 4095}); sp.next = target; }}"
    if i.op == 16 and not i.word & 0x7ff:
        if i.rs == 0:
            return put(f"rsp_cop0_read({i.rd})")
        if i.rs == 4:
            return f"sp_write({i.rd}, {rt});"
    if i.op in (2, 3):
        link = f"sp.put(31, {(i.pc+8) & 4095}); " if i.op == 3 else ""
        return link + f"sp.next = {(i.word << 2) & 0xfff};"
    if i.op in (4, 5) or i.op == 1 and i.rt in (0, 1, 16, 17) or i.op in (6, 7) and not i.rt:
        cmp = {4: f"{rs} == {rt}", 5: f"{rs} != {rt}",
               6: f"int32_t({rs}) <= 0", 7: f"int32_t({rs}) > 0",
               1: f"int32_t({rs}) " + (">= 0" if i.rt & 1 else "< 0")}[i.op]
        link = f" sp.put(31, {(i.pc + 8) & 4095});" if i.op == 1 and i.rt & 16 else ""
        return f"if ({cmp}) sp.next = {(i.pc + 4 + 4 * signed(i.imm)) & 0xfff};" + link
    if i.op in (8, 9):
        return put(f"{rs} + uint32_t({signed(i.imm)})")
    if i.op in (10, 11):
        typ = "int32_t" if i.op == 10 else "uint32_t"
        return put(f"{typ}({rs}) < {typ}({signed(i.imm)})")
    if i.op == 13:
        # ORI on an unknown register still leaves unknown high bits. Defer
        # the fault until a consumer actually needs the value.
        return f"sp.or_immediate({i.rt}, {i.rs}, {i.imm}u);"
    if i.op in (12, 14):
        return put(f"{rs} " + {12: "&", 14: "^"}[i.op] + f" {i.imm}u")
    if i.op == 15 and not i.rs:
        return put(f"0x{i.imm << 16:x}u")
    if i.op in (32, 33, 35, 36, 37):
        typ = {32: "int8_t", 33: "int16_t", 35: "uint32_t", 36: "uint8_t", 37: "uint16_t"}[i.op]
        return put(f"{typ}(sp_load({rs} + uint32_t({signed(i.imm)}), sizeof({typ})))")
    if i.op in (40, 41, 43):
        return f"sp_store({rs} + uint32_t({signed(i.imm)}), {rt}, {i.op-39});"
    if i.op in (50, 58) and i.rd == 11:
        # LTV/STV select a diagonal in a bank of eight vectors. DMEM
        # wraps inside a 16-byte window starting on an 8-byte boundary.
        offset = ((i.word & 127) ^ 64) - 64
        element = i.word >> 7 & 15
        start = f"(addr & 8) + {element}" if i.op == 50 else "(addr & 7)"
        transfer = ("lane = uint16_t((sp_load(hi, 1) << 8) | sp_load(lo, 1));" if i.op == 50 else
                    "sp_store(hi, lane >> 8, 1); sp_store(lo, lane & 255, 1);")
        return (f"{{ const auto addr = {rs} + uint32_t({offset*16}); "
                f"for (unsigned n = 0; n < 8; ++n) {{ "
                f"auto& lane = sp.v[{i.rt & ~7} + ((n + {element//2}) & 7)][n]; "
                f"const auto pos = {start} + 2*n; "
                "const auto hi = (addr & ~7u) + (pos & 15), lo = (addr & ~7u) + ((pos+1) & 15); "
                + transfer + " } }")
    if i.op in (50, 58) and i.rd <= 4:
        offset = ((i.word & 127) ^ 64) - 64
        size = 1 << i.rd
        return (f"sp_transfer<{int(i.op == 58)}>({i.rt}, {rs} + uint32_t({offset*size}), "
                f"{i.word >> 7 & 15}, {size});")
    if i.op == 50 and i.rd == 5:
        offset = ((i.word & 127) ^ 64) - 64
        return f"sp_load_right({i.rt}, {rs} + uint32_t({offset*16}), {i.word >> 7 & 15});"
    if i.op in (50, 58) and i.rd in (6, 7) and not (i.word & 0x780):
        offset = ((i.word & 127) ^ 64) - 64
        return f"sp_packed<{int(i.op == 58)}>({i.rt}, {rs} + uint32_t({offset*8}), {14-i.rd});"
    if i.op == 18 and i.rs == 0 and not i.word & 0x7f:
        return put(f"sp.vector_word({i.rd}, {i.word >> 7 & 15})")
    if i.op == 18 and i.rs == 2 and i.rd < 3 and not i.word & 0x7ff:
        name = ("carry", "comparisons", "clip_equal")[i.rd]
        return put(f"uint32_t(int16_t(sp.{name}))")
    if i.op == 18 and i.rs == 4 and not i.word & 0xff:
        return f"sp.v[{i.rd}][{i.word >> 8 & 7}] = uint16_t({rt});"
    if i.op == 18 and i.rs >= 16 and i.fn == 0x33:
        return f"sp.vector_move({i.word >> 6 & 31}, {i.rd & 7}, {i.rt}, {i.rs & 15});"
    if i.op == 18 and i.rs in (24, 25, 26) and i.fn == 0x1d:
        return f"sp.read_accumulator({i.word >> 6 & 31}, {(26-i.rs)*16});"
    if i.op == 18 and i.rs >= 16 and i.fn in (0x30, 0x31, 0x32, 0x34, 0x35, 0x36):
        return f"sp.reciprocal<{i.fn}>({i.word >> 6 & 31}, {i.rd & 7}, {i.rt}, {i.rs & 15});"
    if i.op == 18 and i.rs >= 16 and (i.fn in (0, 1, 8, 9) or 4 <= i.fn <= 7 or 12 <= i.fn <= 15):
        return f"rsp_multiply<{i.fn}, {i.rs & 15}>(sp, {i.word >> 6 & 31}, {i.rd}, {i.rt});"
    if i.op == 18 and i.rs >= 16 and (i.fn in (16, 17, 19, 20, 21) or 32 <= i.fn <= 45):
        return f"sp.vector_imm<{i.fn}, {i.rs & 15}>({i.word >> 6 & 31}, {i.rd}, {i.rt});"
    if i.op == 0 and i.fn == 13:
        return "sp.broken = sp.halted = true; sp.interrupt |= sp.on_break;"
    return f'halt("unsupported RSP instruction", {i.pc});'


def static_target(i):
    """Target of a branch or jump with an immediate destination, else None."""
    if i.op in (2, 3):
        return (i.word << 2) & 0xfff
    if i.op in (4, 5) or i.op == 1 and i.rt in (0, 1, 16, 17) or i.op in (6, 7) and not i.rt:
        return (i.pc + 4 + 4 * signed(i.imm)) & 0xfff
    return None


def chainable(i):
    """Whether idle() may run this step inside a chain: no CPU clock read,
    no interrupt, DMA or RDP side effect."""
    if i.op == 16:
        return i.rs == 0 and not i.word & 0x7ff and i.rd != 12
    return not (i.op == 0 and i.fn == 13)


def dot_kernel(index, first, present):
    """Recognize a signed vector dot product in a verified task image."""
    if not index or first.op != 18 or first.rs < 16 or first.fn not in (0, 7):
        return None
    dest = first.word >> 6 & 31
    terms = [(first.rd, first.rt, first.rs & 15)]
    for n in range(1, 16):
        pc = first.pc + n*4
        if (index, pc) not in present:
            break
        i = Insn(pc, present[index, pc])
        if (i.op != 18 or i.rs < 16 or i.fn != first.fn+8 or
                (i.word >> 6 & 31) != dest or dest in (i.rd, i.rt)):
            break
        terms.append((i.rd, i.rt, i.rs & 15))
    if len(terms) < 3:
        return None
    args = ','.join(f'{{{s},{t},{e}}}' for s, t, e in terms)
    return (f'if (allow_rsp_hle && rsp_dot<{int(first.fn == 0)}>(sp, {index}, {first.pc}, limit, '
            f'{dest}, std::array<DotTerm, {len(terms)}>{{{{{args}}}}})) '
            '{ ++hle_groups; return false; }')


def generate_rsp(words, tasks=()):
    if len(tasks) > 16:
        raise ValueError("Too many RSP task images")
    cases = [(0, pc, word) for pc, word in sorted(words.items())]
    prologue = []
    for index, (start, code) in enumerate(tasks, 1):
        if (type(start) is not int or start & 3 or start < 0 or not code or start+len(code)*4 > 4096 or
                any(type(word) is not int or not 0 <= word < 2**32 for word in code)):
            raise ValueError("Invalid RSP task image")
        cases.extend((index, start + 4*i, word) for i, word in enumerate(code))
        values = ",".join(f"{word}u" for word in code)
        prologue.append(f"if (!m.sp.variant[address/4]) m.match_task({index}, {start}, {{{values}}});")
    for _, pc, word in cases:
        if type(pc) is not int or pc & 3 or not 0 <= pc < 4096 or type(word) is not int or not 0 <= word < 2**32:
            raise ValueError("Invalid RSP code map")
    present = {(index, pc): word for index, pc, word in cases}
    # Bit pc/4 of row `index`: a chain may enter this word of the image.
    table = [[0]*16 for _ in range(len(tasks)+1)]
    for (index, pc), word in present.items():
        if index and chainable(Insn(pc, word)):
            table[index][pc//256] |= 1 << (pc//4 % 64)
    rows = ['#include "rsp_multiply.hpp"',
            "namespace { constexpr uint64_t chain_entry[][16] = {" +
            ",".join("{" + ",".join(f"0x{bits:x}ull" for bits in row) + "}" for row in table) + "}; }",
            "bool n64::Machine::rsp_chainable(uint32_t pc) const {",
            "const unsigned image = sp.variant[pc/4];",
            "return image && (chain_entry[image][pc/256] >> (pc/4 % 64) & 1); }",
            # The task images stay out of step_rsp's own frame.
            "namespace { N64_NOINLINE void bind_task(n64::Machine& m, uint32_t address) {", *prologue,
            'if (!m.sp.variant[address/4]) m.halt("unprepared RSP task", address);', "} }"]
    # Page functions precede step_rsp, which dispatches to them.
    step = ["void n64::Machine::step_rsp() {",
            # idle() runs chains across pages and branches without returning.
            "for (;;) {",
            "const auto address = sp.pc;",
            "if (app_started && !sp.variant[address/4]) bind_task(*this, address);",
            "bool again = false;",
            "switch (sp.variant[address/4]*16 + address/256) {"]
    dispatch = []
    # Keep each native function small enough to optimize. A stall
    # returns from the selected page before any retirement bookkeeping.
    page = None
    finish = ['default: halt("unprepared RSP code", address);',
              "} ++sp.retired; if (app_started) ++sp.task_instructions; if (sp.single) sp.halted = true;",
              "return false; }"]
    # A chain keeps its clock, retirement count and sequential pc in registers.
    # COUNT and FLUSH write them back before every exit, branch and step that
    # can throw or read them, so memory is exact wherever a helper observes it.
    counters = ("[[maybe_unused]] uint64_t ticks = sp.ticks, retired = sp.retired;"
                " [[maybe_unused]] const uint64_t limit = tick_limit, tasks = sp.task_instructions - retired;")
    count = "sp.ticks = ticks; sp.retired = retired; sp.task_instructions = retired + tasks;"

    def flush(pc):
        return f"sp.pc = {pc & 4095}; sp.next = {(pc+4) & 4095}; {count}"

    def entry(index, pc):
        return pc < 4096 and (index, pc) in present and chainable(Insn(pc, present[index, pc]))

    for index, pc, word in cases:
        i = Insn(pc, word)
        key = index*16 + pc//256
        if key != page:
            if page is not None:
                rows.extend(finish)
            page = key
            # Task images are verified word by word when bound. Every IMEM
            # writer (SP DMA, CPU store) unbinds the words it changes, so a
            # bound word still holds its image. Unbound boot words keep the
            # fetch comparison.
            dispatch.append(f"case {key}: again = rsp_page<{key}>(address); break;")
            rows += [f"template<> N64_NOINLINE bool n64::Machine::rsp_page<{key}>(uint32_t address) {{",
                     "" if index else "const auto fetched = sp_fetch(address);",
                     counters, "switch (address & 255) {"]
        fast = index and chainable(i)
        kernel = dot_kernel(index, i, present)
        sources = {i.rs} if i.op not in (2, 3, 15, 16, 18) else set()
        if i.op in (0, 4, 5, 40, 41, 43) or i.op in (16, 18) and i.rs == 4:
            sources.add(i.rt)
        sources.discard(0)

        # The scoreboard: wait for each operand, then publish the results.
        # Inside a chain the clock moves straight to the first tick that can
        # issue, or to the chain's limit. Elsewhere one step waits one tick.
        def prelude(leave):
            def wait(until):
                if not fast:
                    return f"if ({until} > ticks) return false;"
                return (f"if (const uint64_t at = {until}; at > ticks) {{ if (at > limit) {{ "
                        f"if (limit > ticks) ticks = limit; {leave} return false; }} ticks = at; }}")
            out = [wait(f"sp.scalar_ready[{source}]") for source in sorted(sources)]
            if i.op == 18 and i.rs >= 16:
                out += [wait(f"sp.vector_ready[{reg}]") for reg in sorted({i.rd, i.rt})]
                out.append(f"sp.vector_ready[{i.word >> 6 & 31}] = ticks + 4;")
            if i.op == 18 and i.rs in (0, 2):
                out.append(wait(f"sp.vector_ready[{i.rd}]"))
                out.append(f"sp.scalar_ready[{i.rt}] = ticks + 3;")
            if i.op == 18 and i.rs == 4:
                out.append(f"sp.vector_ready[{i.rd}] = ticks + 3;")
            if i.op == 58:
                regs = range(i.rt & ~7, (i.rt & ~7)+8) if i.rd == 11 else (i.rt,)
                out += [wait(f"sp.vector_ready[{reg}]") for reg in regs]
            if i.op == 16:
                out.append(wait("(ticks == sp.last_load + 2 ? ticks + 1 : 0)"))
            if i.op in (32, 33, 35, 36, 37, 16, 50):
                out.append("sp.last_load = ticks;")
            if i.op == 50:
                if i.rd == 11:
                    out.append(f"std::fill_n(sp.vector_ready.begin()+{i.rt & ~7}, 8, ticks+4);")
                else:
                    out.append(f"sp.vector_ready[{i.rt}] = ticks + 4;")
            if i.op in (32, 33, 35, 36, 37) or i.op == 16 and i.rs == 0:
                out.append(f"sp.scalar_ready[{i.rt}] = ticks + 3;")
            return out

        rows.append(f"case {pc%256}:")
        if not fast:
            if kernel:
                rows.append(kernel)
            if not index:
                rows.append(f'if (fetched != {word}u) halt("changed RSP code", address);')
            rows += [*prelude(""), "sp.pc = sp.next; sp.next = (sp.next + 4) & 4095;",
                     "sp.bubble = sp.pc != ((address + 4) & 4095);", instruction(i), "break;"]
            continue

        jumps = static_target(i) is not None or i.op == 0 and i.fn in (8, 9)
        before = Insn(pc-4, present[index, pc-4]) if (index, pc-4) in present else None
        target = static_target(before) if before else None
        same = (pc+4) // 256 == pc // 256

        # L: a chain enters here, or a branch reached its delay slot. Memory
        # holds pc and next. Only the pc this step leaves shows whether it
        # runs in a delay slot: the preceding IMEM word may belong to another
        # image, such as an overlay ending with a branch.
        rows += [f"L{pc}:", *([f"if (allow_rsp_hle) {{ {count} {kernel} }}"] if kernel else []), *prelude(count),
                 f"if (sp.next == {(pc+4) & 4095}) goto B{pc};",
                 f"sp.pc = sp.next; sp.next = (sp.next + 4) & 4095; sp.bubble = true; {count}", instruction(i)]
        if not jumps and target is not None and entry(index, target):
            go = f"goto F{target};" if target // 256 == pc // 256 else f"{count} return true;"
            rows.append(f"if (sp.pc == {target}u && ticks + 2 <= limit && sp.variant[{target//4}] == {index}) {{ "
                        f"++retired; ticks += 2; sp.bubble = false; {go} }}")
        elif not jumps and before and before.op == 0 and before.fn in (8, 9):
            rows.append(f"if ((chain_entry[{index}][sp.pc/256] >> (sp.pc/4 % 64) & 1) && "
                        f"chain_jump(sp.pc, {index})) return true;")
        rows.append("break;")

        # F: the previous word of this image ran in sequence, or a taken
        # branch resolved to this word. B: the same step after its waits.
        throws = jumps or i.op in (16, 32, 33, 35, 36, 37, 40, 41, 43, 50, 58) or "halt(" in instruction(i)
        rows += [f"[[maybe_unused]] F{pc}:",
                 *([f"if (allow_rsp_hle) {{ {flush(pc)} {kernel} }}"] if kernel else []),
                 *prelude(flush(pc)), f"B{pc}:"]
        if throws:
            rows.append(flush(pc+4))
        elif sources:
            mask = sum(1 << source for source in sources)
            rows.append(f"if ((sp.known & {mask}u) != {mask}u) [[unlikely]] {{ {flush(pc+4)} }}")
        rows.append(instruction(i))
        if not entry(index, pc+4):
            rows += ["" if throws else flush(pc+4), "break;"]
            continue
        # A chained step must not read the CPU clock, which the enclosing
        # loop settles after the chain, nor raise an interrupt. A branch
        # continues into its delay slot.
        leave = "" if throws else flush(pc+4)
        rows.append(f"if (ticks >= limit || sp.variant[{(pc+4)//4}] != {index}) {{ {leave} break; }}")
        rows.append("++retired; ++ticks;")
        if not same:
            rows.append((count if throws else flush(pc+4)) + " return true;")
        else:
            rows.append(f"goto {'L' if jumps else 'F'}{pc+4};")
    if page is not None:
        rows.extend(finish)
    rows += [*step, *dispatch, 'default: halt("unprepared RSP code", address);', "}", "if (!again) return;", "} }"]
    return rows
