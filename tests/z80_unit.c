/*
 * z80_unit.c — host tests for what ZEXDOC/ZEXALL do not check: control flow,
 * stack, exchanges, I/O, block I/O, prefixes, address wrap, HALT/stop, T-states.
 */
#include <stdio.h>
#include <string.h>
#include "z80.h"

static uint8_t mem[0x10000];
static z80_t z;
static int fails, checks;
static uint16_t last_port;
static uint8_t last_val, in_val, stop_on_out;

uint8_t z80_in(z80_t *c, uint16_t port) { (void)c; last_port = port; return in_val; }
void z80_out(z80_t *c, uint16_t port, uint8_t val)
{
    last_port = port; last_val = val;
    if (stop_on_out) c->stop = 1;
}

#define EQ(what, got, want) do { unsigned g_ = (got), w_ = (want); checks++; \
    if (g_ != w_) { fails++; printf("line %d: %s = %X, expected %X\n", __LINE__, what, g_, w_); } } while (0)

/* load code at 0x1000, reset; then set registers and call step() */
#define LOAD(...) do { static const uint8_t c_[] = { __VA_ARGS__ }; \
    memset(mem, 0, sizeof mem); memcpy(mem + 0x1000, c_, sizeof c_); \
    z80_init(&z, mem); z.pc = 0x1000; z.sp = 0x8000; z.f = 0; stop_on_out = 0; } while (0)

static unsigned step(void) { return z80_run(&z, 1); }

