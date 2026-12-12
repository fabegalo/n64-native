"""Conservative offline reachability for the initial cartridge load. No guest interpreter."""
from collections import deque
from dataclasses import dataclass
import struct

WORD_LIMIT = 2048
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
            if self.word == 0x42000002:
                return (), 0
            if not self.word & 0x7ff:
                if self.rs == 0 and self.rd == 10:
                    return (), self.rt
                if self.rs == 4 and self.rd in (0, 2, 3, 5, 9, 10, 11, 13):
                    return (self.rt,), 0
        if self.op == 0:
            if self.fn in (0, 2, 3) and not self.rs:
                return (self.rt,), self.rd
            if self.fn in (0x20, 0x21, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2a, 0x2b, 0x2d, 0x2f) and not self.word & 0x7c0:
                return (self.rs, self.rt), self.rd
        if self.op == 15 and not self.rs:
            return (), self.rt
        if self.op in (8, 9, 10, 11, 12, 13, 14, 25, 32, 33, 34, 35, 36, 37, 38):
            return (self.rs,), self.rt
        if self.op in (40, 41, 42, 43, 46):
            return (self.rs, self.rt), 0
        return None

    def control(self):
        if self.op == 0 and self.fn in (8, 9) and not self.rt and not self.word & 0x7c0:
            if self.fn == 8 and not self.rd:
                return "jr"
            if self.fn == 9 and self.rd != self.rs:
                return "jalr"
        if self.op in (2, 3):
            return "j" if self.op == 2 else "jal"
        if self.op in (4, 5, 20, 21) or (self.op in (6, 7, 22, 23) and self.rt == 0):
            return "branch"
        if self.op == 1 and self.rt in (0, 1, 2, 3):
            return "branch"
        return None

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


def discover(entry, data, mapping=None, *, ipl3=False):
    if ipl3:
        if entry != IPL3_ENTRY or len(data) != DMEM_SIZE - HEADER_SIZE or not any(data) or mapping:
            raise ValueError("Missing or invalid cartridge IPL3")
    elif entry & 3 or not 0x80000000 <= entry < 0x80000000 + RAM_SIZE:
        raise ValueError("Unsupported entry mapping for the diagnostic KSEG0 handoff")
    elif not data or len(data) % 4 or len(data) > WINDOW or entry + len(data) > 0x80000000 + RAM_SIZE:
        raise ValueError("Invalid initial cartridge load extent")
    pending = deque([entry])
    blocks, covered, slots = {}, set(), set()
    leaders = {entry}

    def read(pc):
        if not pc & 3 and entry <= pc < entry + len(data):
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
            if len(covered) >= WORD_LIMIT:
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
            if len(covered) >= WORD_LIMIT:
                block.stop = "static discovery limit"
                break
            slot = read(pc + 4)
            if not slot or slot.operands() is None or pc + 4 in covered:
                block.stop = "unsupported or missing delay slot"
                break
            covered.add(pc + 4)
            slots.add(pc + 4)
            block.control, block.slot = ins, slot
            if kind == "branch":
                block.target = pc + 4 + 4 * signed(ins.imm)
            elif kind in ("j", "jal"):
                block.target = ((pc + 4) & 0xf0000000) | (ins.word & 0x3ffffff) << 2
            else:
                block.target = known.get(ins.rs)
            equal = ins.rs == ins.rt and ins.op in (4, 5, 20, 21)
            if not equal or ins.op in (4, 20):
                follow(block.target)
            if kind in ("jal", "jalr") or (kind == "branch" and (not equal or ins.op in (5, 21))):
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
    for target in slots & leaders:
        blocks[target] = Block(target, [], target, stop="transfer into a delay slot")
    if any(not (b.body or b.control or b.stop) for b in blocks.values()):
        raise ValueError("Invalid empty basic block")
    return dict(sorted(blocks.items()))


def summary(blocks):
    words = sum(len(b.body) + 2 * bool(b.control) for b in blocks.values())
    return dict(blocks=len(blocks), mapped_words=words,
                calls=[hex(b.target) for b in blocks.values() if b.control and
                       b.control.control() in ("jal", "jalr") and b.target is not None],
                indirect_sites=[hex(b.end) for b in blocks.values() if b.control and
                                b.control.control() in ("jr", "jalr")],
                boundaries={hex(b.end): b.stop for b in blocks.values() if b.stop})
