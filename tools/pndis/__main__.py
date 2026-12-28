"""Account for the code of an overlaid Borland executable.

usage: python3 -m pndis PROGRAM.EXE
"""
import collections
import sys

from capstone import x86

from .image import load
from .walk import walk


def show(location):
    (kind, number), offset = location
    return "%s %04x:%04x" % (kind, number, offset)


def coverage(program, result):
    used = {key: bytearray(len(r.data)) for key, r in program.regions.items()}
    for (key, offset), ins in result.instructions.items():
        used[key][offset:offset + ins.size] = b"\x01" * ins.size
    for (key, _), (table, targets) in result.tables.items():
        used[key][table:table + 2 * len(targets)] = b"\x02" * (2 * len(targets))
    return used


def gaps(region, marks):
    start = None
    for offset in range(region.start, region.end + 1):
        free = offset < region.end and not marks[offset]
        if free and start is None:
            start = offset
        elif not free and start is not None:
            yield start, offset - start
            start = None


def main(path):
    with open(path, "rb") as handle:
        program = load(handle.read())
    result = walk(program)
    used = coverage(program, result)

    print("%-9s %8s %8s %8s %8s" % ("region", "bytes", "code", "tables", "unknown"))
    totals = collections.Counter()
    all_gaps = []
    for key, region in sorted(program.regions.items()):
        marks = used[key][region.start:region.end]
        row = (len(marks), marks.count(1), marks.count(2), marks.count(0))
        print("%s %04x  %8d %8d %8d %8d" % (key + row))
        totals.update(dict(zip(("bytes", "code", "tables", "unknown"), row)))
        all_gaps += [(length, key, start) for start, length in gaps(region, used[key])]
    print("total", dict(totals))
    print("instructions", len(result.instructions), "jump tables", len(result.tables))
    print("unresolved", dict(collections.Counter(result.unresolved.values())))
    for location, reason in sorted(result.unresolved.items()):
        ins = result.instructions[location]
        print(" ", show(location), reason, "|", ins.mnemonic, ins.op_str)
    print("tables sized by heuristic", len(result.guessed_tables))
    for location in sorted(result.guessed_tables):
        print(" ", show(location), "entries", len(result.tables[location][1]))
    print("entry points found by heuristic", dict(collections.Counter(result.guessed_seeds.values())))
    print("writes through CS", len(result.cs_writes))
    patching = 0
    for location in sorted(result.cs_writes):
        ins = result.instructions[location]
        memory = next(o.mem for o in ins.operands if o.type == x86.X86_OP_MEM)
        address = memory.disp & 0xFFFF
        hit = next(((location[0], a) for a in range(address, max(address - 8, -1), -1)
                    if (location[0], a) in result.instructions
                    and a + result.instructions[location[0], a].size > address), None)
        note = ""
        if hit:
            patching += 1
            target = result.instructions[hit]
            note = "| patches %04x: %s %s" % (hit[1], target.mnemonic, target.op_str)
        print(" ", show(location), ins.mnemonic, ins.op_str, note)
    print("writes that land in decoded instructions", patching)
    print("bad targets", len(result.bad))
    for location, reason in sorted(result.bad.items()):
        print(" ", show(location), reason)
    print("unknown ranges", len(all_gaps))
    for length, key, start in sorted(all_gaps, reverse=True):
        data = program.regions[key].data[start:start + 12]
        print(" ", show((key, start)), length, data.hex(" "))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])
