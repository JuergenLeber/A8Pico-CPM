/*
 * z80.c — compact instruction-level Z80 core, see z80.h
 *
 * Opcodes are decoded in groups (x/y/z fields) rather than 256 separate cases:
 * the code runs XIP from flash, so small code means fewer cache misses.
 */
#include "z80.h"

enum { CF = 1, NF = 2, PF = 4, XF = 8, HF = 16, YF = 32, ZF = 64, SF = 128 };
#define XY (XF | YF)

static uint8_t szp[256];        /* S, Z, Y, X and parity of a byte */

#define INL static inline __attribute__((always_inline))
#define R(i) (z->r8[(i) ^ 1])

INL uint8_t rd(z80_t *z, uint16_t a) { return z->mem[a]; }
INL void wr(z80_t *z, uint16_t a, uint8_t v) { z->mem[a] = v; }
INL uint8_t fetch(z80_t *z) { return z->mem[z->pc++]; }

INL uint32_t rd16(z80_t *z, uint16_t a)
{
    return rd(z, a) | (uint32_t)rd(z, (uint16_t)(a + 1)) << 8;
}
INL void wr16(z80_t *z, uint16_t a, uint32_t v)
{
    wr(z, a, (uint8_t)v);
    wr(z, (uint16_t)(a + 1), (uint8_t)(v >> 8));
}
INL uint32_t fetch16(z80_t *z)
{
    uint32_t v = rd16(z, z->pc);
    z->pc += 2;
    return v;
}
INL void push(z80_t *z, uint32_t v) { z->sp -= 2; wr16(z, z->sp, v); }
INL uint32_t pop(z80_t *z) { uint32_t v = rd16(z, z->sp); z->sp += 2; return v; }

/* register pair 0..3 = BC, DE, HL, SP */
INL uint16_t *rp(z80_t *z, uint32_t p) { return p == 3 ? &z->sp : &z->w[p]; }

/* condition 0..7 = NZ, Z, NC, C, PO, PE, P, M */
INL int cond(z80_t *z, uint32_t cc)
{
    static const uint8_t mask[4] = { ZF, CF, PF, SF };
    return ((z->f & mask[cc >> 1]) != 0) == (cc & 1);
}

static void alu(z80_t *z, uint32_t op, uint32_t v)
{
    uint32_t a = z->a, r, f, c = 0;
    switch (op) {
    case 1: c = z->f & CF;                      /* ADC */
            /* fall through */
    case 0:                                     /* ADD */
        r = a + v + c;
        f = (r & (SF | XY)) | ((a ^ v ^ r) & HF) | (((a ^ r) & (v ^ r) & 0x80) >> 5) | (r >> 8);
        break;
    case 3: c = z->f & CF;                      /* SBC */
            /* fall through */
    case 2:                                     /* SUB */
    case 7:                                     /* CP: X/Y come from the operand */
        r = a - v - c;
        f = (r & SF) | ((op == 7 ? v : r) & XY) | ((a ^ v ^ r) & HF)
          | (((a ^ v) & (a ^ r) & 0x80) >> 5) | ((r >> 8) & CF) | NF;
        if (op == 7) {
            z->f = (uint8_t)(f | ((r & 0xFF) ? 0 : ZF));
            return;
        }
        break;
    case 4: a &= v; z->a = (uint8_t)a; z->f = szp[a] | HF; return;
    case 5: a ^= v; z->a = (uint8_t)a; z->f = szp[a]; return;
    default: a |= v; z->a = (uint8_t)a; z->f = szp[a]; return;
    }
    z->a = (uint8_t)r;
    z->f = (uint8_t)(f | ((r & 0xFF) ? 0 : ZF));
}

INL uint8_t inc8(z80_t *z, uint8_t v)
{
    v++;
    z->f = (uint8_t)((z->f & CF) | (v & (SF | XY)) | (v ? 0 : ZF)
                   | ((v & 15) ? 0 : HF) | (v == 0x80 ? PF : 0));
    return v;
}
INL uint8_t dec8(z80_t *z, uint8_t v)
{
    v--;
    z->f = (uint8_t)((z->f & CF) | NF | (v & (SF | XY)) | (v ? 0 : ZF)
                   | ((v & 15) == 15 ? HF : 0) | (v == 0x7F ? PF : 0));
    return v;
}

