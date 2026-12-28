"""Translate one decoded x86 instruction into C statements (see runtime/cpu.h).

The emitted code assumes `cpu *c`. It leaves c->ip at the next instruction.
A control transfer sets c->ip (and CS) and then runs the BRANCH macro, which the
surrounding code defines.
"""
from capstone import x86

REG32 = ["eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"]
REG16 = ["ax", "cx", "dx", "bx", "sp", "bp", "si", "di"]
REG8 = ["al", "cl", "dl", "bl"]
REG8H = ["ah", "ch", "dh", "bh"]
SEGS = ["es", "cs", "ss", "ds", "fs", "gs"]

CONDITIONS = {
    "jo": "c->of", "jno": "!c->of", "jb": "c->cf", "jae": "!c->cf", "je": "c->zf", "jne": "!c->zf",
    "jbe": "c->cf || c->zf", "ja": "!c->cf && !c->zf", "js": "c->sf", "jns": "!c->sf",
    "jp": "c->pf", "jnp": "!c->pf", "jl": "c->sf != c->of", "jge": "c->sf == c->of",
    "jle": "c->zf || c->sf != c->of", "jg": "!c->zf && c->sf == c->of",
}
SHIFTS = {"rol": "ROL", "ror": "ROR", "rcl": "RCL", "rcr": "RCR", "shl": "SHL", "sal": "SHL",
          "shr": "SHR", "sar": "SAR"}
FLAG_OPS = {"clc": "c->cf = 0;", "stc": "c->cf = 1;", "cmc": "c->cf = !c->cf;",
            "cli": "c->intf = 0;", "sti": "c->intf = 1;", "cld": "c->df = 0;", "std": "c->df = 1;"}


class Unsupported(Exception):
    pass


