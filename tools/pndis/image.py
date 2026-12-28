"""Loader for a 16-bit MZ executable with a Borland VROOMM (FBOV) overlay block.

Code lives in "regions". A resident region is a code segment of the load image,
addressed by its paragraph. An overlay region is one overlay, addressed by the
index of its stub segment in the FBOV segment table. Offsets are what CS:IP
would hold, so a location is (region key, offset).
"""
import struct
from dataclasses import dataclass, field

SEG_CODE, SEG_OVERLAY = 1, 2
STUB_HEADER, STUB_ENTRY = 0x20, 5


@dataclass
class Region:
    key: tuple              # ("res", paragraph) or ("ovl", segment table index)
    data: bytes             # bytes addressable through this CS, starting at offset 0
    start: int              # first offset belonging to this region
    end: int                # one past the last offset
    relocs: set = field(default_factory=set)    # offsets of relocated segment words


@dataclass
class Program:
    regions: dict
    seeds: list             # (location, reason)
    stubs: dict             # stub paragraph -> (segment index, [entry offsets])
    segments: list          # FBOV segment table: (paragraph, maxoff, flags, minoff)
    by_paragraph: dict      # paragraph -> region key, resident code only

    def far_target(self, paragraph, offset):
        """Resolve a paragraph:offset far address (load-relative) to a location."""
        if paragraph in self.stubs:
            index, entries = self.stubs[paragraph]
            slot, rest = divmod(offset - STUB_HEADER, STUB_ENTRY)
            if offset >= STUB_HEADER and rest == 0 and slot < len(entries):
                return (("ovl", index), entries[slot])
            return None
        linear = paragraph * 16 + offset
        for par, key in self.by_paragraph.items():
            region = self.regions[key]
            local = linear - par * 16
            if par == paragraph and region.start <= local < region.end:
                return (key, local)
        for par, key in self.by_paragraph.items():
            region = self.regions[key]
            local = linear - par * 16
            if region.start <= local < region.end:
                return (key, local)
        return None

    def relocated_paragraph(self, region, value):
        """Turn the raw value of a relocated word into a load-relative paragraph."""
        if region.key[0] == "res":
            return value
        index, rest = divmod(value, 8)
        if rest or index >= len(self.segments):
            return None
        return self.segments[index][0]


def u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def load(data):
    magic, last, pages, nreloc, header_paragraphs = struct.unpack_from("<5H", data)
    if magic != 0x5A4D:
        raise ValueError("not an MZ executable")
    header = header_paragraphs * 16
    image_end = (pages - 1) * 512 + (last or 512)
    image = data[header:image_end]
    initial_ip, initial_cs = struct.unpack_from("<2H", data, 0x14)
    reloc_table = u16(data, 0x18)

    block = (image_end + 15) & ~15
    signature, _, segment_table, segment_count = struct.unpack_from("<4sIIi", data, block)
    if signature != b"FBOV":
        raise ValueError("no FBOV overlay block after the load image")
    overlay_area = block + 16
    segments = [struct.unpack_from("<4H", data, segment_table + i * 8) for i in range(segment_count)]

    relocations = []
    for i in range(nreloc):
        offset, paragraph = struct.unpack_from("<2H", data, reloc_table + i * 4)
        relocations.append(paragraph * 16 + offset)

    regions, stubs, by_paragraph, seeds = {}, {}, {}, []
    for index, (paragraph, maxoff, flags, minoff) in enumerate(segments):
        base = paragraph * 16
        if flags & SEG_OVERLAY:
            if image[base:base + 2] != b"\xcd\x3f":
                raise ValueError("segment %d: overlay stub does not start with INT 3Fh" % index)
            file_offset, code_size, reloc_size, count = struct.unpack_from("<I3H", image, base + 4)
            start = overlay_area + file_offset
            code = data[start:start + code_size]
            table = data[start + code_size:start + code_size + reloc_size]
            relocs = {u16(table, i) for i in range(0, reloc_size, 2)}
            regions[("ovl", index)] = Region(("ovl", index), code, 0, code_size, relocs)
            entries = [u16(image, base + STUB_HEADER + i * STUB_ENTRY + 2) for i in range(count)]
            stubs[paragraph] = (index, entries)
            seeds += [((("ovl", index), entry), "overlay entry") for entry in entries]
        elif flags & SEG_CODE and maxoff > minoff:
            key = ("res", paragraph)
            relocs = {linear - base for linear in relocations if minoff <= linear - base < maxoff}
            regions[key] = Region(key, image[base:base + maxoff], minoff, maxoff, relocs)
            by_paragraph[paragraph] = key

    program = Program(regions, seeds, stubs, segments, by_paragraph)

    entry = program.far_target(initial_cs, initial_ip)
    if entry is None:
        raise ValueError("MZ entry point is outside the code segments")
    program.seeds.insert(0, (entry, "MZ entry"))

    spans = [(k[1] * 16 + r.start, k[1] * 16 + r.end) for k, r in regions.items() if k[0] == "res"]
    for linear in relocations:
        if linear < 2 or any(a <= linear < b for a, b in spans):
            continue
        offset, paragraph = u16(image, linear - 2), u16(image, linear)
        target = program.far_target(paragraph, offset)
        if target is not None:
            program.seeds.append((target, "far pointer in data"))
    return program
