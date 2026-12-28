/* x86 real-mode CPU state and the helpers used by lifted code. */
#ifndef PN_CPU_H
#define PN_CPU_H
#include <stdint.h>

enum { AX, CX, DX, BX, SP, BP, SI, DI };
enum { ES, CS, SS, DS, FS, GS };

typedef struct cpu cpu;
struct cpu {
    uint32_t r[8];
    uint16_t s[6];
    uint16_t ip;
    uint8_t cf, pf, af, zf, sf, tf, intf, df, of;
    uint16_t system_flags;              /* IOPL and NT: a 386 keeps them, and programs test that */
    uint8_t *mem;                       /* at least 0x110000 bytes */
    /* Supplied by the runtime. */
    uint8_t (*read8)(cpu *, uint32_t);
    void (*write8)(cpu *, uint32_t, uint8_t);
    uint32_t (*in)(cpu *, uint16_t, int);
    void (*out)(cpu *, uint16_t, uint32_t, int);
    void (*interrupt)(cpu *, uint8_t);
};

static inline uint32_t mask_of(int w) { return w == 4 ? 0xffffffffu : (1u << (w * 8)) - 1; }
static inline uint32_t sign_of(int w) { return 1u << (w * 8 - 1); }
static inline int32_t sext(uint32_t v, int w) {
    return w == 1 ? (int8_t)v : w == 2 ? (int16_t)v : (int32_t)v;
}

/* A word or dword that runs past offset FFFFh wraps to offset 0 here, as on an
 * 8086. A 386 faults instead, so correct code should never do it. Tests define
 * this hook to find such accesses. */
#ifndef CPU_ACCESS
#define CPU_ACCESS(off, w) ((void)0)
#endif

/* Linear address of a segment. The runtime overrides this to give overlays
 * homes above the first megabyte. */
#ifndef CPU_SEGMENT_BASE
#define CPU_SEGMENT_BASE(s) ((uint32_t)(s) << 4)
#endif

static inline uint32_t rd(cpu *c, uint16_t seg, uint32_t off, int w) {
    uint32_t v = 0;
    CPU_ACCESS(off, w);
    for (int i = 0; i < w; i++)
        v |= (uint32_t)c->read8(c, CPU_SEGMENT_BASE(seg) + ((off + i) & 0xffff)) << (8 * i);
    return v;
}
static inline void wr(cpu *c, uint16_t seg, uint32_t off, int w, uint32_t v) {
    CPU_ACCESS(off, w);
    for (int i = 0; i < w; i++)
        c->write8(c, CPU_SEGMENT_BASE(seg) + ((off + i) & 0xffff), (uint8_t)(v >> (8 * i)));
}

static inline uint32_t reg_get(const cpu *c, int i, int w) { return c->r[i] & mask_of(w); }
static inline void reg_set(cpu *c, int i, int w, uint32_t v) {
    c->r[i] = (c->r[i] & ~mask_of(w)) | (v & mask_of(w));
}
static inline uint32_t hi_get(const cpu *c, int i) { return (c->r[i] >> 8) & 0xff; }
static inline void hi_set(cpu *c, int i, uint32_t v) {
    c->r[i] = (c->r[i] & ~0xff00u) | ((v & 0xff) << 8);
}

static inline void push(cpu *c, int w, uint32_t v) {
    uint16_t sp = (uint16_t)(c->r[SP] - w);
    reg_set(c, SP, 2, sp);
    wr(c, c->s[SS], sp, w, v);
}
static inline uint32_t pop(cpu *c, int w) {
    uint32_t v = rd(c, c->s[SS], c->r[SP] & 0xffff, w);
    reg_set(c, SP, 2, c->r[SP] + w);
    return v;
}

static inline void szp(cpu *c, uint32_t v, int w) {
    v &= mask_of(w);
    c->zf = v == 0;
    c->sf = (v & sign_of(w)) != 0;
    c->pf = !__builtin_parity(v & 0xff);
}
static inline uint32_t add_f(cpu *c, uint32_t a, uint32_t b, uint32_t carry, int w) {
    uint64_t t = (uint64_t)a + b + carry;
    uint32_t v = (uint32_t)t & mask_of(w);
    c->cf = (t >> (w * 8)) & 1;
    c->af = ((a ^ b ^ v) >> 4) & 1;
    c->of = ((~(a ^ b) & (a ^ v)) & sign_of(w)) != 0;
    szp(c, v, w);
    return v;
}
static inline uint32_t sub_f(cpu *c, uint32_t a, uint32_t b, uint32_t borrow, int w) {
    uint32_t v = (a - b - borrow) & mask_of(w);
    c->cf = (uint64_t)a < (uint64_t)b + borrow;
    c->af = ((a ^ b ^ v) >> 4) & 1;
    c->of = (((a ^ b) & (a ^ v)) & sign_of(w)) != 0;
    szp(c, v, w);
    return v;
}
static inline uint32_t logic_f(cpu *c, uint32_t v, int w) {
    c->cf = c->of = c->af = 0;
    szp(c, v, w);
    return v & mask_of(w);
}