class Lifter:
    def __init__(self, ins):
        self.ins = ins
        self.opsize = 4 if 0x66 in ins.prefix else 2
        self.adsize = 4 if 0x67 in ins.prefix else 2
        self.override = _SEGMENT_PREFIXES.get(ins.prefix[1])
        self.lines = []
        self.temps = 0

    def emit(self, text):
        self.lines.append(text)

    def temp(self, expression, kind="uint32_t"):
        name = "t%d" % self.temps
        self.temps += 1
        self.emit("%s %s = %s;" % (kind, name, expression))
        return name

    # operands ---------------------------------------------------------------
    def reg(self, name):
        for names, width in ((REG32, 4), (REG16, 2)):
            if name in names:
                i = names.index(name)
                return ("reg_get(c, %d, %d)" % (i, width),
                        lambda v, i=i, w=width: "reg_set(c, %d, %d, %s);" % (i, w, v), width)
        if name in REG8:
            i = REG8.index(name)
            return "reg_get(c, %d, 1)" % i, lambda v: "reg_set(c, %d, 1, %s);" % (i, v), 1
        if name in REG8H:
            i = REG8H.index(name)
            return "hi_get(c, %d)" % i, lambda v: "hi_set(c, %d, %s);" % (i, v), 1
        if name in SEGS:
            i = SEGS.index(name)
            return "c->s[%d]" % i, lambda v: "c->s[%d] = (uint16_t)(%s);" % (i, v), 2
        raise Unsupported("register " + name)

    def address(self, mem):
        """Return (segment expression, offset temporary) for a memory operand."""
        parts = []
        base = self.ins.reg_name(mem.base) if mem.base else None
        if base:
            parts.append(self.reg(base)[0])
        if mem.index:
            parts.append("%s * %d" % (self.reg(self.ins.reg_name(mem.index))[0], mem.scale))
        parts.append("0x%xu" % (mem.disp & 0xFFFFFFFF))
        mask = "0xffffu" if self.adsize == 2 else "0xffffffffu"
        offset = self.temp("(%s) & %s" % (" + ".join(parts), mask))
        segment = (self.ins.reg_name(mem.segment) if mem.segment
                   else "ss" if base in ("bp", "ebp", "esp") else "ds")
        return "c->s[%d]" % SEGS.index(segment), offset

    def operand(self, op, width=None):
        """Return (read expression, writer, width)."""
        if op.type == x86.X86_OP_REG:
            return self.reg(self.ins.reg_name(op.reg))
        width = width or op.size
        if op.type == x86.X86_OP_IMM:
            return "0x%xu" % (op.imm & ((1 << (8 * width)) - 1)), None, width
        segment, offset = self.address(op.mem)
        return ("rd(c, %s, %s, %d)" % (segment, offset, width),
                lambda v: "wr(c, %s, %s, %d, %s);" % (segment, offset, width, v), width)

    def jump(self, offset, segment=None):
        if segment is not None:
            self.emit("c->s[CS] = (uint16_t)(%s);" % segment)
        self.emit("c->ip = (uint16_t)(%s);" % offset)
        self.emit("BRANCH;")

    # instructions -----------------------------------------------------------
    def lift(self):
        ins = self.ins
        words = ins.mnemonic.split()
        name = words[-1]
        ops = ins.operands
        following = (ins.address + ins.size) & 0xFFFF
        opcode = ins.opcode[0]
        self.emit("c->ip = 0x%04x;" % following)

        string = {0xA4: ("movs", 1), 0xA5: ("movs", 0), 0xA6: ("cmps", 1), 0xA7: ("cmps", 0),
                  0xAA: ("stos", 1), 0xAB: ("stos", 0), 0xAC: ("lods", 1), 0xAD: ("lods", 0),
                  0xAE: ("scas", 1), 0xAF: ("scas", 0), 0x6C: ("ins", 1), 0x6D: ("ins", 0),
                  0x6E: ("outs", 1), 0x6F: ("outs", 0)}.get(opcode)

        if string:
            self.string(string[0], string[1] or self.opsize)
        elif opcode == 0x98:
            src, dst = (1, 2) if self.opsize == 2 else (2, 4)
            self.emit("reg_set(c, AX, %d, (uint32_t)sext(reg_get(c, AX, %d), %d));" % (dst, src, src))
        elif opcode == 0x99:
            w = self.opsize
            self.emit("reg_set(c, DX, %d, reg_get(c, AX, %d) & sign_of(%d) ? mask_of(%d) : 0);" % (w, w, w, w))
        elif name == "lahf":
            self.emit("hi_set(c, AX, flags_get(c) & 0xd7u);")
        elif name == "sahf":
            self.emit("flags_set(c, (flags_get(c) & ~0xd5u) | (hi_get(c, AX) & 0xd5u));")
        elif opcode == 0x9C:
            self.emit("push(c, %d, flags_get(c));" % self.opsize)
        elif opcode == 0x9D:
            self.emit("flags_set(c, pop(c, %d));" % self.opsize)
        elif opcode == 0x60:
            sp = self.temp("reg_get(c, SP, %d)" % self.opsize)
            for i in range(8):
                self.emit("push(c, %d, %s);" % (self.opsize, sp if i == 4 else "reg_get(c, %d, %d)" % (i, self.opsize)))
        elif opcode == 0x61:
            for i in reversed(range(8)):
                if i == 4:
                    self.emit("pop(c, %d);" % self.opsize)
                else:
                    self.emit("reg_set(c, %d, %d, pop(c, %d));" % (i, self.opsize, self.opsize))
        elif name in ("mov", "movzx"):
            _, write, width = self.operand(ops[0])
            read = self.operand(ops[1], None if name == "movzx" else width)[0]
            self.emit(write(read))
        elif name == "movsx":
            _, write, _ = self.operand(ops[0])
            read, _, width = self.operand(ops[1])
            self.emit(write("(uint32_t)sext(%s, %d)" % (read, width)))
        elif name in ("add", "adc", "sub", "sbb", "cmp", "and", "or", "xor", "test"):
            read, write, w = self.operand(ops[0])
            source = self.operand(ops[1], w)[0]
            a, b = self.temp(read), self.temp(source)
            expression = {
                "add": "add_f(c, {a}, {b}, 0, {w})", "adc": "add_f(c, {a}, {b}, c->cf, {w})",
                "sub": "sub_f(c, {a}, {b}, 0, {w})", "sbb": "sub_f(c, {a}, {b}, c->cf, {w})",
                "cmp": "sub_f(c, {a}, {b}, 0, {w})", "and": "logic_f(c, {a} & {b}, {w})",
                "test": "logic_f(c, {a} & {b}, {w})", "or": "logic_f(c, {a} | {b}, {w})",
                "xor": "logic_f(c, {a} ^ {b}, {w})"}[name].format(a=a, b=b, w=w)
            if name in ("cmp", "test"):
                self.emit("(void)%s;" % expression)
            else:
                self.emit(write(expression))
        elif name in ("inc", "dec"):
            read, write, w = self.operand(ops[0])
            carry = self.temp("c->cf", "uint8_t")
            self.emit(write("%s_f(c, %s, 1, 0, %d)" % ("add" if name == "inc" else "sub", read, w)))
            self.emit("c->cf = %s;" % carry)
        elif name == "neg":
            read, write, w = self.operand(ops[0])
            self.emit(write("sub_f(c, 0, %s, 0, %d)" % (read, w)))
        elif name == "not":
            read, write, _ = self.operand(ops[0])
            self.emit(write("~%s" % read))
        elif name in SHIFTS:
            read, write, w = self.operand(ops[0])
            if opcode in (0xD0, 0xD1):
                count = "1"
            elif opcode in (0xD2, 0xD3):
                count = "reg_get(c, CX, 1)"
            else:
                count = "%d" % (ops[1].imm & 0xFF)
            self.emit(write("shift_f(c, %s, %s, %s, %d)" % (SHIFTS[name], read, count, w)))
        elif name in ("mul", "imul") and len(ops) == 1:
            read, _, w = self.operand(ops[0])
            self.emit("mul_f(c, %s, %d, %d);" % (read, w, name == "imul"))
        elif name == "imul":
            _, write, w = self.operand(ops[0])
            a = self.temp(self.operand(ops[len(ops) - 2], w)[0])
            b = self.temp(self.operand(ops[len(ops) - 1], w)[0]) if len(ops) == 3 else None
            if len(ops) == 2:
                b, a = a, self.temp(self.operand(ops[0])[0])
            p = self.temp("(int64_t)sext(%s, %d) * sext(%s, %d)" % (a, w, b, w), "int64_t")
            self.emit(write("(uint32_t)%s" % p))
            self.emit("c->cf = c->of = %s != sext((uint32_t)%s, %d);" % (p, p, w))
        elif name in ("div", "idiv"):
            read, _, w = self.operand(ops[0])
            self.emit("if (!div_f(c, %s, %d, %d)) { c->ip = 0x%04x; c->interrupt(c, 0); BRANCH; }"
                      % (read, w, name == "idiv", ins.address & 0xFFFF))
        elif name == "daa":
            self.emit("daa_f(c);")
        elif name == "aam":
            base = ops[0].imm & 0xFF if ops else 10
            if base == 0:  # a divide fault, as for DIV
                self.emit("c->ip = 0x%04x; c->interrupt(c, 0); BRANCH;" % (ins.address & 0xFFFF))
            else:
                al = self.temp("reg_get(c, AX, 1)")
                self.emit("reg_set(c, AX, 2, (%s / %d) << 8 | %s %% %d);" % (al, base, al, base))
                self.emit("szp(c, reg_get(c, AX, 1), 1);")
        elif name == "xchg":
            read_a, write_a, w = self.operand(ops[0])
            read_b, write_b, _ = self.operand(ops[1], w)
            a, b = self.temp(read_a), self.temp(read_b)
            self.emit(write_a(b))
            self.emit(write_b(a))
        elif name == "lea":
            _, write, _ = self.operand(ops[0])
            self.emit(write(self.address(ops[1].mem)[1]))
        elif name in ("les", "lds", "lss", "lfs", "lgs"):
            _, write, w = self.operand(ops[0])
            segment, offset = self.address(ops[1].mem)
            value = self.temp("rd(c, %s, %s, %d)" % (segment, offset, w))
            new_segment = self.temp("rd(c, %s, %s + %d, 2)" % (segment, offset, w))
            self.emit(write(value))
            self.emit("c->s[%d] = (uint16_t)%s;" % (SEGS.index(name[1:]), new_segment))
        elif name == "push":
            read = self.operand(ops[0], self.opsize)[0]
            if ops[0].type == x86.X86_OP_IMM and ops[0].size == 1:
                read = "0x%xu" % (ops[0].imm & ((1 << (8 * self.opsize)) - 1))
            self.emit("push(c, %d, %s);" % (self.opsize, self.temp(read)))
        elif name == "pop":
            value = self.temp("pop(c, %d)" % self.opsize)
            self.emit(self.operand(ops[0], self.opsize)[1](value))
        elif name == "leave":
            self.emit("reg_set(c, SP, 2, c->r[BP]);")
            self.emit("reg_set(c, BP, %d, pop(c, %d));" % (self.opsize, self.opsize))
        elif name == "enter":
            size, level = ops[0].imm & 0xFFFF, ops[1].imm & 0x1F
            if level:
                raise Unsupported("enter with nesting level")
            self.emit("push(c, %d, c->r[BP]);" % self.opsize)
            self.emit("reg_set(c, BP, 2, c->r[SP]);")
            self.emit("reg_set(c, SP, 2, c->r[SP] - %d);" % size)
        elif name == "xlatb":
            segment = SEGS.index(self.override or "ds")
            self.emit("reg_set(c, AX, 1, rd(c, c->s[%d], (c->r[BX] + reg_get(c, AX, 1)) & 0xffff, 1));" % segment)
        elif name in FLAG_OPS:
            self.emit(FLAG_OPS[name])
        elif name == "nop":
            pass
        elif name in CONDITIONS:
            self.emit("if (%s) { c->ip = 0x%04x; BRANCH; }" % (CONDITIONS[name], ops[0].imm & 0xFFFF))
        elif name in ("jcxz", "jecxz"):
            self.emit("if (!reg_get(c, CX, %d)) { c->ip = 0x%04x; BRANCH; }" % (self.adsize, ops[0].imm & 0xFFFF))
        elif name in ("loop", "loope", "loopne"):
            w = self.adsize
            self.emit("reg_set(c, CX, %d, reg_get(c, CX, %d) - 1);" % (w, w))
            extra = {"loop": "", "loope": " && c->zf", "loopne": " && !c->zf"}[name]
            self.emit("if (reg_get(c, CX, %d)%s) { c->ip = 0x%04x; BRANCH; }" % (w, extra, ops[0].imm & 0xFFFF))
        elif name in ("jmp", "call") and opcode not in (0x9A, 0xEA):
            if ops[0].type == x86.X86_OP_IMM:
                target = "0x%xu" % (ops[0].imm & 0xFFFF)
            else:
                target = self.temp(self.operand(ops[0], 2)[0])
            if name == "call":
                self.emit("push(c, 2, 0x%04x);" % following)
            self.jump(target)
        elif name in ("lcall", "ljmp"):
            if opcode in (0x9A, 0xEA):
                segment, offset = "0x%xu" % ops[0].imm, "0x%xu" % ops[1].imm
            else:
                seg, off = self.address(ops[0].mem)
                offset = self.temp("rd(c, %s, %s, 2)" % (seg, off))
                segment = self.temp("rd(c, %s, %s + 2, 2)" % (seg, off))
            if name == "lcall":
                self.emit("push(c, 2, c->s[CS]);")
                self.emit("push(c, 2, 0x%04x);" % following)
            self.jump(offset, segment)
        elif name in ("ret", "retf"):
            offset = self.temp("pop(c, 2)")
            segment = self.temp("pop(c, 2)") if name == "retf" else None
            if ops:
                self.emit("reg_set(c, SP, 2, c->r[SP] + %d);" % (ops[0].imm & 0xFFFF))
            self.jump(offset, segment)
        elif name == "iret":
            offset, segment = self.temp("pop(c, 2)"), self.temp("pop(c, 2)")
            self.emit("flags_set(c, pop(c, 2));")
            self.jump(offset, segment)
        elif name in ("int", "int1", "int3"):
            number = 1 if name == "int1" else 3 if name == "int3" else ops[0].imm & 0xFF
            self.emit("c->interrupt(c, %d);" % number)
            self.emit("BRANCH;")
        elif name == "in":
            _, write, w = self.operand(ops[0])
            self.emit(write("c->in(c, (uint16_t)%s, %d)" % (self.operand(ops[1], 1 if ops[1].type == x86.X86_OP_IMM else None)[0], w)))
        elif name == "out":
            port = self.operand(ops[0], 1 if ops[0].type == x86.X86_OP_IMM else None)[0]
            read, _, w = self.operand(ops[1])
            self.emit("c->out(c, (uint16_t)%s, %s, %d);" % (port, read, w))
        else:
            raise Unsupported(ins.mnemonic)
        return "\n".join(self.lines)

    def string(self, op, w):
        if self.adsize != 2:
            raise Unsupported("32-bit addressed string instruction")
        rep = self.ins.prefix[0]
        source = "c->s[%d]" % SEGS.index(self.override or "ds")
        si, di = "(c->r[SI] & 0xffff)", "(c->r[DI] & 0xffff)"
        step = "(c->df ? -%d : %d)" % (w, w)
        advance_si = "reg_set(c, SI, 2, c->r[SI] + %s);" % step
        advance_di = "reg_set(c, DI, 2, c->r[DI] + %s);" % step
        body = {
            "movs": ["wr(c, c->s[ES], %s, %d, rd(c, %s, %s, %d));" % (di, w, source, si, w), advance_si, advance_di],
            "stos": ["wr(c, c->s[ES], %s, %d, reg_get(c, AX, %d));" % (di, w, w), advance_di],
            "lods": ["reg_set(c, AX, %d, rd(c, %s, %s, %d));" % (w, source, si, w), advance_si],
            "scas": ["(void)sub_f(c, reg_get(c, AX, %d), rd(c, c->s[ES], %s, %d), 0, %d);" % (w, di, w, w), advance_di],
            "cmps": ["{ uint32_t a = rd(c, %s, %s, %d), b = rd(c, c->s[ES], %s, %d); (void)sub_f(c, a, b, 0, %d); }"
                     % (source, si, w, di, w, w), advance_si, advance_di],
            "ins": ["wr(c, c->s[ES], %s, %d, c->in(c, (uint16_t)c->r[DX], %d));" % (di, w, w), advance_di],
            "outs": ["c->out(c, (uint16_t)c->r[DX], rd(c, %s, %s, %d), %d);" % (source, si, w, w), advance_si],
        }[op]
        if rep not in (0xF2, 0xF3):
            self.lines += body
            return
        self.emit("while (c->r[CX] & 0xffff) {")
        self.lines += body
        self.emit("reg_set(c, CX, 2, c->r[CX] - 1);")
        if op in ("scas", "cmps"):
            self.emit("if (%sc->zf) break;" % ("!" if rep == 0xF3 else ""))
        self.emit("}")


_SEGMENT_PREFIXES = {0x26: "es", 0x2E: "cs", 0x36: "ss", 0x3E: "ds", 0x64: "fs", 0x65: "gs"}


def lift(ins):
    return Lifter(ins).lift()