int main(void)
{
    /* all 8 conditions, both outcomes: JP, CALL, RET, (JR for the first 4) */
    static const uint8_t flag[4] = { 0x40, 0x01, 0x04, 0x80 };
    for (int cc = 0; cc < 8; cc++)
        for (int set = 0; set < 2; set++) {
            int taken = set == (cc & 1);
            uint8_t f = set ? flag[cc >> 1] : (uint8_t)~flag[cc >> 1];
            LOAD(0, 0x34, 0x12);
            mem[0x1000] = (uint8_t)(0xC2 | cc << 3); z.f = f;
            EQ("jp t", step(), 10); EQ("jp pc", z.pc, taken ? 0x1234 : 0x1003);
            LOAD(0, 0x34, 0x12);
            mem[0x1000] = (uint8_t)(0xC4 | cc << 3); z.f = f;
            EQ("call t", step(), taken ? 17 : 10); EQ("call pc", z.pc, taken ? 0x1234 : 0x1003);
            EQ("call sp", z.sp, taken ? 0x7FFE : 0x8000);
            if (taken) { EQ("ret lo", mem[0x7FFE], 0x03); EQ("ret hi", mem[0x7FFF], 0x10); }
            LOAD(0);
            mem[0x1000] = (uint8_t)(0xC0 | cc << 3); mem[0x8000] = 0x78; mem[0x8001] = 0x56; z.f = f;
            EQ("ret t", step(), taken ? 11 : 5); EQ("ret pc", z.pc, taken ? 0x5678 : 0x1001);
            EQ("ret sp", z.sp, taken ? 0x8002 : 0x8000);
            if (cc < 4) {
                LOAD(0, 0xFE);
                mem[0x1000] = (uint8_t)(0x20 | cc << 3); z.f = f;
                EQ("jr t", step(), taken ? 12 : 7); EQ("jr pc", z.pc, taken ? 0x1000 : 0x1002);
            }
        }
    LOAD(0x18, 0x7F); EQ("jr t", step(), 12); EQ("jr pc", z.pc, 0x1081);
    LOAD(0x10, 0xFE); z.b = 2;
    EQ("djnz t", step(), 13); EQ("djnz pc", z.pc, 0x1000);
    EQ("djnz t", step(), 8); EQ("djnz pc", z.pc, 0x1002);
    LOAD(0x10, 0x00); z.b = 0; step(); EQ("djnz wrap", z.b, 0xFF);
    for (int n = 0; n < 8; n++) {
        LOAD(0); mem[0x1000] = (uint8_t)(0xC7 | n << 3);
        EQ("rst t", step(), 11); EQ("rst pc", z.pc, n * 8); EQ("rst ret", mem[0x7FFE], 1);
    }

    /* stack and exchanges */
    LOAD(0xF5, 0xC1, 0xC5, 0xF1); z.a = 0x12; z.f = 0x34;
    step(); EQ("push af", mem[0x7FFF] << 8 | mem[0x7FFE], 0x1234);
    step(); EQ("pop bc", z.bc, 0x1234);
    z.bc = 0xABCD; step(); step(); EQ("pop af: a", z.a, 0xAB); EQ("pop af: f", z.f, 0xCD);
    LOAD(0xD5, 0xE1); z.de = 0xBEEF; step(); step(); EQ("pop hl", z.hl, 0xBEEF);
    LOAD(0xE3); z.hl = 0x1122; mem[0x8000] = 0x44; mem[0x8001] = 0x33;
    EQ("ex (sp) t", step(), 19); EQ("ex (sp) hl", z.hl, 0x3344); EQ("ex (sp) m", mem[0x8000], 0x22);
    LOAD(0xD9, 0x08, 0xEB); z.bc = 1; z.de = 2; z.hl = 3; z.a = 4; z.f = 5;
    z.bc2 = 11; z.de2 = 12; z.hl2 = 13; z.a2 = 14; z.f2 = 15;
    step(); EQ("exx bc", z.bc, 11); EQ("exx de'", z.de2, 2); EQ("exx hl", z.hl, 13);
    step(); EQ("ex af a", z.a, 14); EQ("ex af f'", z.f2, 5);
    step(); EQ("ex de,hl", z.de, 13); EQ("ex de,hl", z.hl, 12);
    LOAD(0xE9); z.hl = 0x4321; EQ("jp (hl) t", step(), 4); EQ("jp (hl)", z.pc, 0x4321);
    LOAD(0xF9); z.hl = 0x4321; EQ("ld sp,hl t", step(), 6); EQ("ld sp,hl", z.sp, 0x4321);

    /* index prefixes */
    LOAD(0xDD, 0xE9); z.ix = 0x2222; z.hl = 0x1111;
    EQ("jp (ix) t", step(), 8); EQ("jp (ix)", z.pc, 0x2222); EQ("hl kept", z.hl, 0x1111);
    LOAD(0xDD, 0xEB); z.ix = 1; z.hl = 2; z.de = 3;
    step(); EQ("dd eb hl", z.hl, 3); EQ("dd eb ix", z.ix, 1);
    LOAD(0xFD, 0xE5, 0xDD, 0xE1); z.iy = 0x7788;
    EQ("push iy t", step(), 15); EQ("pop ix t", step(), 14); EQ("pop ix", z.ix, 0x7788);
    LOAD(0xDD, 0xE3); z.ix = 0x1122; mem[0x8000] = 0x44; mem[0x8001] = 0x33;
    EQ("ex (sp),ix t", step(), 23); EQ("ex (sp),ix", z.ix, 0x3344);
    LOAD(0xDD, 0xF9); z.ix = 0x5000; EQ("ld sp,ix t", step(), 10); EQ("ld sp,ix", z.sp, 0x5000);
    LOAD(0xDD, 0x66, 0xFF); z.ix = 0x3000; z.hl = 0; mem[0x2FFF] = 0x99;
    EQ("ld h,(ix-1) t", step(), 19); EQ("ld h,(ix-1)", z.hl, 0x9900); EQ("ix kept", z.ix, 0x3000);
    LOAD(0xFD, 0x36, 0x02, 0x5A); z.iy = 0x3000;
    EQ("ld (iy+2),n t", step(), 19); EQ("ld (iy+2),n", mem[0x3002], 0x5A);
    LOAD(0xDD, 0x34, 0x01); z.ix = 0x3000; EQ("inc (ix+1) t", step(), 23); EQ("inc (ix+1)", mem[0x3001], 1);
    LOAD(0xDD, 0xCB, 0x01, 0xC6); z.ix = 0x3000;
    EQ("set 0,(ix+1) t", step(), 23); EQ("set 0,(ix+1)", mem[0x3001], 1);
    LOAD(0xDD, 0xCB, 0x01, 0x46); z.ix = 0x3000; EQ("bit 0,(ix+1) t", step(), 20);
    LOAD(0xDD, 0xFD, 0x21, 0x34, 0x12); EQ("dd fd t", step(), 18); EQ("dd fd: iy", z.iy, 0x1234); EQ("dd fd: ix", z.ix, 0);

    /* I/O */
    LOAD(0xD3, 0x10, 0xDB, 0x20); z.a = 0x55; in_val = 0xAA;
    EQ("out t", step(), 11); EQ("out port", last_port, 0x5510); EQ("out val", last_val, 0x55);
    EQ("in t", step(), 11); EQ("in port", last_port, 0x5520); EQ("in a", z.a, 0xAA);
    LOAD(0xED, 0x48, 0xED, 0x51); z.bc = 0x1234; z.de = 0x7700; z.f = 1; in_val = 0;
    EQ("in c,(c) t", step(), 12); EQ("in c,(c)", z.bc, 0x1200); EQ("in flags", z.f, 0x45);
    step(); EQ("out (c),d", last_val, 0x77); EQ("out (c) port", last_port, 0x1200);
    LOAD(0xED, 0xB3); z.bc = 0x0210; z.hl = 0x3000; mem[0x3000] = 1; mem[0x3001] = 2;
    EQ("otir t", step(), 21); EQ("otir val", last_val, 1); EQ("otir port", last_port, 0x0110);
    EQ("otir t", step(), 16); EQ("otir val", last_val, 2); EQ("otir pc", z.pc, 0x1002); EQ("otir hl", z.hl, 0x3002);
    LOAD(0xED, 0xB2); z.bc = 0x0210; z.hl = 0x3000; in_val = 0x42;
    z80_run(&z, 37); EQ("inir", mem[0x3001], 0x42); EQ("inir b", z.b, 0); EQ("inir hl", z.hl, 0x3002);

    /* block copy as a whole, address wrap, interrupt state */
    LOAD(0xED, 0xB0); z.hl = 0x2000; z.de = 0x3000; z.bc = 3; memcpy(mem + 0x2000, "abc", 3);
    EQ("ldir t", z80_run(&z, 58), 58); EQ("ldir", memcmp(mem + 0x3000, "abc", 3), 0); EQ("ldir pc", z.pc, 0x1002);
    LOAD(0); z.pc = 0xFFFF; mem[0xFFFF] = 0xC3; mem[0] = 0x00; mem[1] = 0x20; step(); EQ("pc wrap", z.pc, 0x2000);
    LOAD(0x22, 0xFF, 0xFF); z.hl = 0x1234; step(); EQ("ld wrap lo", mem[0xFFFF], 0x34); EQ("ld wrap hi", mem[0], 0x12);
    LOAD(0xC5); z.sp = 1; z.bc = 0x1234; step(); EQ("sp wrap", z.sp, 0xFFFF); EQ("sp wrap lo", mem[0xFFFF], 0x34);
    LOAD(0xFB, 0xED, 0x57, 0xF3, 0xED, 0x5E); z.i = 0x80; step(); step();
    EQ("ld a,i", z.a, 0x80); EQ("ld a,i flags", z.f, 0x84); step(); EQ("di", z.iff2, 0); step(); EQ("im 2", z.im, 2);
    LOAD(0xED, 0x4F, 0xED, 0x5F); z.a = 0x80; step(); step(); EQ("ld a,r", z.a, 0x82);

    /* HALT and stop */
    LOAD(0x76, 0x3C); z.a = 0;
    EQ("halt t", z80_run(&z, 100), 4); EQ("halted", z.halted, 1); EQ("halted run", z80_run(&z, 100), 0);
    z.halted = 0; z80_run(&z, 1); EQ("after halt", z.a, 1);
    LOAD(0xD3, 0x00, 0x3C, 0x3C); z.a = 0; stop_on_out = 1;
    EQ("stop t", z80_run(&z, 100), 11); EQ("stop pc", z.pc, 0x1002);
    z80_run(&z, 8); EQ("resumed", z.a, 2);

    printf("z80_unit: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
