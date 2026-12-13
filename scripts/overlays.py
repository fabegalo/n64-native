"""Offline inventory of compressed files and relocatable MIPS text."""
import hashlib
import struct


def relocate(image, link, base, relocations=None, checks=None):
    """Predict text for a given load address without modifying guest RAM."""
    trailer = int.from_bytes(image[-4:], "big")
    if not 24 <= trailer <= len(image) or trailer & 3 or (link | base) & 3:
        raise ValueError("Invalid overlay extent")
    header = len(image)-trailer
    size, data, rodata, bss, count = struct.unpack_from(">5I", image, header)
    if not size or size & 3 or size+data+rodata != header or count*4+24 > trailer:
        raise ValueError("Invalid overlay sections")
    result = bytearray(image[:size])
    high, patched, seen = {}, {}, set()
    for i in range(count):
        entry, = struct.unpack_from(">I", image, header+20+i*4)
        if entry >> 30 != 1:
            continue
        kind, at = entry >> 24 & 63, entry & 0xffffff
        if at in seen or at >= size or at & 3:
            raise ValueError("Invalid relocation address")
        seen.add(at)
        word, = struct.unpack_from(">I", image, at)
        if kind == 5 and word >> 26 == 15 and (word >> 16 & 31):
            high[word >> 16 & 31] = (at, (word & 0xffff) << 16)
            continue
        if kind == 4 and word >> 26 in (2, 3):
            target = ((link+at+4) & 0xf0000000) | ((word & 0x3ffffff) << 2)
        elif (kind == 6 and word >> 26 in (9, 32, 33, 35, 36, 37, 40, 41, 43, 49, 53, 57)
              and (word >> 21 & 31) in high):
            upper, value = high[word >> 21 & 31]
            target = value + (word & 0x7fff) - (word & 0x8000)
        else:
            raise ValueError("Unsupported text relocation")
        if not link <= target < link+len(image)+bss:
            raise ValueError("Nonlocal relocation")
        relocated = base + target-link
        if checks is not None:
            checks.append((at, word, kind, target-link))
            if kind == 6:
                checks.append((upper, struct.unpack_from(">I", image, upper)[0], 5, target-link))
        if relocations is not None:
            relocations[link+at] = kind, target
            if kind == 6:
                relocations[link+upper] = 5, target
        if kind == 4:
            if (base+at+4) >> 28 != relocated >> 28:
                raise ValueError("Jump crosses region")
            struct.pack_into(">I", result, at, (word & 0xfc000000) | ((relocated >> 2) & 0x3ffffff))
        else:
            # A signed low half can carry into the LUI immediate.
            top = (relocated+0x8000) >> 16 & 0xffff
            if patched.setdefault(upper, top) != top:
                raise ValueError("Inconsistent HI16 relocation")
            struct.pack_into(">H", result, upper+2, top)
            struct.pack_into(">H", result, at+2, relocated & 0xffff)
        patched[at] = relocated
    if len(patched) != len(seen):
        raise ValueError("Unpaired HI16 relocation")
    return result


def references(data, keys):
    """Find aligned (start, end, address, limit) descriptors by content."""
    words = memoryview(data)[:len(data) & ~3]
    for pos, (word,) in enumerate(struct.iter_unpack(">I", words)):
        if word in keys:
            yield 4*pos


def catalog(rom, decode, overlay_text):
    # Physical/virtual file ranges and relocation footer layouts:
    # https://wiki.cloudmodding.com/oot/Filesystem
    # https://wiki.cloudmodding.com/oot/Overlay
    starts = set()
    off = rom.find(b"Yaz0")
    while off >= 0:
        starts.add(off)
        if len(starts) > 16384:
            raise ValueError("Too many compressed file candidates")
        off = rom.find(b"Yaz0", off+4)
    if not starts:
        return []
    files = {}
    for pos in references(rom, starts):
        if pos < 8 or pos+8 > len(rom):
            continue
        first, end, source, limit = struct.unpack_from(">4I", rom, pos-8)
        if (source+16 <= limit <= len(rom) and first < end and
                end-first == int.from_bytes(rom[source+4:source+8], "big")):
            files.setdefault(source, set()).add((first, end, limit))
    decoded, candidates = {}, {}
    budget = 128 << 20
    for source, rows in files.items():
        if len(rows) != 1:
            continue
        first, end, limit = next(iter(rows))
        budget -= end-first
        if budget < 0:
            raise ValueError("Compressed inventory exceeds offline budget")
        try:
            image = decode(memoryview(rom)[:limit], source)
        except ValueError:
            continue
        decoded[source] = image
        try:
            text, _ = overlay_text(image, fields=[])
        except ValueError:
            continue
        trailer = int.from_bytes(image[-4:], "big")
        bss, = struct.unpack_from(">I", image, len(image)-trailer+12)
        if len(text) >= 64 and len(image)+bss <= 0x800000:
            candidates.setdefault((first, end), []).append(
                (source, len(image)+bss, len(text), hashlib.sha256(text).hexdigest()))
    # The link address is metadata. It must never be used as a physical
    # allocation or as evidence that the guest has loaded the module.
    keys = {first for first, end in candidates}
    found = {}
    if keys:
        for data in [rom, *decoded.values()]:
            for pos in references(data, keys):
                if pos+16 > len(data):
                    continue
                first, end, base, limit = struct.unpack_from(">4I", data, pos)
                entries = candidates.get((first, end), ())
                if len(entries) != 1 or base & 3 or not 0x80000000 <= base < limit <= 0xa0000000:
                    continue
                source, size, length, digest = entries[0]
                if limit-base == size:
                    found.setdefault(source, set()).add((base, size, length, digest))
    result = []
    for source, options in sorted(found.items()):
        if len(options) != 1:
            continue
        base, size, length, digest = next(iter(options))
        image = decoded[source]
        try:
            if relocate(image, base, base) != image[:length]:
                continue
        except ValueError:
            continue
        result.append(dict(rom=source, link=base, size=size, text=length, sha256=digest))
    return result