/* RLC RRC RL RR SLA SRA SLL SRL */
static uint32_t rot(z80_t *z, uint32_t y, uint32_t v)
{
    uint32_t c = (y & 1) ? v & 1 : v >> 7;
    switch (y) {
    case 0: v = v << 1 | c; break;
    case 1: v = v >> 1 | c << 7; break;
    case 2: v = v << 1 | (z->f & CF); break;
    case 3: v = v >> 1 | (uint32_t)(z->f & CF) << 7; break;
    case 4: v = v << 1; break;
    case 5: v = v >> 1 | (v & 0x80); break;
    case 6: v = v << 1 | 1; break;
    default: v = v >> 1; break;
    }
    v &= 0xFF;
    z->f = (uint8_t)(szp[v] | c);
    return v;
}

/* CB-prefixed operation on a value; xy = source of the X/Y flags for BIT.
 * Returns the result, or -1 for BIT (nothing to write back). */
static int cb_op(z80_t *z, uint32_t op, uint32_t v, uint32_t xy)
{
    uint32_t y = (op >> 3) & 7, m = 1u << y;
    switch (op >> 6) {
    case 0: return (int)rot(z, y, v);
    case 1:
        v &= m;
        z->f = (uint8_t)((z->f & CF) | HF | (v ? (v & SF) : (ZF | PF)) | (xy & XY));
        return -1;
    case 2: return (int)(v & ~m);
    default: return (int)(v | m);
    }
}

static uint32_t exec_cb(z80_t *z)
{
    uint32_t op = fetch(z), i = op & 7;
    int v;
    z->r++;
    if (i == 6) {
        v = cb_op(z, op, rd(z, z->hl), z->wz >> 8);
        if (v < 0) return 12;
        wr(z, z->hl, (uint8_t)v);
        return 15;
    }
    v = R(i);
    v = cb_op(z, op, (uint32_t)v, (uint32_t)v);
    if (v >= 0) R(i) = (uint8_t)v;
    return 8;
}

/* DD CB d op / FD CB d op; the 4 T-states of the prefix are counted by the caller */
static uint32_t exec_idx_cb(z80_t *z, uint16_t base)
{
    uint16_t ea = (uint16_t)(base + (int8_t)fetch(z));
    uint32_t op = fetch(z), i = op & 7;
    int v;
    z->wz = ea;
    v = cb_op(z, op, rd(z, ea), ea >> 8);
    if (v < 0) return 16;
    wr(z, ea, (uint8_t)v);
    if (i != 6) R(i) = (uint8_t)v;              /* undocumented copy */
    return 19;
}

/* LDI/CPI/INI/OUTI and their D/R variants */
static uint32_t exec_block(z80_t *z, uint32_t op)
{
    int step = (op & 8) ? -1 : 1, again;
    uint32_t v, k;

    switch (op & 3) {
    case 0:
        v = rd(z, z->hl);
        wr(z, z->de, (uint8_t)v);
        z->hl += step; z->de += step; z->bc--;
        k = v + z->a;
        z->f = (uint8_t)((z->f & (SF | ZF | CF)) | (k & XF) | ((k & 2) << 4) | (z->bc ? PF : 0));
        again = z->bc != 0;
        break;
    case 1: {
        uint32_t r, h;
        v = rd(z, z->hl);
        r = (z->a - v) & 0xFF;
        h = (z->a ^ v ^ r) & HF;
        z->hl += step; z->bc--; z->wz += step;
        k = r - (h >> 4);
        z->f = (uint8_t)((z->f & CF) | NF | (r & SF) | (r ? 0 : ZF) | h
                       | (k & XF) | ((k & 2) << 4) | (z->bc ? PF : 0));
        again = z->bc != 0 && r != 0;
        break;
    }
    default:
        if ((op & 3) == 2) {
            v = z80_in(z, z->bc);
            z->wz = (uint16_t)(z->bc + step);
            z->b--;
            wr(z, z->hl, (uint8_t)v);
            z->hl += step;
            k = v + ((z->c + step) & 0xFF);
        } else {
            v = rd(z, z->hl);
            z->b--;
            z80_out(z, z->bc, (uint8_t)v);
            z->wz = (uint16_t)(z->bc + step);
            z->hl += step;
            k = v + z->l;
        }
        z->f = (uint8_t)((szp[z->b] & ~PF) | ((v >> 6) & NF) | (k > 255 ? HF | CF : 0)
                       | (szp[(k & 7) ^ z->b] & PF));
        again = z->b != 0;
        break;
    }
    if ((op & 0x10) && again) {
        z->pc -= 2;
        z->wz = (uint16_t)(z->pc + 1);
        return 21;
    }
    return 16;
}

