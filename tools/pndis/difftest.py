"""Compare lifted C with the Unicorn CPU emulator, one instruction at a time.

usage: python3 -m pndis.difftest PROGRAM.EXE [states-per-instruction]

Every distinct encoding in the program is run from random machine states. The
registers, the defined flags and every written byte must match. Unicorn is an
emulator, so a pass means agreement with it, not with real hardware.
Port I/O and INT are calls into the runtime and are not compared.
"""
import collections
import ctypes
import os
import random
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

import unicorn
from unicorn import x86_const as ux

from .image import load
from .lift import SHIFTS, Unsupported, lift
from .walk import walk

MEMORY = 0x110000
CODE_SEGMENT = 0x1000
RUNTIME = ("int", "int1", "int3", "in", "out", "insb", "insw", "insd", "outsb", "outsw", "outsd")
CF, PF, AF, ZF, SF, TF, IF, DF, OF = (1 << n for n in (0, 2, 4, 6, 7, 8, 9, 10, 11))
SYSTEM = 0x7000  # IOPL and NT
COMPARED = CF | PF | AF | ZF | SF | TF | IF | DF | OF | SYSTEM
UC_REGS = [ux.UC_X86_REG_EAX, ux.UC_X86_REG_ECX, ux.UC_X86_REG_EDX, ux.UC_X86_REG_EBX,
           ux.UC_X86_REG_ESP, ux.UC_X86_REG_EBP, ux.UC_X86_REG_ESI, ux.UC_X86_REG_EDI]
UC_SEGS = [ux.UC_X86_REG_ES, ux.UC_X86_REG_CS, ux.UC_X86_REG_SS, ux.UC_X86_REG_DS,
           ux.UC_X86_REG_FS, ux.UC_X86_REG_GS]

HARNESS = r"""
#include <string.h>
int wrapped;
#define CPU_ACCESS(off, w) (wrapped |= ((off) & 0xffff) + (w) > 0x10000)
#include "cpu.h"
#define BRANCH return
typedef void (*fn)(cpu *);
extern fn *const tables[];
uint8_t memory[0x110000];
uint32_t written[65536];
int written_count, interrupted;
static uint8_t read8(cpu *c, uint32_t a) { return c->mem[a]; }
static void write8(cpu *c, uint32_t a, uint8_t v) {
    if (written_count < 65536) written[written_count++] = a;
    c->mem[a] = v;
}
static void interrupt(cpu *c, uint8_t n) { (void)c; interrupted = n + 1; }
void run(int shard, int index, uint32_t *state) {
    cpu c = {0};
    c.mem = memory; c.read8 = read8; c.write8 = write8; c.interrupt = interrupt;
    for (int i = 0; i < 8; i++) c.r[i] = state[i];
    for (int i = 0; i < 6; i++) c.s[i] = (uint16_t)state[8 + i];
    c.ip = (uint16_t)state[14];
    flags_set(&c, state[15]);
    written_count = interrupted = wrapped = 0;
    tables[shard][index](&c);
    for (int i = 0; i < 8; i++) state[i] = c.r[i];
    for (int i = 0; i < 6; i++) state[8 + i] = c.s[i];
    state[14] = c.ip;
    state[15] = flags_get(&c);
}
"""


def build(instructions, directory):
    runtime = os.path.join(os.path.dirname(__file__), "..", "..", "runtime")
    shards = [instructions[i:i + 2000] for i in range(0, len(instructions), 2000)]
    sources = []
    for number, shard in enumerate(shards):
        path = os.path.join(directory, "shard%d.c" % number)
        with open(path, "w") as out:
            out.write('extern int wrapped;\n#define CPU_ACCESS(off, w) (wrapped |= ((off) & 0xffff) + (w) > 0x10000)\n#include "cpu.h"\n#define BRANCH return\n')
            for i, ins in enumerate(shard):
                out.write("static void f%d(cpu *c) {\n%s\n}\n" % (i, lift(ins)))
            names = ",".join("f%d" % i for i in range(len(shard)))
            out.write("void (*const table%d[])(cpu *) = {%s};\n" % (number, names))
        sources.append(path)
    main = os.path.join(directory, "harness.c")
    with open(main, "w") as out:
        out.write(HARNESS)
        out.write("".join("extern fn const table%d[];\n" % n for n in range(len(shards))))
        out.write("fn *const tables[] = {%s};\n" % ",".join("(fn *)table%d" % n for n in range(len(shards))))
    sources.append(main)

    def compile_one(source):
        target = source[:-2] + ".o"
        subprocess.run(["gcc", "-O1", "-fPIC", "-I", runtime, "-c", source, "-o", target], check=True)
        return target

    with ThreadPoolExecutor(os.cpu_count()) as pool:
        objects = list(pool.map(compile_one, sources))
    library = os.path.join(directory, "lifted.so")
    subprocess.run(["gcc", "-shared", "-o", library] + objects, check=True)
    return ctypes.CDLL(library)


