/*
 * cpm.c — A8R1 engine: Z80 with a minimal BIOS and a 40x24 terminal
 *
 * Commands from the Atari client ($D5EF):
 *   $31 RESET  cold start; always replies with a screen (status 2)
 *   $30 RUN    one time slice. args[0] = ASCII key, args[1] = key sequence number
 *              (a key is new if the number differs from the last one)
 * Return: 2 = new screen in the 8 KB page (960 bytes ANTIC mode 2 codes),
 *         0 = screen unchanged. The firmware changes banks only on status 2; the client
 *         then has to select the new bank ($D501) by writing to $D500+bank.
 *
 * Z80 side: JP table at BIOS like CP/M 2.2; every target is OUT (function),A / RET
 * and z80_out() does the work. For now a built-in echo program runs at 0100h.
 */
#include "a8mpe_abi.h"
#include "z80.h"

#define ST_SAME     0x00
#define ST_OK       0x02
#define ST_UNKNOWN  0x88
#define ST_NOPAGE   0x89

#define CMD_RUN     0x30
#define CMD_RESET   0x31

#define SLICE_US    12000       /* leaves room in an NTSC frame (16.7 ms) */
#define SLICE_T     500000      /* upper limit in case the timer does not run */
#define CHUNK_T     4000        /* T-states between two looks at the timer */

#define BIOS        0xFE00
#define BIOS_STUBS  (BIOS + 0x40)
#define BIOS_FUNCS  17
enum { F_BOOT, F_WBOOT, F_CONST, F_CONIN, F_CONOUT, F_BENCH = 0x40 };

#define COLS 40
#define ROWS 24

static z80_t    g_z;
static uint8_t  g_scr[ROWS * COLS];         /* ASCII */
static uint8_t  g_cx, g_cy, g_dirty;
static uint8_t  g_keys[32], g_kin, g_kout, g_kseq;
static uint8_t  g_wait;                     /* CONIN without a key: end the slice */
static uint8_t  g_bench;                    /* 1 = start requested, 2 = report requested */
static uint32_t g_bt, g_bus, g_bstart;      /* T-states, microseconds in slices, start */

static uint32_t now_us(void)
{
    return *(volatile uint32_t *)0x40054028;    /* TIMERAWL */
}

/* no compiler runtime is linked, and the SIO divider belongs to the firmware */
static uint32_t udiv(uint32_t n, uint32_t d)
{
    uint32_t q = 0, r = 0;
    if (!d) return 0;
    for (int i = 31; i >= 0; i--) {
        r = r << 1 | ((n >> i) & 1);
        if (r >= d) { r -= d; q |= 1u << i; }
    }
    return q;
}

/* ---------------------------------------------------------------- terminal */
static void scr_clear(void)
{
    for (uint32_t i = 0; i < sizeof g_scr; i++) g_scr[i] = ' ';
    g_cx = g_cy = 0;
}

static void line_feed(void)
{
    if (g_cy < ROWS - 1) { g_cy++; return; }
    for (uint32_t i = 0; i < (ROWS - 1) * COLS; i++) g_scr[i] = g_scr[i + COLS];
    for (uint32_t i = (ROWS - 1) * COLS; i < ROWS * COLS; i++) g_scr[i] = ' ';
}

static void con_out(uint32_t c)
{
    c &= 0x7F;
    g_dirty = 1;
    switch (c) {
    case 0x08: if (g_cx) g_cx--; return;
    case 0x09: do con_out(' '); while (g_cx & 7); return;
    case 0x0A: line_feed(); return;
    case 0x0C: scr_clear(); return;
    case 0x0D: g_cx = 0; return;
    }
    if (c < 0x20 || c == 0x7F) return;
    g_scr[g_cy * COLS + g_cx] = (uint8_t)c;
    if (++g_cx == COLS) { g_cx = 0; line_feed(); }
}

static void con_str(const char *s) { while (*s) con_out((uint8_t)*s++); }

static void con_dec(uint32_t v)
{
    uint32_t q = udiv(v, 10);
    if (q) con_dec(q);
    con_out('0' + v - q * 10);
}