static uint32_t exec_ed(z80_t *z)
{
    uint32_t op = fetch(z), y = (op >> 3) & 7, v, r, hl;
    uint16_t *p;
    z->r++;
    if ((op & 0xE4) == 0xA0)
        return exec_block(z, op);
    if ((op & 0xC0) != 0x40)
        return 8;                               /* undefined: NOP */

    switch (op & 7) {
    case 0:                                     /* IN r,(C) */
        v = z80_in(z, z->bc);
        z->wz = z->bc + 1;
        if (y != 6) R(y) = (uint8_t)v;
        z->f = (z->f & CF) | szp[v];
        return 12;
    case 1:                                     /* OUT (C),r */
        z80_out(z, z->bc, y == 6 ? 0 : R(y));
        z->wz = z->bc + 1;
        return 12;
    case 2:                                     /* SBC/ADC HL,rr */
        hl = z->hl;
        v = *rp(z, y >> 1);
        if (y & 1) {
            r = hl + v + (z->f & CF);
            z->f = (uint8_t)(((hl ^ r) & (v ^ r) & 0x8000) >> 13);
        } else {
            r = hl - v - (z->f & CF);
            z->f = (uint8_t)((((hl ^ v) & (hl ^ r) & 0x8000) >> 13) | NF);
        }
        z->f |= (uint8_t)(((r >> 8) & (SF | XY)) | (((hl ^ v ^ r) >> 8) & HF)
                        | ((r >> 16) & CF) | ((r & 0xFFFF) ? 0 : ZF));
        z->wz = (uint16_t)(hl + 1);
        z->hl = (uint16_t)r;
        return 15;
    case 3:                                     /* LD (nn),rr / LD rr,(nn) */
        v = fetch16(z);
        z->wz = (uint16_t)(v + 1);
        p = rp(z, y >> 1);
        if (y & 1) *p = (uint16_t)rd16(z, (uint16_t)v);
        else wr16(z, (uint16_t)v, *p);
        return 20;
    case 4:                                     /* NEG */
        v = z->a;
        z->a = 0;
        alu(z, 2, v);
        return 8;
    case 5:                                     /* RETN/RETI */
        z->iff1 = z->iff2;
        z->pc = z->wz = (uint16_t)pop(z);
        return 14;
    case 6:
        z->im = (y & 3) ? (y & 3) - 1 : 0;
        return 8;
    default:
        switch (y) {
        case 0: z->i = z->a; return 9;
        case 1: z->r = z->a; z->r7 = z->a & 0x80; return 9;
        case 2:
        case 3:
            z->a = y == 2 ? z->i : (uint8_t)((z->r & 0x7F) | z->r7);
            z->f = (uint8_t)((z->f & CF) | (szp[z->a] & ~PF) | (z->iff2 ? PF : 0));
            return 9;
        case 4:                                 /* RRD */
        case 5:                                 /* RLD */
            v = rd(z, z->hl);
            if (y == 4) {
                wr(z, z->hl, (uint8_t)(z->a << 4 | v >> 4));
                z->a = (uint8_t)((z->a & 0xF0) | (v & 15));
            } else {
                wr(z, z->hl, (uint8_t)(v << 4 | (z->a & 15)));
                z->a = (uint8_t)((z->a & 0xF0) | v >> 4);
            }
            z->f = (z->f & CF) | szp[z->a];
            z->wz = z->hl + 1;
            return 18;
        default: return 8;
        }
    }
}

/* T-states; conditional jumps/calls/returns: not taken. CB/ED are counted by their
 * handlers, DD/FD = 4 for the prefix itself. */
