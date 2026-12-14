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
            return put(f"sp_read({i.rd})")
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
        return f"sp.vector_op<{i.fn}>({i.word >> 6 & 31}, {i.rd}, {i.rt}, {i.rs & 15});"
    if i.op == 0 and i.fn == 13:
        return "sp.broken = sp.halted = true; sp.interrupt |= sp.on_break;"
    return f'halt("unsupported RSP instruction", {i.pc});'


def generate_rsp(words, tasks=()):
    rows = ['#include "rsp_multiply.hpp"', "void n64::Machine::step_rsp() {",
            "const auto address = sp.pc; const auto fetched = sp_fetch(address);",
            "if (app_started && !sp.variant[address/4]) {"]
    if len(tasks) > 16:
        raise ValueError("Too many RSP task images")
    cases = [(0, pc, word) for pc, word in sorted(words.items())]
    for index, (start, code) in enumerate(tasks, 1):
        if (type(start) is not int or start & 3 or start < 0 or not code or start+len(code)*4 > 4096 or
                any(type(word) is not int or not 0 <= word < 2**32 for word in code)):
            raise ValueError("Invalid RSP task image")
        cases.extend((index, start + 4*i, word) for i, word in enumerate(code))
        values = ",".join(f"{word}u" for word in code)
        rows.append(f"if (!sp.variant[address/4]) match_task({index}, {start}, {{{values}}});")
    rows += ['if (!sp.variant[address/4]) halt("unprepared RSP task", address);', "}",
             "switch (sp.variant[address/4]*16 + address/256) {"]
    # Keep each native function small enough for MSVC to optimize. A stall
    # returns from the selected page before any retirement bookkeeping.
    page = None
    finish = ['default: halt("unprepared RSP code", address);',
              "} ++sp.retired; if (app_started) ++sp.task_instructions; if (sp.single) sp.halted = true;",
              "}(address, fetched);"]
    for pos, (index, pc, word) in enumerate(cases):
        if type(pc) is not int or pc & 3 or not 0 <= pc < 4096 or type(word) is not int or not 0 <= word < 2**32:
            raise ValueError("Invalid RSP code map")
        i = Insn(pc, word)
        key = index*16 + pc//256
        if key != page:
            if page is not None:
                rows.extend(finish)
            page = key
            rows += [f"case {key}: return [this](uint32_t address, uint32_t fetched) {{",
                     "switch (address & 255) {"]
        rows += [f"case {pc%256}:", f'if (fetched != {word}u) halt("changed RSP code", address);']
        sources = {i.rs} if i.op not in (2, 3, 15, 16, 18) else set()
        if i.op in (0, 4, 5, 40, 41, 43) or i.op in (16, 18) and i.rs == 4:
            sources.add(i.rt)
        for source in sorted(sources - {0}):
            rows.append(f"if (sp.scalar_ready[{source}] > sp.ticks) return;")
        if i.op == 18 and i.rs >= 16:
            rows.append(f"if (sp.vector_ready[{i.rd}] > sp.ticks || sp.vector_ready[{i.rt}] > sp.ticks) return;")
            rows.append(f"sp.vector_ready[{i.word >> 6 & 31}] = sp.ticks + 4;")
        if i.op == 18 and i.rs in (0, 2):
            rows.append(f"if (sp.vector_ready[{i.rd}] > sp.ticks) return;")
            rows.append(f"sp.scalar_ready[{i.rt}] = sp.ticks + 3;")
        if i.op == 18 and i.rs == 4:
            rows.append(f"sp.vector_ready[{i.rd}] = sp.ticks + 3;")
        if i.op == 58:
            if i.rd == 11:
                rows.append(f"for (unsigned n = {i.rt & ~7}; n < {(i.rt & ~7)+8}; ++n) "
                            "if (sp.vector_ready[n] > sp.ticks) return;")
            else:
                rows.append(f"if (sp.vector_ready[{i.rt}] > sp.ticks) return;")
        if i.op == 16:
            rows.append("if (sp.ticks == sp.last_load + 2) return;")
        if i.op in (32, 33, 35, 36, 37, 16, 50):
            rows.append("sp.last_load = sp.ticks;")
        if i.op == 50:
            if i.rd == 11:
                rows.append(f"std::fill_n(sp.vector_ready.begin()+{i.rt & ~7}, 8, sp.ticks+4);")
            else:
                rows.append(f"sp.vector_ready[{i.rt}] = sp.ticks + 4;")
        if i.op in (32, 33, 35, 36, 37) or i.op == 16 and i.rs == 0:
            rows.append(f"sp.scalar_ready[{i.rt}] = sp.ticks + 3;")
        rows += ["sp.pc = sp.next; sp.next = (sp.next + 4) & 4095;",
                 "sp.bubble = sp.pc != ((address + 4) & 4095);", instruction(i)]
        if (index and pc % 256 != 252 and pos+1 < len(cases) and cases[pos+1][:2] == (index, pc+4)
                and not (i.op == 16 and i.rs != 0) and not (i.op == 0 and i.fn == 13)):
            rows += [f"if (!idle_remaining || !chain_rsp({pc+4}, {index})) break;",
                     f"address = {pc+4}; fetched = sp_fetch(address);", "[[fallthrough]];"]
        else:
            rows.append("break;")
    if page is not None:
        rows.extend(finish)
    rows += ['default: halt("unprepared RSP code", address);', "} }"]
    return rows
