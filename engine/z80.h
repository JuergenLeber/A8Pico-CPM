/*
 * z80.h — compact instruction-level Z80 core (no RP2040 dependencies)
 *
 * Documented and undocumented opcodes and flags (incl. WZ/MEMPTR). Interrupts are
 * not delivered; IFF/IM are only stored. T-states are counted per instruction.
 *
 * The host provides z80_in/z80_out. They may set z->stop to end z80_run after the
 * current instruction (e.g. a BIOS call waiting for a key).
 */
#ifndef Z80_H
#define Z80_H
#include <stdint.h>

typedef struct z80 {
    /* Little-endian pairs, so that opcode register number i is byte i^1.
     * A and F are stored swapped for this: r8[6] = A, r8[7] = F. */
    union {
        uint16_t w[4];
        uint8_t  r8[8];
        struct { uint16_t bc, de, hl; uint8_t a, f; };
        struct { uint8_t c, b, e, d, l, h; };
    };
    uint16_t pc, sp, ix, iy, wz;
    uint16_t bc2, de2, hl2;
    uint8_t  a2, f2;
    uint8_t  i, r, r7;          /* r counts freely, bit 7 of R lives in r7 */
    uint8_t  iff1, iff2, im;
    uint8_t  halted;            /* set by HALT, cleared by the host */
    uint8_t  stop;              /* set by the host, cleared by z80_run */
    uint8_t *mem;               /* 64 KB */
} z80_t;

void     z80_init(z80_t *z, uint8_t *mem);      /* reset state; also builds the flag table */
/* Runs until at least 'budget' T-states have passed, HALT or z->stop.
 * Returns the T-states used. */
uint32_t z80_run(z80_t *z, uint32_t budget);

uint8_t  z80_in(z80_t *z, uint16_t port);
void     z80_out(z80_t *z, uint16_t port, uint8_t val);

#endif