static void render(uint8_t *p)
{
    for (uint32_t i = 0; i < sizeof g_scr; i++) {
        uint32_t c = g_scr[i];
        p[i] = (uint8_t)(c < 0x60 ? c - 0x20 : c);      /* ASCII -> ANTIC code */
    }
    p[g_cy * COLS + g_cx] ^= 0x80;                      /* cursor */
}

/* ---------------------------------------------------------------- Z80 program */
static const uint8_t echo_prog[] = {
    0x31, 0x00, 0xFE,   /* 0100        LD   SP,BIOS   */
    0x21, 0x00, 0x02,   /* 0103        LD   HL,0200   */
    0xCD, 0x4A, 0x01,   /* 0106        CALL PUTS      */
    0x3E, 0x01,         /* 0109        LD   A,1       */
    0xD3, 0x40,         /* 010B        OUT  (40),A    ; start measuring */
    0x01, 0x00, 0x00,   /* 010D        LD   BC,0      */
    0x7E,               /* 0110 BENCH: LD   A,(HL)    ; 74 T x 65536 */
    0x23,               /* 0111        INC  HL        */
    0xAA,               /* 0112        XOR  D         */
    0x57,               /* 0113        LD   D,A       */
    0xCD, 0x49, 0x01,   /* 0114        CALL DUMMY     */
    0x0B,               /* 0117        DEC  BC        */
    0x78,               /* 0118        LD   A,B       */
    0xB1,               /* 0119        OR   C         */
    0x20, 0xF4,         /* 011A        JR   NZ,BENCH  */
    0xAF,               /* 011C        XOR  A         */
    0xD3, 0x40,         /* 011D        OUT  (40),A    ; print result */
    0x21, 0x00, 0x03,   /* 011F        LD   HL,0300   */
    0xCD, 0x4A, 0x01,   /* 0122        CALL PUTS      */
    0xCD, 0x09, 0xFE,   /* 0125 NEXT:  CALL CONIN     */
    0xFE, 0x03,         /* 0128        CP   3         ; ^C = warm start */
    0xCA, 0x00, 0x00,   /* 012A        JP   Z,0       */
    0x4F,               /* 012D        LD   C,A       */
    0xFE, 0x08,         /* 012E        CP   8         */
    0x20, 0x0A,         /* 0130        JR   NZ,ECHO   */
    0xCD, 0x0C, 0xFE,   /* 0132        CALL CONOUT    ; erase: BS, space, BS */
    0x0E, 0x20,         /* 0135        LD   C,' '     */
    0xCD, 0x0C, 0xFE,   /* 0137        CALL CONOUT    */
    0x0E, 0x08,         /* 013A        LD   C,8       */
    0xCD, 0x0C, 0xFE,   /* 013C ECHO:  CALL CONOUT    */
    0x79,               /* 013F        LD   A,C       */
    0xFE, 0x0D,         /* 0140        CP   13        */
    0x0E, 0x0A,         /* 0142        LD   C,10      */
    0xCC, 0x0C, 0xFE,   /* 0144        CALL Z,CONOUT  */
    0x18, 0xDC,         /* 0147        JR   NEXT      */
    0xC9,               /* 0149 DUMMY: RET            */
    0x7E,               /* 014A PUTS:  LD   A,(HL)    */
    0x23,               /* 014B        INC  HL        */
    0xB7,               /* 014C        OR   A         */
    0xC8,               /* 014D        RET  Z         */
    0x4F,               /* 014E        LD   C,A       */
    0xCD, 0x0C, 0xFE,   /* 014F        CALL CONOUT    */
    0x18, 0xF6,         /* 0152        JR   PUTS      */
};
static const char msg_hello[] = "A8PICO-CPM: Z80 RUNNING ON THE RP2040\r\n\r\nMeasuring speed...\r\n";
static const char msg_echo[]  = "\r\nType something. Ctrl-C restarts.\r\n>";

static void put(uint8_t *dst, const void *src, uint32_t n)
{
    const uint8_t *s = src;
    while (n--) *dst++ = *s++;
}