def undefined_flags(ins, state):
    name = ins.mnemonic.split()[-1]
    if name in ("and", "or", "xor", "test"):
        return AF
    if name in ("mul", "imul"):
        return SF | ZF | AF | PF
    if name in ("div", "idiv"):
        return CF | PF | AF | ZF | SF | OF
    if name == "daa":
        return OF
    if name == "aam":
        return CF | AF | OF
    if name in SHIFTS:
        opcode = ins.opcode[0]
        count = 1 if opcode in (0xD0, 0xD1) else state[1] if opcode in (0xD2, 0xD3) else ins.operands[1].imm
        count &= 31
        if not count:
            return 0
        width = ins.operands[0].size * 8
        mask = OF if count != 1 else 0
        if name in ("shl", "sal", "shr", "sar"):
            mask |= AF
            if count >= width and name != "sar":
                mask |= CF
        return mask
    return 0


def random_state(ins):
    state = [random.choice((random.getrandbits(32), random.getrandbits(8), 0, 0xFFFFFFFF, 0x80008000))
             if random.random() < 0.3 else random.getrandbits(32) for _ in range(8)]
    name = ins.mnemonic.split()[-1]
    if name in ("div", "idiv") and random.random() < 0.7:
        state[2] = random.choice((0, 0, random.getrandbits(4)))
        state[0] &= random.choice((0xFFFF00FF, 0xFFFFFFFF))
    if ins.prefix[0] in (0xF2, 0xF3):
        state[1] = state[1] & 0xFFFF0000 | random.randrange(7)
    state[4] = state[4] & 0xFFFF0000 | random.randrange(0x100, 0xFF00)
    segments = [random.randrange(0x2000, 0xF000) for _ in range(6)]
    segments[1] = CODE_SEGMENT
    flags = 2 | (random.getrandbits(12) & (CF | PF | AF | ZF | SF | DF | OF)) | (random.getrandbits(3) << 12)
    return state + segments + [ins.address & 0xFFFF, flags]


class Reference:
    def __init__(self, baseline):
        self.uc = unicorn.Uc(unicorn.UC_ARCH_X86, unicorn.UC_MODE_16)
        self.uc.mem_map(0, MEMORY)
        self.uc.mem_write(0, baseline)
        self.written, self.interrupted = set(), None
        self.uc.hook_add(unicorn.UC_HOOK_MEM_WRITE, self._write)
        self.uc.hook_add(unicorn.UC_HOOK_INTR, self._interrupt)

    def _write(self, uc, access, address, size, value, data):
        self.written.update(range(address, address + size))

    def _interrupt(self, uc, number, data):
        self.interrupted = number
        uc.emu_stop()

    def run(self, ins, state):
        uc = self.uc
        self.written, self.interrupted = set(), None
        for register, value in zip(UC_REGS, state[:8]):
            uc.reg_write(register, value)
        for register, value in zip(UC_SEGS, state[8:14]):
            uc.reg_write(register, value)
        uc.reg_write(ux.UC_X86_REG_EFLAGS, state[15])
        start = CODE_SEGMENT * 16 + state[14]
        if ins.prefix[0] in (0xF2, 0xF3):
            uc.emu_start(start, start + ins.size, count=100)
        else:
            uc.emu_start(start, MEMORY, count=1)
        return ([uc.reg_read(r) for r in UC_REGS] + [uc.reg_read(r) for r in UC_SEGS]
                + [uc.reg_read(ux.UC_X86_REG_IP), uc.reg_read(ux.UC_X86_REG_EFLAGS)])


