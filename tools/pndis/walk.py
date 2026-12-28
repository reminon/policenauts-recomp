"""Recursive-descent disassembly over the regions of a Program.

Code is first followed from the known entry points. Three weaker sources are then
tried, and everything they find is labelled so it can be checked separately:
jump tables with no bounds check, interrupt handlers passed to DOS, far
function pointers passed as arguments, and unreferenced functions recognised by
their prologue.
"""
from dataclasses import dataclass, field

import capstone
from capstone import x86

STOP = {"ret", "retf", "iret", "hlt"}
LOOKBACK = 16


@dataclass
class Result:
    instructions: dict = field(default_factory=dict)    # location -> capstone instruction
    previous: dict = field(default_factory=dict)        # location -> preceding location
    tables: dict = field(default_factory=dict)          # jump location -> (table offset, [targets])
    unresolved: dict = field(default_factory=dict)      # location -> reason
    cs_writes: list = field(default_factory=list)
    bad: dict = field(default_factory=dict)             # location -> reason
    guessed_tables: set = field(default_factory=set)    # jump locations sized by heuristic
    guessed_seeds: dict = field(default_factory=dict)   # location -> heuristic that found it


def walk(program, extra=()):
    """extra: locations seen at run time that no static reference reaches."""
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_16)
    md.detail = True
    result = Result()
    pending = [(location, None) for location, _ in program.seeds]
    pending += [(location, None) for location in extra]

    while True:
        _follow(program, md, result, pending)
        if not (_unbounded_tables(program, result, pending)
                or _interrupt_handlers(program, result, pending)
                or _callbacks(program, result, pending)
                or _prologues(program, result, pending)):
            return result


def _follow(program, md, result, pending):
    while pending:
        location, previous = pending.pop()
        if location in result.instructions or location in result.bad:
            continue
        key, offset = location
        region = program.regions[key]
        if not region.start <= offset < region.end:
            result.bad[location] = "target outside region"
            continue
        ins = next(md.disasm(region.data[offset:offset + 15], offset, 1), None)
        if ins is None or offset + ins.size > region.end:
            result.bad[location] = "invalid or truncated instruction"
            continue
        result.instructions[location] = ins
        result.previous[location] = previous
        _note_cs_write(result, location, ins)

        following = (key, offset + ins.size)
        name = ins.mnemonic.split()[-1]
        operand = ins.operands[0] if ins.operands else None

        if name in STOP:
            continue
        if ins.group(x86.X86_GRP_JUMP) or ins.group(x86.X86_GRP_CALL) or name.startswith("loop"):
            is_call = ins.group(x86.X86_GRP_CALL)
            unconditional = name in ("jmp", "ljmp")
            if name in ("lcall", "ljmp") and len(ins.operands) == 2:
                _far(program, result, pending, location, ins)
            elif operand.type == x86.X86_OP_IMM:
                pending.append(((key, operand.imm & 0xFFFF), location))
            elif not _switch(program, result, pending, location, ins):
                result.unresolved[location] = "indirect call" if is_call else "indirect jump"
            if not unconditional:
                pending.append((following, location))
            continue
        pending.append((following, location))


def code_bytes(result, key):
    covered = set()
    for (owner, offset), ins in result.instructions.items():
        if owner == key:
            covered.update(range(offset, offset + ins.size))
    return covered


def _table_operand(ins):
    if not ins.operands:
        return False
    operand = ins.operands[0]
    return (operand.type == x86.X86_OP_MEM and operand.mem.segment == x86.X86_REG_CS
            and operand.mem.base != 0)


def _unbounded_tables(program, result, pending):
    """A table ends where code begins: at decoded bytes or at its own lowest target."""
    found = False
    covered = {}
    for location, reason in sorted(result.unresolved.items()):
        ins = result.instructions[location]
        if not reason.startswith("indirect") or not _table_operand(ins):
            continue
        key = location[0]
        region = program.regions[key]
        if key not in covered:
            covered[key] = code_bytes(result, key)
        table = offset = ins.operands[0].mem.disp & 0xFFFF
        targets, limit = [], region.end
        while offset + 2 <= limit and offset not in covered[key] and offset + 1 not in covered[key]:
            target = int.from_bytes(region.data[offset:offset + 2], "little")
            if not region.start <= target < region.end:
                break
            targets.append(target)
            if target > table:
                limit = min(limit, target)
            offset += 2
        if targets:
            del result.unresolved[location]
            result.tables[location] = (table, targets)
            result.guessed_tables.add(location)
            pending.extend(((key, t), location) for t in targets)
            found = True
    return found


def _guess(result, pending, location, why):
    if location in result.instructions or location in result.bad or location in result.guessed_seeds:
        return False
    result.guessed_seeds[location] = why
    pending.append((location, None))
    return True


def _interrupt_handlers(program, result, pending):
    """INT 21h AH=25h installs DS:DX. Follow DX when DS was copied from CS."""
    found = False
    for location, ins in list(result.instructions.items()):
        if ins.mnemonic != "int" or ins.operands[0].imm != 0x21:
            continue
        function = dx = None
        ds_is_cs = False
        history = list(_history(result, location))
        for i, older in enumerate(history):
            text = "%s %s" % (older.mnemonic, older.op_str)
            if function is None and text.startswith(("mov ah, ", "mov ax, ")):
                value = int(older.op_str.split(", ")[1], 0) if older.op_str[4].isdigit() else -1
                function = value >> 8 if text.startswith("mov ax") else value
            elif dx is None and text.startswith("mov dx, ") and older.operands[1].type == x86.X86_OP_IMM:
                dx = older.operands[1].imm & 0xFFFF
            elif text == "pop ds" and i + 1 < len(history) and history[i + 1].op_str == "cs":
                ds_is_cs = True
        if function == 0x25 and dx is not None and ds_is_cs:
            key = location[0]
            region = program.regions[key]
            if region.start <= dx < region.end:
                found |= _guess(result, pending, (key, dx), "interrupt handler")
    return found