enum { ROL, ROR, RCL, RCR, SHL, SHR, SAR };
static inline uint32_t shift_f(cpu *c, int op, uint32_t v, unsigned count, int w) {
    unsigned bits = w * 8;
    count &= 31;
    if (!count) return v;
    if (op >= SHL) {
        uint32_t out;
        if (op == SHL) {
            out = (uint32_t)((uint64_t)v << count) & mask_of(w);
            c->cf = count <= bits ? (v >> (bits - count)) & 1 : 0;
            c->of = ((out & sign_of(w)) != 0) ^ c->cf;
        } else if (op == SHR) {
            out = count < bits ? v >> count : 0;
            c->cf = count <= bits ? (v >> (count - 1)) & 1 : 0;
            c->of = count == 1 ? (v & sign_of(w)) != 0 : 0;
        } else {
            int64_t s = sext(v, w);
            out = (uint32_t)(s >> count) & mask_of(w);
            c->cf = (s >> (count - 1)) & 1;
            c->of = 0;
        }
        c->af = 0;
        szp(c, out, w);
        return out;
    }
    for (unsigned i = 0; i < count; i++) {
        uint32_t top = (v >> (bits - 1)) & 1, low = v & 1;
        switch (op) {
        case ROL: v = ((v << 1) | top) & mask_of(w); c->cf = top; break;
        case ROR: v = (v >> 1) | (low << (bits - 1)); c->cf = low; break;
        case RCL: v = ((v << 1) | c->cf) & mask_of(w); c->cf = top; break;
        default:  v = (v >> 1) | ((uint32_t)c->cf << (bits - 1)); c->cf = low; break;
        }
    }
    if (op == ROL || op == RCL) c->of = ((v >> (bits - 1)) & 1) ^ c->cf;
    else c->of = ((v >> (bits - 1)) ^ (v >> (bits - 2))) & 1;
    return v;
}

static inline uint32_t flags_get(const cpu *c) {
    return 2u | c->system_flags | c->cf | c->pf << 2 | c->af << 4 | c->zf << 6 | c->sf << 7 |
           c->tf << 8 | c->intf << 9 | c->df << 10 | c->of << 11;
}
static inline void flags_set(cpu *c, uint32_t f) {
    c->cf = f & 1; c->pf = (f >> 2) & 1; c->af = (f >> 4) & 1; c->zf = (f >> 6) & 1;
    c->sf = (f >> 7) & 1; c->tf = (f >> 8) & 1; c->intf = (f >> 9) & 1;
    c->df = (f >> 10) & 1; c->of = (f >> 11) & 1;
    c->system_flags = f & 0x7000;
}

/* One-operand MUL/IMUL/DIV/IDIV on AL, AX or EAX. */
static inline void mul_f(cpu *c, uint32_t src, int w, int is_signed) {
    uint32_t a = reg_get(c, AX, w);
    uint64_t p = is_signed ? (uint64_t)((int64_t)sext(a, w) * sext(src, w)) : (uint64_t)a * src;
    uint32_t lo = (uint32_t)p & mask_of(w), hi = (uint32_t)(p >> (w * 8)) & mask_of(w);
    if (w == 1) reg_set(c, AX, 2, (uint32_t)p);
    else { reg_set(c, AX, w, lo); reg_set(c, DX, w, hi); }
    if (is_signed) c->cf = c->of = (int64_t)p != sext(lo, w);
    else c->cf = c->of = hi != 0;
}
static inline int div_f(cpu *c, uint32_t src, int w, int is_signed) {
    uint64_t n = w == 1 ? reg_get(c, AX, 2)
                        : ((uint64_t)reg_get(c, DX, w) << (w * 8)) | reg_get(c, AX, w);
    uint64_t q, r;
    if (!src) return 0;
    if (is_signed) {
        int64_t sn = w == 1 ? (int16_t)n : w == 2 ? (int32_t)n : (int64_t)n;
        int64_t sd = sext(src, w);
        if (sd == -1 && sn == INT64_MIN) return 0;
        int64_t sq = sn / sd;
        if (sq != sext((uint32_t)sq, w)) return 0;
        q = (uint64_t)sq; r = (uint64_t)(sn % sd);
    } else {
        q = n / src; r = n % src;
        if (q > mask_of(w)) return 0;
    }
    if (w == 1) reg_set(c, AX, 2, (uint32_t)((q & 0xff) | (r & 0xff) << 8));
    else { reg_set(c, AX, w, (uint32_t)q); reg_set(c, DX, w, (uint32_t)r); }
    return 1;
}
static inline void daa_f(cpu *c) {
    uint8_t al = (uint8_t)c->r[AX], old = al;
    uint8_t carry = c->cf, cf = 0;
    if ((al & 15) > 9 || c->af) { al += 6; c->af = 1; } else c->af = 0;
    if (old > 0x99 || carry) { al += 0x60; cf = 1; }
    c->cf = cf;
    reg_set(c, AX, 1, al);
    szp(c, al, 1);
}
#endif
