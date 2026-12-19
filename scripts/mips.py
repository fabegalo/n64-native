"""Conservative offline reachability for the initial cartridge load. No guest interpreter."""
from collections import deque
from dataclasses import dataclass
import re
import struct

WORD_LIMIT = 32768
EXTRA_LIMIT = 491520
ROOT_LIMIT = 128
WINDOW = 1024 * 1024
RAM_SIZE = 4 * 1024 * 1024
IPL3_ENTRY = 0xa4000040
DMEM_SIZE = 4096
HEADER_SIZE = 64


def signed(value):
    return (value ^ 0x8000) - 0x8000


@dataclass(frozen=True)
class Insn:
    pc: int
    word: int

    @property
    def op(self):
        return self.word >> 26

    @property
    def rs(self):
        return self.word >> 21 & 31

    @property
    def rt(self):
        return self.word >> 16 & 31

    @property
    def rd(self):
        return self.word >> 11 & 31

    @property
    def fn(self):
        return self.word & 63

    @property
    def imm(self):
        return self.word & 65535

    def operands(self):
        """Read registers and destination for validated scalar and TLB instructions."""
        if self.op == 16:
            if self.word in (0x42000001, 0x42000002, 0x42000008):
                return (), 0
            if not self.word & 0x7ff:
                if self.rs == 0 and self.rd in (0, 2, 3, 5, 8, 9, 10, 11, 12, 13, 14):
                    return (), self.rt
                if self.rs == 4 and self.rd in (0, 2, 3, 5, 9, 10, 11, 12, 13, 14, 28, 29):
                    return (self.rt,), 0
        if self.op == 17 and not self.word & 0x7ff:
            if self.rs == 0 or (self.rs == 2 and self.rd == 31):
                return (), self.rt
            if self.rs == 4 or (self.rs == 6 and self.rd == 31):
                return (self.rt,), 0
        if self.op == 17 and self.rs in (16, 17) and (self.word & 0x7ff) in (0x32, 0x3c, 0x3e):
            return (), 0
        if self.op == 17 and self.rs in (16, 17) and self.rt == 0 and self.fn in (5, 6, 7):
            return (), 0
        if self.op == 17 and self.rs in (16, 17) and (self.fn <= 3 or
                (self.rt == 0 and self.fn in (4, 13, 36, 33 if self.rs == 16 else 32))):
            return (), 0
        if self.op == 17 and self.rs == 20 and self.rt == 0 and self.fn in (32, 33):
            return (), 0
        if self.op == 0:
            if self.fn in (0x10, 0x12) and not (self.rs or self.rt or self.word & 0x7c0):
                return (), self.rd
            if self.fn in (0x11, 0x13) and not self.word & 0x1fffc0:
                return (self.rs,), 0
            if self.fn in (0x18, 0x19, 0x1a, 0x1b, 0x1d, 0x1e, 0x1f) and not self.word & 0xffc0:
                return (self.rs, self.rt), 0
            if self.fn in (4, 6, 7) and not self.word & 0x7c0:
                return (self.rs, self.rt), self.rd
            if self.fn in (0, 2, 3, 0x38, 0x3a, 0x3b, 0x3c, 0x3e, 0x3f) and not self.rs:
                return (self.rt,), self.rd
            if self.fn in (0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2a, 0x2b, 0x2d, 0x2f) and not self.word & 0x7c0:
                return (self.rs, self.rt), self.rd
        if self.op == 15 and not self.rs:
            return (), self.rt
        if self.op in (8, 9, 10, 11, 12, 13, 14, 25, 32, 33, 34, 35, 36, 37, 38, 55):
            return (self.rs,), self.rt
        if self.op == 47 and self.rt in (0, 1, 8, 9, 0x10, 0x11, 0x15, 0x19):
            return (self.rs,), 0
        if self.op in (49, 53, 57, 61):
            return (self.rs,), 0
        if self.op in (40, 41, 42, 43, 46, 63):
            return (self.rs, self.rt), 0
        return None

    def control(self):
        if self.word == 0x42000018:
            return "eret"
        if self.op == 17 and self.rs == 8 and self.rt <= 3:
            return "bc1"
        if self.op == 0 and self.fn in (8, 9) and not self.rt and not self.word & 0x7c0:
            if self.fn == 8 and not self.rd:
                return "jr"
            if self.fn == 9 and self.rd != self.rs:
                return "jalr"
        if self.op in (2, 3):
            return "j" if self.op == 2 else "jal"
        if self.op == 1 and self.rs == 0 and self.rt == 17:
            return "bal"
        if self.op in (4, 5, 20, 21) or (self.op in (6, 7, 22, 23) and self.rt == 0):
            return "branch"
        if self.op == 1 and self.rt in (0, 1, 2, 3):
            return "branch"
        return None

    def likely(self):
        return (self.op in (20, 21, 22, 23) or (self.op == 1 and self.rt in (2, 3))
                or (self.op == 17 and self.rs == 8 and self.rt in (2, 3)))

    def reason(self):
        if self.op == 0 and self.fn == 13:
            return "breakpoint"
        if self.op == 16:
            return f"unsupported COP0 rs={self.rs} rd={self.rd} fn={self.fn}"
        return f"unsupported opcode={self.op} fn={self.fn}"


