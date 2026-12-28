"""Generate C for a whole program: one function per run of instructions.

usage: python3 -m pndis.gen PROGRAM.EXE DRIVER.SYS OUTPUT_DIR [SEEDS_FILE...]

DRIVER.SYS is the DOS device driver the game calls; it is translated along with
the program.

Each SEEDS_FILE holds "kind number offset" lines written by the runtime when it
reaches code that was not translated. The output is derived from the game's
program and must not be committed.
"""
import os
import struct
import sys

import capstone

from .image import Region, load, u16
from .lift import lift
from .walk import walk

LOAD_SEG, OVERLAY_SEG, DRIVER_SEG = 0x0810, 0xF000, 0xD100
CHUNK = 250


def read_seeds(path):
    if not path or not os.path.exists(path):
        return []
    with open(path) as handle:
        return [((kind, int(number)), int(offset, 16)) for kind, number, offset in (line.split() for line in handle)]


def relocate(program, region):
    """The region's bytes as they are once loaded, so that immediates are right."""
    data = bytearray(region.data)
    for offset in region.relocs:
        if region.key[0] == "drv":
            struct.pack_into("<H", data, offset, (u16(region.data, offset) + DRIVER_SEG) & 0xFFFF)
            continue
        value = program.relocated_paragraph(region, u16(region.data, offset))
        if value is None:
            raise ValueError("bad relocation in region %r" % (region.key,))
        struct.pack_into("<H", data, offset, (value + LOAD_SEG) & 0xFFFF)
    return bytes(data)


def add_driver(program, path):
    """A device driver is loaded as an image that starts with its header, which
    names the two entry points. It is either a flat file or an MZ executable."""
    with open(path, "rb") as handle:
        data = handle.read()
    relocs = []
    if data[:2] == b"MZ":
        header = struct.unpack_from("<14H", data)
        relocs = [paragraph * 16 + offset for offset, paragraph in
                  (struct.unpack_from("<2H", data, header[12] + i * 4) for i in range(header[3]))]
        data = data[header[4] * 16:(header[2] - 1) * 512 + (header[1] or 512)]
    # One region per segment the image refers to, each ending where the next starts.
    paragraphs = sorted({0} | {u16(data, at) for at in relocs if u16(data, at) * 16 < len(data)})
    for paragraph, following in zip(paragraphs, paragraphs[1:] + [None]):
        base = paragraph * 16
        end = min(len(data), base + 0x10000, len(data) if following is None else following * 16) - base
        program.regions["drv", paragraph] = Region(("drv", paragraph), data[base:base + end], 0, end,
                                                  {at - base for at in relocs if 0 <= at - base < end})
    strategy, interrupt = struct.unpack_from("<2H", data, 6)
    program.seeds += [((("drv", 0), strategy), "driver strategy"), ((("drv", 0), interrupt), "driver interrupt")]
    return data, relocs, strategy, interrupt


def segment_of(key):
    if key[0] == "drv":
        return DRIVER_SEG + key[1]
    return LOAD_SEG + key[1] if key[0] == "res" else OVERLAY_SEG + key[1]


def chunk_source(name, instructions, hooks):
    out = ["void %s(cpu *c) {" % name,
           "    const uint16_t cs = c->s[CS];",
           "again:",
           "    switch (c->ip) {"]
    for n, (offset, ins) in enumerate(instructions):
        out.append("    case 0x%04x: {" % offset)
        if offset in hooks:
            out.append("        %s(c);" % hooks[offset])
        out.append(lift(ins))
        out.append("    }")
        following = instructions[n + 1][0] if n + 1 < len(instructions) else None
        if following != offset + ins.size:
            out.append("        goto branch;")
        else:
            out.append("        /* fall through */")
    out += ["    default:", "        return;", "    }",
            "branch:",
            "    if (c->s[CS] != cs || --budget <= 0) return;",
            "    goto again;", "}"]
    return "\n".join(out) + "\n"


def decode(md, region, loaded, offset):
    """The instruction at offset as it is once loaded, or None if there is none."""
    ins = next(md.disasm(region.data[offset:offset + 15], offset, 1), None)
    now = next(md.disasm(loaded[offset:offset + 15], offset, 1), None)
    if ins is None or now is None or offset + ins.size > region.end:
        return None
    # A relocated word outside an operand: these bytes are data.
    return now if (now.size, now.mnemonic) == (ins.size, ins.mnemonic) else None