static const uint8_t tstates[256] = {
     4,10, 7, 6, 4, 4, 7, 4, 4,11, 7, 6, 4, 4, 7, 4,
     8,10, 7, 6, 4, 4, 7, 4,12,11, 7, 6, 4, 4, 7, 4,
     7,10,16, 6, 4, 4, 7, 4, 7,11,16, 6, 4, 4, 7, 4,
     7,10,13, 6,11,11,10, 4, 7,11,13, 6, 4, 4, 7, 4,
     4, 4, 4, 4, 4, 4, 7, 4, 4, 4, 4, 4, 4, 4, 7, 4,
     4, 4, 4, 4, 4, 4, 7, 4, 4, 4, 4, 4, 4, 4, 7, 4,
     4, 4, 4, 4, 4, 4, 7, 4, 4, 4, 4, 4, 4, 4, 7, 4,
     7, 7, 7, 7, 7, 7, 4, 7, 4, 4, 4, 4, 4, 4, 7, 4,
     4, 4, 4, 4, 4, 4, 7, 4, 4, 4, 4, 4, 4, 4, 7, 4,
     4, 4, 4, 4, 4, 4, 7, 4, 4, 4, 4, 4, 4, 4, 7, 4,
     4, 4, 4, 4, 4, 4, 7, 4, 4, 4, 4, 4, 4, 4, 7, 4,
     4, 4, 4, 4, 4, 4, 7, 4, 4, 4, 4, 4, 4, 4, 7, 4,
     5,10,10,10,10,11, 7,11, 5,10,10, 0,10,17, 7,11,
     5,10,10,11,10,11, 7,11, 5, 4,10,11,10, 4, 7,11,
     5,10,10,19,10,11, 7,11, 5, 4,10, 4,10, 0, 7,11,
     5,10,10, 4,10,11, 7,11, 5, 6,10, 4,10, 4, 7,11,
};

/* does this opcode access (HL), i.e. (IX+d) with a prefix? */
INL int uses_mem(uint32_t op)
{
    if (op >= 0x40 && op < 0xC0)
        return op != 0x76 && ((op & 7) == 6 || (op & 0xF8) == 0x70);
    return op >= 0x34 && op <= 0x36;
}