def constant(ins, known):
    """Resolve register jumps only with local evidence. Never read a guessed pointer."""
    value = known.get(ins.rs)
    if ins.op == 15:
        return ins.imm << 16
    if value is not None:
        if ins.op in (8, 9):
            return (value + signed(ins.imm)) & 0xffffffff
        if ins.op == 13:
            return value | ins.imm
    return None


@dataclass
class Block:
    start: int
    body: list
    end: int
    control: object = None
    slot: object = None
    target: object = None
    stop: str = ""


def mapped_window(entry, length, page):
    """Intersect an observed virtual page with the immutable cartridge load."""
    if not page:
        return None
    va, pa, size = page
    if (size not in (4096, 16384, 65536, 262144, 1048576, 4194304, 16777216)
            or va % size or pa % size or not 0 <= va < 0x80000000 or not 0 <= pa < RAM_SIZE):
        raise ValueError("Invalid mapped page")
    start = entry - 0x80000000
    begin, end = max(start, pa), min(start + length, pa + size)
    if begin >= end:
        raise ValueError("Mapped page outside initial load")
    return va + begin - pa, begin - start, end - begin


def vector_stubs(entry, data):
    """Position-independent LUI, ADDIU/ORI, JR, NOP stubs for the common vector."""
    matches = {}
    for m in re.finditer(rb"\x3c.{9}\x00\x08\x00{4}", data, re.S):
        if m.start() & 3:
            continue
        a, b, c, _ = (Insn(0, word) for word in struct.unpack_from(">4I", data, m.start()))
        if not a.rs and a.rt and b.op in (9, 13) and b.rs == b.rt == a.rt and c.word == (a.rt << 21) | 8:
            matches.setdefault(m.group(), entry + m.start())
            if len(matches) > 8:
                raise ValueError("Too many candidate exception vectors")
    return list(matches.values())