def the_rest(md, program, patched, result):
    """An instruction for every byte of the program's code that the walk did not
    reach. Code called only through pointers built at run time cannot be found by
    following it, so each place it could start is translated too. These only run
    if the program really jumps there; bytes that are data never do. The driver
    is left out, since most of what the walk misses there is its data."""
    reached = {key: set() for key in program.regions}
    for (key, offset), ins in result.instructions.items():
        reached[key].update(range(offset, offset + ins.size))
    for key, region in program.regions.items():
        if key[0] == "drv":
            continue
        for offset in range(region.start, region.end):
            if offset in reached[key]:
                continue
            ins = decode(md, region, patched[key], offset)
            if ins is None:
                continue
            try:
                lift(ins)
            except Exception:  # no translation: reaching it would stop the run and say so
                continue
            yield key, offset, ins


def array(kind, name, values):
    body = ",".join("0x%x" % v for v in values) or "0"
    return "static const %s %s[] = {%s};\n" % (kind, name, body)


def write(path, text):
    """Leave unchanged files alone, so that the build can skip them."""
    if os.path.exists(path):
        with open(path) as handle:
            if handle.read() == text:
                return
    with open(path, "w") as handle:
        handle.write(text)


def apply_patches(data, path):
    """The program with the same-size fixes of a .patches file applied."""
    data = bytearray(data)
    with open(path) as handle:
        for line in handle:
            line = line.split("#")[0].strip()
            if not line:
                continue
            offset, old, new = (part.strip() for part in line.split(":"))
            offset, old, new = int(offset, 16), bytes.fromhex(old), bytes.fromhex(new)
            if len(old) != len(new) or data[offset:offset + len(old)] != old:
                raise ValueError("%s: the patch at %x does not fit this program" % (path, offset))
            data[offset:offset + len(new)] = new
    return bytes(data)


def read_hooks(data, path):
    """{file offset: C function} from a .hooks file, for instructions as expected."""
    hooks = {}
    with open(path) as handle:
        for line in handle:
            line = line.split("#")[0].strip()
            if not line:
                continue
            offset, expected, name = (part.strip() for part in line.split(":"))
            offset, expected = int(offset, 16), bytes.fromhex(expected)
            if data[offset:offset + len(expected)] != expected:
                raise ValueError("%s: the hook at %x does not fit this program" % (path, offset))
            hooks[offset] = name
    return hooks