static void boot(uint8_t *mem)
{
    z80_init(&g_z, mem);
    mem[0] = 0xC3; mem[1] = (BIOS + 3) & 0xFF; mem[2] = (BIOS + 3) >> 8;
    for (uint32_t i = 0; i < BIOS_FUNCS; i++) {
        uint8_t *jp = mem + BIOS + 3 * i, *stub = mem + BIOS_STUBS + 3 * i;
        jp[0] = 0xC3;
        jp[1] = (uint8_t)(BIOS_STUBS + 3 * i);
        jp[2] = BIOS_STUBS >> 8;
        stub[0] = 0xD3; stub[1] = (uint8_t)i; stub[2] = 0xC9;
    }
    put(mem + 0x100, echo_prog, sizeof echo_prog);
    put(mem + 0x200, msg_hello, sizeof msg_hello);
    put(mem + 0x300, msg_echo, sizeof msg_echo);
    g_z.pc = 0x100;
}

/* ---------------------------------------------------------------- BIOS */
uint8_t z80_in(z80_t *z, uint16_t port) { (void)z; (void)port; return 0xFF; }

void z80_out(z80_t *z, uint16_t port, uint8_t val)
{
    switch (port & 0xFF) {
    case F_BOOT:
    case F_WBOOT:
        con_str("\r\n");
        boot(z->mem);
        break;
    case F_CONST:
        z->a = g_kin != g_kout ? 0xFF : 0;
        break;
    case F_CONIN:
        if (g_kin == g_kout) {          /* repeat the OUT in the next slice */
            z->pc -= 2;
            z->stop = g_wait = 1;
            break;
        }
        z->a = g_keys[g_kout];
        g_kout = (g_kout + 1) & (sizeof g_keys - 1);
        break;
    case F_CONOUT:
        con_out(z->c);
        break;
    case F_BENCH:
        g_bench = val ? 1 : 2;
        z->stop = 1;
        break;
    }
}

static void con_mhz(uint32_t t, uint32_t us)
{
    uint32_t v = udiv(t * 10, us), q = udiv(v, 10);     /* 1 T/us = 1 MHz */
    con_dec(q);
    con_out('.');
    con_out('0' + v - q * 10);
    con_str(" MHz ");
}

static void run_slice(void)
{
    uint32_t start = now_us(), prev = start, total = 0;

    g_wait = 0;
    g_z.halted = 0;                     /* HALT waits for the next slice */
    do {
        uint32_t t = z80_run(&g_z, CHUNK_T), now = now_us();
        total += t;
        g_bt += t;
        g_bus += now - prev;
        prev = now;
        if (g_bench == 1) {
            g_bt = g_bus = 0;
            g_bstart = now;
        } else if (g_bench == 2) {
            con_mhz(g_bt, g_bus);
            con_str("while running\r\n");
            con_mhz(g_bt, now - g_bstart);
            con_str("overall\r\n");
        }
        g_bench = 0;
    } while (!g_wait && !g_z.halted && prev - start < SLICE_US && total < SLICE_T);
}

/* ---------------------------------------------------------------- engine interface */
static void cold_start(uint8_t *mem)
{
    for (uint32_t i = 0; i < 0x10000; i++) mem[i] = 0;
    g_kin = g_kout = g_kseq = g_bench = 0;
    g_bt = g_bus = g_bstart = 0;
    scr_clear();
    boot(mem);
    g_dirty = 1;
}

int a8_entry(const a8_launch_t *desc)
{
    if (!desc || desc->version != 1 || desc->size < 0xAC || desc->work_size < 0x10000)
        return 0;
    cold_start(desc->work_base);
    return 1;
}

uint32_t a8_command(uint32_t cmd, const uint8_t *args, uint8_t *page8k,
                    uint8_t *page, uint32_t a5)
{
    (void)a5;
    if (!page || !page8k)
        return ST_NOPAGE;

    switch (cmd & 0xFF) {
    case CMD_RESET:
        cold_start(g_z.mem);
        break;
    case CMD_RUN:
        if (args[1] != g_kseq) {
            uint32_t next = (g_kin + 1u) & (sizeof g_keys - 1);
            g_kseq = args[1];
            if (next != g_kout) {
                g_keys[g_kin] = args[0];
                g_kin = (uint8_t)next;
            }
        }
        run_slice();
        break;
    default:
        return ST_UNKNOWN;
    }
    if (!g_dirty)
        return ST_SAME;
    g_dirty = 0;
    for (uint32_t i = 0; i < 256; i++) page[i] = 0;
    render(page8k);
    return ST_OK;
}