def _callbacks(program, result, pending):
    """A far pointer to a function, passed as PUSH segment; PUSH offset, where the
    segment is one the loader relocates."""
    found = False
    for (key, offset), ins in list(result.instructions.items()):
        region = program.regions[key]
        if key[0] == "drv" or ins.mnemonic != "push" or ins.size != 3 or offset + 1 not in region.relocs:
            continue
        following = result.instructions.get((key, offset + ins.size))
        if following is None or following.mnemonic != "push" or following.operands[0].type != x86.X86_OP_IMM:
            continue
        paragraph = program.relocated_paragraph(region, ins.operands[0].imm & 0xFFFF)
        if paragraph is None:
            continue
        target = program.far_target(paragraph, following.operands[0].imm & 0xFFFF)
        if target is None:
            continue
        other = program.regions[target[0]]
        if other.start <= target[1] < other.end:
            found |= _guess(result, pending, target, "callback")
    return found


def _is_prologue(data, offset):
    """PUSH BP; MOV BP,SP, or ENTER with a frame under 2 KB and no nesting."""
    if data[offset:offset + 3] == b"\x55\x8b\xec":
        return True
    return offset + 4 <= len(data) and data[offset] == 0xC8 and data[offset + 2] < 8 and data[offset + 3] == 0


def _prologues(program, result, pending):
    """Unreferenced functions: a prologue at the start of an unreached gap."""
    found = False
    used = {key: set() for key in program.regions}
    for (key, offset), ins in result.instructions.items():
        used[key].update(range(offset, offset + ins.size))
    for (key, _), (table, targets) in result.tables.items():
        used[key].update(range(table, table + 2 * len(targets)))
    for key, region in program.regions.items():
        for offset in range(region.start, region.end - 2):
            if offset in used[key] or (offset > region.start and offset - 1 not in used[key]
                                       and region.data[offset - 1] not in (0x00, 0x90, 0xC3, 0xCB)):
                continue
            if _is_prologue(region.data, offset):
                found |= _guess(result, pending, (key, offset), "prologue")
    return found


def _far(program, result, pending, location, ins):
    key, offset = location
    region = program.regions[key]
    segment_word = offset + ins.size - 2
    paragraph, target_offset = ins.operands[0].imm, ins.operands[1].imm
    if segment_word not in region.relocs:
        result.unresolved[location] = "far transfer to an unrelocated address"
        return
    if key[0] == "drv":
        target = (("drv", paragraph), target_offset) if ("drv", paragraph) in program.regions else None
    else:
        paragraph = program.relocated_paragraph(region, paragraph)
        target = None if paragraph is None else program.far_target(paragraph, target_offset)
    if target is None:
        result.unresolved[location] = "far transfer outside known code"
    else:
        pending.append((target, location))


def _history(result, location):
    for _ in range(LOOKBACK):
        location = result.previous.get(location)
        if location is None:
            return
        yield result.instructions[location]


def _switch(program, result, pending, location, ins):
    """Recognise the two jump table shapes the Borland compiler emits."""
    operand = ins.operands[0]
    if operand.type != x86.X86_OP_MEM or operand.mem.segment != x86.X86_REG_CS:
        return False
    if operand.mem.base == 0:
        return False
    history = list(_history(result, location))
    displacement = operand.mem.disp & 0xFFFF
    count = table = None

    # Dense switch: the closest conditional branch is the bounds check.
    for i, older in enumerate(history):
        if older.group(x86.X86_GRP_JUMP):
            if older.mnemonic in ("ja", "jbe") and i + 1 < len(history):
                compare = history[i + 1]
                if compare.mnemonic == "cmp" and compare.operands[1].type == x86.X86_OP_IMM:
                    count, table = (compare.operands[1].imm & 0xFFFF) + 1, displacement
            break

    # Sparse switch: a linear search over CX keys at BX, targets following them.
    if count is None:
        constants = {}
        for older in history:
            ops = older.operands
            if older.mnemonic == "mov" and ops[0].type == x86.X86_OP_REG and ops[1].type == x86.X86_OP_IMM:
                constants.setdefault(older.reg_name(ops[0].reg), ops[1].imm & 0xFFFF)
        cases, keys = constants.get("cx"), constants.get("bx")
        if cases and keys is not None and displacement and displacement % (2 * cases) == 0:
            count, table = cases, (keys + displacement) & 0xFFFF

    key = location[0]
    region = program.regions[key]
    if count is None or table + 2 * count > len(region.data):
        return False
    targets = [int.from_bytes(region.data[table + 2 * n:table + 2 * n + 2], "little") for n in range(count)]
    if not all(region.start <= t < region.end for t in targets):
        return False
    result.tables[location] = (table, targets)
    pending.extend(((key, t), location) for t in targets)
    return True


def _note_cs_write(result, location, ins):
    for operand in ins.operands:
        if (operand.type == x86.X86_OP_MEM and operand.mem.segment == x86.X86_REG_CS
                and operand.access & capstone.CS_AC_WRITE):
            result.cs_writes.append(location)
            return