def main(path, driver, output, *inputs):
    """inputs are seed files, .patches files and .hooks files."""
    with open(path, "rb") as handle:
        data = handle.read()
    seeds = [name for name in inputs if not name.endswith((".patches", ".hooks"))]
    for name in inputs:
        if name.endswith(".patches"):
            data = apply_patches(data, name)
    hooks = {}
    for name in inputs:
        if name.endswith(".hooks"):
            hooks.update(read_hooks(data, name))
    program = load(data)
    driver_image, driver_relocs, strategy, interrupt = add_driver(program, driver)
    result = walk(program, [seed for name in seeds for seed in read_seeds(name)])
    os.makedirs(output, exist_ok=True)

    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_16)
    md.detail = True
    by_region = {key: [] for key in program.regions}
    patched = {key: relocate(program, region) for key, region in program.regions.items()}
    for (key, offset), ins in sorted(result.instructions.items()):
        now = decode(md, program.regions[key], patched[key], offset)
        if now is None:
            print("not code: %s %d %04x" % (key + (offset,)))
            continue
        by_region[key].append((offset, now))
    extra = 0
    for key, offset, ins in the_rest(md, program, patched, result):
        by_region[key].append((offset, ins))
        extra += 1
    for found in by_region.values():
        found.sort(key=lambda entry: entry[0])

    header_bytes = struct.unpack_from("<H", data, 8)[0] * 16
    placed = set()
    tables, names = [], []
    for key in sorted(by_region, key=segment_of):
        found = by_region[key]
        if not found:
            continue
        label = "%s_%d" % key
        entries = []
        source = ['#include "machine.h"\n#define BRANCH goto branch\n']
        here = {}
        if key[0] == "res":
            base = header_bytes + key[1] * 16
            here = {offset: hooks[base + offset] for offset, _ in found if base + offset in hooks}
            placed.update(base + offset for offset in here)
        for i in range(0, len(found), CHUNK):
            name = "%s_%04x" % (label, found[i][0])
            source.append(chunk_source(name, found[i:i + CHUNK], here))
            entries.append((found[i][0], name))
            names.append(name)
        write(os.path.join(output, label + ".c"), "".join(source))
        tables.append((segment_of(key), label, entries))
    if placed != set(hooks):
        raise ValueError("hooks that are not at decoded instructions: %s"
                         % ", ".join("%x" % offset for offset in sorted(set(hooks) - placed)))

    header = struct.unpack_from("<12H", data)
    header_size = header[4] * 16
    image_end = (header[2] - 1) * 512 + (header[1] or 512)
    image_relocs = []
    for i in range(header[3]):
        offset, paragraph = struct.unpack_from("<2H", data, u16(data, 0x18) + i * 4)
        image_relocs.append(paragraph * 16 + offset)

    out = ['#include "machine.h"\n']
    out += ["void %s(cpu *);\n" % name for name in names]
    for cs, label, entries in tables:
        out.append("static const chunk chunks_%s[] = {%s};\n" % (label, ",".join("{0x%x,%s}" % e for e in entries)))
    out.append("const region regions[] = {%s};\n" % ",".join(
        "{0x%x,%d,chunks_%s}" % (cs, len(entries), label) for cs, label, entries in tables))
    out.append("const int region_count = %d;\n" % len(tables))

    # Overlays and their stubs, straight from the FBOV segment table.
    block = (image_end + 15) & ~15
    overlay_rows, stub_rows = [], []
    for paragraph, (index, entries) in sorted(program.stubs.items()):
        region = program.regions["ovl", index]
        base = header_size + paragraph * 16
        file_offset = struct.unpack_from("<I", data, base + 4)[0]
        offsets = sorted(region.relocs)
        out.append(array("uint16_t", "ro_%d" % index, offsets))
        out.append(array("uint16_t", "rv_%d" % index, [u16(patched["ovl", index], o) for o in offsets]))
        overlay_rows.append("{0x%x,0x%x,0x%x,%d,ro_%d,rv_%d}" % (
            OVERLAY_SEG + index, block + 16 + file_offset, len(region.data), len(offsets), index, index))
        for slot, entry in enumerate(entries):
            stub_rows.append("{0x%x,0x%x,0x%x,0x%x}" % (LOAD_SEG + paragraph, 0x20 + slot * 5,
                                                        OVERLAY_SEG + index, entry))
    out.append("const overlay overlays[] = {%s};\n" % ",".join(overlay_rows))
    out.append("const int overlay_count = %d;\n" % len(overlay_rows))
    out.append("const stub stubs[] = {%s};\n" % ",".join(stub_rows))
    out.append("const int stub_count = %d;\n" % len(stub_rows))
    out.append("const uint32_t relocs[] = {%s};\n" % ",".join(map(str, image_relocs)))
    out.append("const uint32_t reloc_count = %d;\n" % len(image_relocs))
    out.append("const uint32_t exe_size = %d, image_offset = %d, image_size = %d;\n"
               % (len(data), header_size, image_end - header_size))
    out.append("const uint16_t entry_ss = 0x%x, entry_sp = 0x%x, entry_ip = 0x%x, entry_cs = 0x%x;\n"
               % (header[7], header[8], header[10], header[11]))
    driver_file = os.path.getsize(driver)
    with open(driver, "rb") as handle:
        header = handle.read().index(driver_image)
    out.append(array("uint32_t", "driver_reloc_list", driver_relocs).replace("static const uint32_t", "const uint32_t"))
    out.append("const uint32_t driver_reloc_count = %d;\n" % len(driver_relocs))
    out.append("const uint32_t driver_size = %d, driver_offset = %d, driver_image_size = %d;\n"
               % (driver_file, header, len(driver_image)))
    out.append("const uint16_t driver_strategy = 0x%x, driver_interrupt = 0x%x;\n" % (strategy, interrupt))
    write(os.path.join(output, "tables.c"), "".join(out))
    print("instructions", len(result.instructions), "and", extra, "speculative,", "chunks", len(names), "regions", len(tables))


if __name__ == "__main__":
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    main(*sys.argv[1:])