def main(path, rounds):
    with open(path, "rb") as handle:
        result = walk(load(handle.read()))
    unique, skipped = {}, collections.Counter()
    for location, ins in sorted(result.instructions.items()):
        relative = ins.group(1) or ins.group(2) or ins.mnemonic.startswith("loop")
        key = (bytes(ins.bytes), ins.address if relative else None)
        if ins.mnemonic.split()[-1] in RUNTIME:
            skipped[ins.mnemonic.split()[-1]] += 1
        else:
            unique.setdefault(key, ins)
    instructions = list(unique.values())
    random.seed(1)
    baseline = random.randbytes(MEMORY)
    failures = collections.defaultdict(list)
    cases = wraps = selfwrites = 0
    with tempfile.TemporaryDirectory() as directory:
        library = build(instructions, directory)
        memory = (ctypes.c_uint8 * MEMORY).in_dll(library, "memory")
        ctypes.memmove(memory, baseline, MEMORY)
        written = (ctypes.c_uint32 * 65536).in_dll(library, "written")
        written_count = ctypes.c_int.in_dll(library, "written_count")
        interrupted = ctypes.c_int.in_dll(library, "interrupted")
        wrapped = ctypes.c_int.in_dll(library, "wrapped")
        view = memoryview(memory).cast("B")
        reference = Reference(baseline)
        for index, ins in enumerate(instructions):
            start = CODE_SEGMENT * 16 + (ins.address & 0xFFFF)
            code = bytes(ins.bytes)
            view[start:start + ins.size] = code
            reference.uc.mem_write(start, code)
            reference.uc.ctl_remove_cache(start, start + ins.size)
            for _ in range(rounds):
                state = random_state(ins)
                lifted = (ctypes.c_uint32 * 16)(*state)
                library.run(index // 2000, index % 2000, lifted)
                lifted = list(lifted)
                ours = set(written[:written_count.value])
                try:
                    theirs = reference.run(ins, state)
                    fault = reference.interrupted
                except unicorn.UcError as error:
                    theirs, fault = None, str(error)
                cases += 1
                problem = []
                if wrapped.value:
                    wraps += 1
                elif ours & set(range(start, start + ins.size)):
                    selfwrites += 1  # Unicorn restarts an instruction that rewrites itself
                elif interrupted.value or fault is not None:
                    if not (interrupted.value == 1 and fault == 0):
                        problem.append("interrupt lifted=%d reference=%s" % (interrupted.value, fault))
                else:
                    names = "eax ecx edx ebx esp ebp esi edi es cs ss ds fs gs ip".split()
                    problem = ["%s %x!=%x" % (n, a, b) for n, a, b in zip(names, lifted, theirs) if a != b]
                    difference = (lifted[15] ^ theirs[15]) & COMPARED & ~undefined_flags(ins, state)
                    if difference:
                        problem.append("flags %03x" % difference)
                    for address in sorted(ours | reference.written):
                        if view[address] != reference.uc.mem_read(address, 1)[0]:
                            problem.append("memory %05x" % address)
                            break
                view[start:start + ins.size] = code
                for address in ours | reference.written:
                    if not start <= address < start + ins.size:
                        view[address] = baseline[address]
                        reference.uc.mem_write(address, baseline[address:address + 1])
                if ours & set(range(start, start + ins.size)):
                    reference.uc.mem_write(start, code)
                    reference.uc.ctl_remove_cache(start, start + ins.size)
                if fault is not None:
                    # Unicorn keeps the pending exception, so the next fault would
                    # be reported as a double fault. Start from a fresh machine.
                    reference = Reference(baseline)
                    reference.uc.mem_write(start, code)
                if problem:
                    failures[ins.mnemonic].append((code.hex(" "), ins.op_str, problem, state))
            view[start:start + ins.size] = baseline[start:start + ins.size]
            reference.uc.mem_write(start, baseline[start:start + ins.size])
    print("instructions", len(instructions), "states each", rounds, "cases", cases)
    print("not compared (runtime calls)", dict(skipped))
    print("not compared (access across the segment end)", wraps)
    print("not compared (instruction overwrote itself)", selfwrites)
    print("failing cases", sum(map(len, failures.values())))
    for mnemonic, found in sorted(failures.items(), key=lambda item: -len(item[1])):
        code, operands, problem, state = found[0]
        print(" ", mnemonic, len(found), "|", code, "|", operands, "|", problem[:4])
        print("     eax..edi", " ".join("%x" % v for v in state[:8]), "segs", " ".join("%x" % v for v in state[8:14]), "flags %03x" % state[15])
    return 1 if failures else 0


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3):
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1], int(sys.argv[2]) if len(sys.argv) == 3 else 8))