def switch_targets(jump, read):
    """Recognize a bounded compiler switch. The guest still loads the actual JR target."""
    load, add, high, shift = (read(jump.pc - n * 4) for n in range(1, 5))
    if not all((load, add, high, shift)):
        return ()
    base = high.rt
    index = shift.rd
    if (not base or not index or base == index or not jump.rs or
            shift.op or shift.rs or shift.word & 0x7ff != 2 << 6 or
            high.op != 15 or high.rs or add.op or add.word & 0x7ff != 0x21 or not add.rd or
            {add.rs, add.rt} != {base, index} or
            load.op != 35 or load.rs != add.rd or load.rt != jump.rs):
        return ()
    # SLL may occupy the BEQ delay slot. A separate scalar slot must
    # preserve the checked index. The branch has already read the predicate.
    pc = shift.pc - 4
    branch = read(pc)
    if branch and branch.operands() is not None and branch.operands()[1] != shift.rt:
        pc -= 4
        branch = read(pc)
    if (not branch or branch.op != 4 or not branch.rs or branch.rt or
            0 <= signed(branch.imm) <= (jump.pc - pc) // 4):
        return ()
    # The scheduler may move independent scalar instructions between the
    # comparison and branch. Neither live register may change in that gap.
    for distance in (4, 8, 12):
        bound = read(pc - distance)
        if not bound:
            return ()
        if bound.op == 11 and bound.rt == branch.rs:
            break
        effect = bound.operands()
        if effect is None or effect[1] in (branch.rs, shift.rt):
            return ()
    else:
        return ()
    if bound.rs != shift.rt or bound.rs == bound.rt or not 1 <= bound.imm <= 256:
        return ()
    table = (high.imm << 16) + signed(load.imm)
    return table_targets(read, table, bound.imm)


def table_targets(read, table, count, sentinel=None):
    targets = []
    for i in range(count):
        item = read(table + 4*i)
        if not item:
            return ()
        if i == sentinel:
            if item.word:
                return ()
            continue
        if not read(item.word):
            return ()
        targets.append(item.word)
    return targets


def call_targets(jump, read):
    """Recover a bounded array of callbacks with a skipped sentinel index."""
    seq = [read(jump.pc - n * 4) for n in range(12, 0, -1)]
    if not all(seq):
        return ()
    high, low, sentinel, byte, skip, bound, guard, shift, add, load, arg1, arg2 = seq
    base, index, stop = high.rt, byte.rt, sentinel.rt
    if (len({0, base, index, stop}) != 4 or high.op != 15 or high.rs or
            low.op != 9 or low.rs != base or low.rt != base or
            sentinel.op != 9 or sentinel.rs or byte.op != 36 or
            skip.op != 4 or skip.rs != index or skip.rt != stop or
            bound.op != 11 or bound.rs != index or bound.rt in (0, index, base, stop) or
            not sentinel.imm < bound.imm <= 256 or guard.op != 4 or guard.rs != bound.rt or guard.rt):
        return ()
    if any(branch.pc + 4 + 4*signed(branch.imm) <= jump.pc + 4 for branch in (skip, guard)):
        return ()
    if (shift.op or shift.rs or shift.rt != index or shift.rd in (0, base, stop) or
            shift.word & 0x7ff != 2 << 6 or add.op or add.word & 0x7ff != 0x21 or
            {add.rs, add.rt} != {base, shift.rd} or add.rd in (0, base, stop) or
            load.op != 35 or load.rs != add.rd or load.rt != jump.rs or jump.rs in (0, base, stop)):
        return ()
    for ins in (arg1, arg2):
        effect = ins.operands()
        if effect is None or effect[1] in (jump.rs, base, stop):
            return ()
    table = (high.imm << 16) + signed(low.imm) + signed(load.imm)
    return table_targets(read, table, bound.imm, sentinel.imm)


def text_entries(base, text):
    """Enumerate aligned run starts without marking input bytes executable."""
    starts = [base]
    for offset in range(0, len(text)-4, 4):
        ins = Insn(base+offset, struct.unpack_from(">I", text, offset)[0])
        if ins.operands() is None:
            starts.append(base+offset+4)
    return starts


def discover(entry, data, mapping=None, *, ipl3=False, roots=(), modules=(), extra_words=0,
             include_entry=True, overlay_targets=(), linked=False, virtual_page=False, next_page=None):
    if next_page is not None and (not virtual_page or len(next_page) != 4096):
        raise ValueError("Invalid adjacent instruction page")
    if type(extra_words) is not int or not 0 <= extra_words <= EXTRA_LIMIT:
        raise ValueError("Invalid extended analysis budget")
    limit = WORD_LIMIT + extra_words
    if ipl3:
        if entry != IPL3_ENTRY or len(data) != DMEM_SIZE - HEADER_SIZE or not any(data):
            raise ValueError("Missing or invalid cartridge IPL3")
        if mapping:
            va, offset, size = mapping
            if ((va | offset | size) & 3 or not 0x80000000 <= va <= 0x80000000 + RAM_SIZE - DMEM_SIZE
                    or offset < 0 or size < 4 or offset + size > len(data)):
                raise ValueError("Invalid observed IPL3 relocation")
    elif virtual_page:
        if (mapping or modules or linked or entry & 4095 or len(data) != 4096 or
                not 0 <= entry < 0x80000000):
            raise ValueError("Invalid virtual instruction page")
    elif linked:
        # The original link address labels symbols only. Machine::enter
        # still checks the physical guest allocation on every instruction.
        if (mapping or modules or not data or (entry | len(data)) & 3 or len(data) > WINDOW or
                not 0x80000000 <= entry < entry + len(data) <= 0xa0000000):
            raise ValueError("Invalid linked text")
    elif entry & 3 or not 0x80000000 <= entry < 0x80000000 + RAM_SIZE:
        raise ValueError("Unsupported entry mapping for the diagnostic KSEG0 handoff")
    elif not data or len(data) % 4 or (len(data) > WINDOW and not modules) or entry + len(data) > 0x80000000 + RAM_SIZE:
        raise ValueError("Invalid initial cartridge load extent")
    # Static edges from translated overlays use the word budget, separate
    # from the observed execution targets and eight proven vector shapes.
    if len(roots) > ROOT_LIMIT + 8 or len(overlay_targets) > limit:
        raise ValueError("Invalid observed application targets")
    targets = [*roots, *overlay_targets]
    def backed(pc):
        return (entry <= pc < entry + len(data) or
                (mapping and not ipl3 and mapping[0] <= pc < mapping[0]+mapping[2]))
    if any(type(pc) is not int or pc & 3 or not backed(pc) for pc in targets):
        raise ValueError("Invalid application target address")
    pending = deque([entry, *targets] if include_entry else targets)
    blocks, covered, slots = {}, set(), set()
    leaders = set(pending)

    def read(pc):
        if not pc & 3 and entry <= pc < entry + len(data):
            if modules and pc >= min(entry+WINDOW, modules[0][0]) and not any(a <= pc < a+n for a, n, _ in modules):
                return None
            return Insn(pc, struct.unpack_from(">I", data, pc - entry)[0])
        if mapping and not pc & 3 and mapping[0] <= pc < mapping[0] + mapping[2]:
            return Insn(pc, struct.unpack_from(">I", data, pc - mapping[0] + mapping[1])[0])
        return None

    def follow(target):
        if target is not None and target not in leaders:
            leaders.add(target)
            pending.append(target)

    while pending:
        start = pc = pending.popleft()
        if start in slots:
            # Entering a former delay instruction directly executes it as
            # ordinary code with its own fallthrough, independent of order.
            if not read(start + 4):
                blocks[start] = Block(start, [], start, stop="missing fallthrough after delay slot")
                continue
            slots.remove(start)
            covered.remove(start)
        if start in covered:
            continue
        known = {0: 0}
        block = Block(start, [], pc)
        blocks[start] = block
        while True:
            block.end = pc
            if pc in covered:
                follow(pc)
                break
            ins = read(pc)
            if not ins or pc & 3:
                block.stop = "target outside aligned initial load"
                break
            if len(covered) >= limit:
                block.stop = "static discovery limit"
                break
            covered.add(pc)
            operands = ins.operands()
            if operands is not None:
                _, dest = operands
                if dest:
                    known[dest] = constant(ins, known)
                block.body.append(ins)
                pc += 4
                continue
            kind = ins.control()
            if not kind:
                block.stop = ins.reason()
                break
            if kind == "eret":
                block.control = ins
                break
            if len(covered) >= limit:
                block.stop = "static discovery limit"
                break
            slot = read(pc + 4)
            crosses = virtual_page and pc + 4 == entry + len(data) < 0x80000000
            if crosses and next_page is not None:
                slot = Insn(pc + 4, struct.unpack_from(">I", next_page)[0])
            # Discovering a PI neighbour must not invalidate an annulled slot.
            # Defer its stop until the taken path actually fetches that word.
            if (not slot and not crosses) or (slot and slot.operands() is None and not (crosses and ins.likely())):
                block.stop = "unsupported or missing delay slot"
                break
            if crosses:
                # Only the slot belongs to this transfer. Ordinary execution
                # of the next word belongs to the adjacent page's dispatcher.
                pass
            elif pc + 4 in covered:
                # A different predecessor has already discovered this word
                # as ordinary code. Keep both entry semantics.
                leaders.add(pc + 4)
            else:
                covered.add(pc + 4)
                slots.add(pc + 4)
            block.control, block.slot = ins, slot
            if kind in ("branch", "bal", "bc1"):
                block.target = pc + 4 + 4 * signed(ins.imm)
            elif kind in ("j", "jal"):
                block.target = ((pc + 4) & 0xf0000000) | (ins.word & 0x3ffffff) << 2
            else:
                block.target = known.get(ins.rs)
                if kind in ("jr", "jalr") and block.target is None:
                    candidates = switch_targets(ins, read) if kind == "jr" else call_targets(ins, read)
                    for target in candidates:
                        follow(target)
            equal = ins.rs == ins.rt and ins.op in (4, 5, 20, 21)
            if not equal or ins.op in (4, 20):
                follow(block.target)
            if kind in ("jal", "jalr", "bal", "bc1") or (kind == "branch" and (not equal or ins.op in (5, 21))):
                follow(pc + 8)
            break

    # Back edges may split a run already discovered from a different predecessor.
    for block in list(blocks.values()):
        begin, body = block.start, []
        for ins in block.body:
            if ins.pc != begin and ins.pc in leaders:
                blocks[begin] = Block(begin, body, ins.pc)
                begin, body = ins.pc, []
            body.append(ins)
        if (block.control or block.stop) and block.end != begin and block.end in leaders:
            blocks[begin] = Block(begin, body, block.end)
            begin, body = block.end, []
        blocks[begin] = Block(begin, body, block.end, block.control, block.slot, block.target, block.stop)
    if any(not (b.body or b.control or b.stop) for b in blocks.values()):
        raise ValueError("Invalid empty basic block")
    return dict(sorted(blocks.items()))


def summary(blocks):
    words = sum(len(b.body) + bool(b.control) + bool(b.slot) for b in blocks.values())
    return dict(blocks=len(blocks), mapped_words=words,
                calls=[hex(b.target) for b in blocks.values() if b.control and
                       b.control.control() in ("jal", "jalr") and b.target is not None],
                indirect_sites=[hex(b.end) for b in blocks.values() if b.control and
                                b.control.control() in ("jr", "jalr")],
                boundaries={hex(b.end): b.stop for b in blocks.values() if b.stop})