uint32_t z80_run(z80_t *z, uint32_t budget)
{
    uint32_t t = 0;

    z->stop = 0;
    while (t < budget && !z->halted && !z->stop) {
        uint32_t op = fetch(z), v, r;
        uint16_t ea = z->hl;
        uint16_t *idx = 0;                      /* IX/IY currently swapped with HL */
        z->r++;
decode:
        t += tstates[op];
        switch (op) {
        /* ------------------------------------------------ 00-3F */
        case 0x00: break;
        case 0x08:
            v = z->a; z->a = z->a2; z->a2 = (uint8_t)v;
            v = z->f; z->f = z->f2; z->f2 = (uint8_t)v;
            break;
        case 0x10:
            v = fetch(z);
            if (--z->b) goto jr;
            break;
        case 0x20: case 0x28: case 0x30: case 0x38:
            v = fetch(z);
            if (!cond(z, (op >> 3) & 3)) break;
jr:         t += 5;
            z->pc = z->wz = (uint16_t)(z->pc + (int8_t)v);
            break;
        case 0x18:
            v = fetch(z);
            z->pc = z->wz = (uint16_t)(z->pc + (int8_t)v);
            break;
        case 0x01: case 0x11: case 0x21: case 0x31:
            v = fetch16(z);
            *rp(z, op >> 4) = (uint16_t)v;
            break;
        case 0x09: case 0x19: case 0x29: case 0x39:
            v = *rp(z, op >> 4);
            r = z->hl + v;
            z->f = (uint8_t)((z->f & (SF | ZF | PF)) | ((r >> 8) & XY)
                           | (((z->hl ^ v ^ r) >> 8) & HF) | (r >> 16));
            z->wz = z->hl + 1;
            z->hl = (uint16_t)r;
            break;
        case 0x02: case 0x12:
            v = z->w[op >> 4];
            goto sta;
        case 0x32:
            v = fetch16(z);
sta:        wr(z, (uint16_t)v, z->a);
            z->wz = (uint16_t)(((v + 1) & 0xFF) | (uint32_t)z->a << 8);
            break;
        case 0x0A: case 0x1A:
            v = z->w[op >> 4];
            goto lda;
        case 0x3A:
            v = fetch16(z);
lda:        z->a = rd(z, (uint16_t)v);
            z->wz = (uint16_t)(v + 1);
            break;
        case 0x22:
            v = fetch16(z);
            wr16(z, (uint16_t)v, z->hl);
            z->wz = (uint16_t)(v + 1);
            break;
        case 0x2A:
            v = fetch16(z);
            z->hl = (uint16_t)rd16(z, (uint16_t)v);
            z->wz = (uint16_t)(v + 1);
            break;
        case 0x03: case 0x13: case 0x23: case 0x33: ++*rp(z, op >> 4); break;
        case 0x0B: case 0x1B: case 0x2B: case 0x3B: --*rp(z, op >> 4); break;
        case 0x04: case 0x0C: case 0x14: case 0x1C: case 0x24: case 0x2C: case 0x3C:
            R(op >> 3) = inc8(z, R(op >> 3));
            break;
        case 0x05: case 0x0D: case 0x15: case 0x1D: case 0x25: case 0x2D: case 0x3D:
            R(op >> 3) = dec8(z, R(op >> 3));
            break;
        case 0x34: wr(z, ea, inc8(z, rd(z, ea))); break;
        case 0x35: wr(z, ea, dec8(z, rd(z, ea))); break;
        case 0x06: case 0x0E: case 0x16: case 0x1E: case 0x26: case 0x2E: case 0x3E:
            R(op >> 3) = fetch(z);
            break;
        case 0x36: wr(z, ea, fetch(z)); break;
        case 0x07:                              /* RLCA */
            v = z->a; r = v << 1 | v >> 7; v >>= 7;
            goto rota;
        case 0x0F:                              /* RRCA */
            v = z->a; r = v >> 1 | v << 7; v &= 1;
            goto rota;
        case 0x17:                              /* RLA */
            v = z->a; r = v << 1 | (z->f & CF); v >>= 7;
            goto rota;
        case 0x1F:                              /* RRA */
            v = z->a; r = v >> 1 | (uint32_t)(z->f & CF) << 7; v &= 1;
rota:       z->a = (uint8_t)r;
            z->f = (uint8_t)((z->f & (SF | ZF | PF)) | (r & XY) | v);
            break;
        case 0x27:                              /* DAA */
            v = 0; r = z->f & CF;
            if ((z->f & HF) || (z->a & 15) > 9) v = 6;
            if (r || z->a > 0x99) { v |= 0x60; r = 1; }
            v = (z->f & NF) ? z->a - v : z->a + v;
            z->f = (uint8_t)(szp[v & 0xFF] | (z->f & NF) | r | ((z->a ^ v) & HF));
            z->a = (uint8_t)v;
            break;
        case 0x2F:
            z->a = (uint8_t)~z->a;
            z->f = (uint8_t)((z->f & (SF | ZF | PF | CF)) | HF | NF | (z->a & XY));
            break;
        case 0x37:
            z->f = (uint8_t)((z->f & (SF | ZF | PF)) | (z->a & XY) | CF);
            break;
        case 0x3F:
            v = z->f & CF;
            z->f = (uint8_t)((z->f & (SF | ZF | PF)) | (z->a & XY) | (v ? HF : CF));
            break;

        /* ------------------------------------------------ 40-BF */
        case 0x76: z->halted = 1; break;
        case 0x40 ... 0x75: case 0x77 ... 0x7F:
            v = (op & 7) == 6 ? rd(z, ea) : R(op & 7);
            op = (op >> 3) & 7;
            if (op == 6) wr(z, ea, (uint8_t)v);
            else R(op) = (uint8_t)v;
            break;
        case 0x80 ... 0xBF:
            alu(z, (op >> 3) & 7, (op & 7) == 6 ? rd(z, ea) : R(op & 7));
            break;

        /* ------------------------------------------------ C0-FF */
        case 0xC0: case 0xC8: case 0xD0: case 0xD8: case 0xE0: case 0xE8: case 0xF0: case 0xF8:
            if (!cond(z, (op >> 3) & 7)) break;
            t += 6;
            /* fall through */
        case 0xC9:
            z->pc = z->wz = (uint16_t)pop(z);
            break;
        case 0xC1: case 0xD1: case 0xE1:
            z->w[(op >> 4) & 3] = (uint16_t)pop(z);
            break;
        case 0xF1: v = pop(z); z->f = (uint8_t)v; z->a = (uint8_t)(v >> 8); break;
        case 0xC5: case 0xD5: case 0xE5: push(z, z->w[(op >> 4) & 3]); break;
        case 0xF5: push(z, z->f | (uint32_t)z->a << 8); break;
        case 0xC2: case 0xCA: case 0xD2: case 0xDA: case 0xE2: case 0xEA: case 0xF2: case 0xFA:
            z->wz = (uint16_t)fetch16(z);
            if (cond(z, (op >> 3) & 7)) z->pc = z->wz;
            break;
        case 0xC3: z->pc = z->wz = (uint16_t)fetch16(z); break;
        case 0xC4: case 0xCC: case 0xD4: case 0xDC: case 0xE4: case 0xEC: case 0xF4: case 0xFC:
            z->wz = (uint16_t)fetch16(z);
            if (!cond(z, (op >> 3) & 7)) break;
            t += 7;
            push(z, z->pc);
            z->pc = z->wz;
            break;
        case 0xCD:
            z->wz = (uint16_t)fetch16(z);
            push(z, z->pc);
            z->pc = z->wz;
            break;
        case 0xC6: case 0xCE: case 0xD6: case 0xDE: case 0xE6: case 0xEE: case 0xF6: case 0xFE:
            alu(z, (op >> 3) & 7, fetch(z));
            break;
        case 0xC7: case 0xCF: case 0xD7: case 0xDF: case 0xE7: case 0xEF: case 0xF7: case 0xFF:
            push(z, z->pc);
            z->pc = z->wz = op & 0x38;
            break;
        case 0xD3:
            v = fetch(z) | (uint32_t)z->a << 8;
            z->wz = (uint16_t)(((v + 1) & 0xFF) | (v & 0xFF00));
            z80_out(z, (uint16_t)v, z->a);
            break;
        case 0xDB:
            v = fetch(z) | (uint32_t)z->a << 8;
            z->wz = (uint16_t)(v + 1);
            z->a = z80_in(z, (uint16_t)v);
            break;
        case 0xD9:
            v = z->bc; z->bc = z->bc2; z->bc2 = (uint16_t)v;
            v = z->de; z->de = z->de2; z->de2 = (uint16_t)v;
            v = z->hl; z->hl = z->hl2; z->hl2 = (uint16_t)v;
            break;
        case 0xE3:
            v = rd16(z, z->sp);
            wr16(z, z->sp, z->hl);
            z->hl = z->wz = (uint16_t)v;
            break;
        case 0xE9: z->pc = z->hl; break;
        case 0xEB: v = z->de; z->de = z->hl; z->hl = (uint16_t)v; break;
        case 0xF3: z->iff1 = z->iff2 = 0; break;
        case 0xFB: z->iff1 = z->iff2 = 1; break;
        case 0xF9: z->sp = z->hl; break;

        /* ------------------------------------------------ prefixes */
        case 0xCB: t += exec_cb(z); break;
        case 0xED: t += exec_ed(z); break;
        case 0xDD: case 0xFD: {
            uint16_t *p = op == 0xDD ? &z->ix : &z->iy;
            op = fetch(z);
            if (op == 0xCB) {                   /* no R increment for d and op */
                z->r++;
                t += exec_idx_cb(z, *p);
                break;
            }
            z->r++;
            if (uses_mem(op)) {
                ea = z->wz = (uint16_t)(*p + (int8_t)fetch(z));
                t += op == 0x36 ? 5 : 8;
            } else if (op != 0xDD && op != 0xFD && op != 0xED && op != 0xEB && op != 0xD9) {
                idx = p;
                v = z->hl; z->hl = *p; *p = (uint16_t)v;
            }
            goto decode;
        }
        }
        if (idx) {
            v = z->hl; z->hl = *idx; *idx = (uint16_t)v;
        }
    }
    return t;
}

void z80_init(z80_t *z, uint8_t *mem)
{
    uint8_t *p = (uint8_t *)z;
    for (uint32_t i = 0; i < sizeof *z; i++) p[i] = 0;
    z->mem = mem;
    z->a = z->f = 0xFF;
    z->sp = 0xFFFF;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t x = i ^ i >> 4;
        x ^= x >> 2;
        x ^= x >> 1;
        szp[i] = (uint8_t)((i & (SF | XY)) | (i ? 0 : ZF) | ((x & 1) ? 0 : PF));
    }
}
