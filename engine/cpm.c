/*
 * cpm.c — A8R1 engine: CP/M 2.2 on the Z80 core, BIOS and an 80x24 terminal
 *
 * Commands from the Atari client ($D5EF):
 *   $31 RESET  cold start; always replies with a screen (status 2)
 *   $30 RUN    one time slice. args[0] = ASCII key, args[1] = key sequence number
 *              (a key is new if the number differs from the last one)
 * Return: 2 = new screen in the 8 KB page: ANTIC mode F bitmap, 192 lines of 40 bytes.
 *             ANTIC cannot cross a 4 KB boundary within a line, so lines 102-191 start
 *             at offset 1000h (16 unused bytes before it),
 *         0 = screen unchanged. The firmware changes banks only on status 2; the client
 *         then has to select the new bank ($D501) by writing to $D500+bank.
 *
 * Z80 side: original CCP (E400h) and BDOS (EC06h) for 64K. The BIOS is a JP table at
 * FA00h; every target is OUT (function),A / RET and z80_out() does the work.
 *
 * Drives, both with 1 KB blocks, 64 sectors per track and no skew:
 *   A: read-only image in flash
 *   B: 256 KB on the cartridge storage, in 64 files of 4 KB (/CPM/B/B00.DAT-B63.DAT; a
 *      missing file reads as empty). Four of them are cached in the 16 KB work RAM
 *      behind the Z80 memory. Changes are saved at every warm start, when the Z80 has
 *      been waiting for a key for a moment, and when the cache needs the space.
 *      Without usable file services in the firmware, B: is a 16 KB RAM disk instead.
 */
#include "a8mpe_abi.h"
#include "cartfile.h"
#include "z80.h"
#include "font.h"

#define ST_SAME     0x00
#define ST_OK       0x02
#define ST_UNKNOWN  0x88
#define ST_NOPAGE   0x89

#define CMD_RUN     0x30
#define CMD_RESET   0x31

#define SLICE_US    12000       /* leaves room in an NTSC frame (16.7 ms) */
#define SLICE_T     500000      /* upper limit in case the timer does not run */
#define CHUNK_T     4000        /* T-states between two looks at the timer */

/* Z80 memory map, 64K system */
#define CCP         0xE400
#define BDOS        0xEC06
#define BIOS        0xFA00
#define BIOS_STUBS  (BIOS + 0x40)
#define DPH         (BIOS + 0x80)       /* 16 bytes per drive */
#define DPB         (BIOS + 0xA0)       /* 16 bytes per drive (15 used) */
#define DIRBUF      (BIOS + 0x100)
#define ALV         (BIOS + 0x180)      /* 32 bytes per drive = up to 256 blocks */
#define IOBYTE      0x0003
#define CDISK       0x0004
#define SYS_SIZE    (BIOS - CCP)
#define BIOS_FUNCS  17
enum { F_BOOT, F_WBOOT, F_CONST, F_CONIN, F_CONOUT, F_LIST, F_PUNCH, F_READER, F_HOME,
       F_SELDSK, F_SETTRK, F_SETSEC, F_SETDMA, F_READ, F_WRITE, F_LISTST, F_SECTRAN,
       F_BENCH = 0x40 };                /* not part of CP/M, used by SPEED.COM */

#define DRIVES      2
#define SPT         64                  /* 128-byte sectors per track */
#define RAMDISK     0x4000              /* also the size of the cache */
#define CHUNK       0x1000              /* size of a file of drive B: */
#define CHUNKS      64
#define SLOTS       (RAMDISK / CHUNK)
#define SAVE_DELAY  25                  /* slices waiting for a key before saving */

extern const uint8_t cpm_sys[], disk_a[], disk_a_end[];     /* blobs.s */

#define COLS 80
#define ROWS 24

static z80_t    g_z;
static uint8_t  g_scr[ROWS * COLS];         /* ASCII, bit 7 = inverse */
static uint8_t  g_cx, g_cy, g_dirty;        /* g_cx == COLS: wrap before the next character */
static uint8_t  g_inv, g_esc, g_row;        /* inverse mode, escape state, row of ESC Y */
static uint8_t  g_font[128 * 8];            /* rows as low nibbles, in RAM for speed */
static uint8_t  g_keys[32], g_kin, g_kout, g_kseq;
static uint8_t  g_wait;                     /* CONIN without a key: end the slice */
static uint8_t  g_bench;                    /* 1 = start requested, 2 = report requested */
static uint8_t  g_booted, g_files;          /* g_files: B: is on the cartridge storage */
static uint8_t  g_chunk[SLOTS], g_changed[SLOTS];       /* cache; chunk 0xFF = free */
static uint32_t g_used[SLOTS], g_clock;
static uint8_t  g_unsaved, g_savefail, g_idle;
static uint8_t  g_drive;
static uint16_t g_track, g_sector, g_dma;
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
/* ADM-3A control codes plus the VT52 escape sequences that do not conflict:
 *   ^H left  ^J down  ^K up  ^L right  ^^ home  ^Z clear
 *   ESC = r c, ESC Y r c   cursor to row r, column c (both + 20h)
 *   ESC A/B/C/D  up/down/right/left   ESC H home   ESC E clear   ESC I up, scrolls
 *   ESC J / K    clear to end of screen / line      ESC p / q     inverse on / off
 */
static void blank(uint32_t from, uint32_t to)
{
    while (from < to) g_scr[from++] = ' ';
}

static void scr_clear(void)
{
    blank(0, sizeof g_scr);
    g_cx = g_cy = 0;
}

static void line_feed(void)
{
    if (g_cy < ROWS - 1) { g_cy++; return; }
    for (uint32_t i = 0; i < (ROWS - 1) * COLS; i++) g_scr[i] = g_scr[i + COLS];
    blank((ROWS - 1) * COLS, ROWS * COLS);
}

static void line_up_scroll(void)
{
    if (g_cy) { g_cy--; return; }
    for (uint32_t i = ROWS * COLS; i-- > COLS;) g_scr[i] = g_scr[i - COLS];
    blank(0, COLS);
}

static void escape(uint32_t c)
{
    uint32_t pos = g_cy * COLS + (g_cx < COLS ? g_cx : COLS - 1);
    if (g_esc == 2) {                           /* row */
        g_row = (uint8_t)(c - 0x20);
        g_esc = 3;
        return;
    }
    if (g_esc == 3) {                           /* column */
        c -= 0x20;
        if (g_row < ROWS) g_cy = g_row;
        if (c < COLS) g_cx = (uint8_t)c;
        g_esc = 0;
        return;
    }
    g_esc = 0;
    switch (c) {
    case '=': case 'Y': g_esc = 2; break;
    case 'A': if (g_cy) g_cy--; break;
    case 'B': if (g_cy < ROWS - 1) g_cy++; break;
    case 'C': if (g_cx < COLS - 1) g_cx++; break;
    case 'D': if (g_cx) g_cx--; break;
    case 'E': scr_clear(); break;
    case 'H': g_cx = g_cy = 0; break;
    case 'I': line_up_scroll(); break;
    case 'J': blank(pos, ROWS * COLS); break;
    case 'K': blank(pos, (g_cy + 1u) * COLS); break;
    case 'p': g_inv = 0x80; break;
    case 'q': g_inv = 0; break;
    }
}

static void con_out(uint32_t c)
{
    c &= 0x7F;
    g_dirty = 1;
    if (g_esc) { escape(c); return; }
    switch (c) {
    case 0x08: if (g_cx) g_cx--; return;
    case 0x09: do con_out(' '); while (g_cx & 7); return;
    case 0x0A: line_feed(); return;
    case 0x0B: if (g_cy) g_cy--; return;
    case 0x0C: if (g_cx < COLS - 1) g_cx++; return;
    case 0x0D: g_cx = 0; return;
    case 0x1A: scr_clear(); return;
    case 0x1B: g_esc = 1; return;
    case 0x1E: g_cx = g_cy = 0; return;
    }
    if (c < 0x20 || c == 0x7F) return;
    if (g_cx == COLS) { g_cx = 0; line_feed(); }
    g_scr[g_cy * COLS + g_cx++] = (uint8_t)(c | g_inv);
}

static void con_str(const char *s) { while (*s) con_out((uint8_t)*s++); }

static void con_dec(uint32_t v)
{
    uint32_t q = udiv(v, 10);
    if (q) con_dec(q);
    con_out('0' + v - q * 10);
}

static void font_init(void)
{
    for (uint32_t i = 0; i < sizeof g_font; i++) g_font[i] = 0;
    for (uint32_t c = 0; c < 95; c++)
        for (uint32_t y = 0; y < 7; y++)
            g_font[(c + 32) * 8 + y] = (uint8_t)((font_rows[c * 7 + y] - '0') << 1);
}

static void render(uint8_t *p)
{
    uint32_t cursor = g_cy * COLS + (g_cx < COLS ? g_cx : COLS - 1);
    g_scr[cursor] ^= 0x80;
    for (uint32_t line = 0; line < ROWS * 8; line++) {
        const uint8_t *s = g_scr + (line >> 3) * COLS, *f = g_font + (line & 7);
        if (line == 102)                        /* continue at the 4 KB boundary */
            for (uint32_t i = 0; i < 16; i++) *p++ = 0;
        for (uint32_t i = 0; i < COLS / 2; i++, s += 2) {
            uint32_t a = s[0], b = s[1];
            uint32_t v = (uint32_t)f[(a & 0x7F) * 8] << 4 | f[(b & 0x7F) * 8];
            if ((a | b) & 0x80) v ^= (a & 0x80 ? 0xF0 : 0) | (b & 0x80 ? 0x0F : 0);
            *p++ = (uint8_t)v;
        }
    }
    g_scr[cursor] ^= 0x80;
}

/* ---------------------------------------------------------------- disks */
static uint32_t disk_size(uint32_t drive)
{
    if (!drive) return (uint32_t)(disk_a_end - disk_a);
    return g_files ? CHUNKS * CHUNK : RAMDISK;
}

static void chunk_path(char *p, uint32_t chunk)
{
    static const char name[] = "/CPM/B/B00.DAT";
    uint32_t tens = udiv(chunk, 10);
    for (uint32_t i = 0; i < sizeof name; i++) p[i] = name[i];
    p[8] = (char)('0' + tens);
    p[9] = (char)('0' + chunk - tens * 10);
}

static int slot_save(uint8_t *cache, uint32_t slot)
{
    char path[16];
    chunk_path(path, g_chunk[slot]);
    if (cf_write(path, cache + slot * CHUNK, CHUNK) != CF_OK) return 0;
    g_changed[slot] = 0;
    return 1;
}

/* Saves all changes, the directory (chunk 0) last: if the power fails in between, the
 * old directory does not know the new data yet. Returns 0 on errors. */
static int disk_save(uint8_t *cache)
{
    if (!g_unsaved || !g_files) return 1;
    for (uint32_t dir = 0; dir < 2; dir++)
        for (uint32_t i = 0; i < SLOTS; i++)
            if (g_changed[i] && (g_chunk[i] == 0) == dir && !slot_save(cache, i)) {
                g_savefail = 1;
                return 0;
            }
    g_unsaved = g_savefail = 0;
    return 1;
}

/* returns the cached chunk or 0 on errors */
static uint8_t *chunk_get(uint8_t *cache, uint32_t chunk)
{
    uint32_t i, best = 0;
    uint8_t *p;
    char path[16];
    int r;

    g_clock++;
    for (i = 0; i < SLOTS; i++) {
        if (g_chunk[i] == chunk) {
            g_used[i] = g_clock;
            return cache + i * CHUNK;
        }
        if (g_used[i] < g_used[best]) best = i;
    }
    if (g_changed[best]) {
        if (g_chunk[best] ? !slot_save(cache, best) : !disk_save(cache)) return 0;
    }
    p = cache + best * CHUNK;
    g_chunk[best] = 0xFF;
    g_used[best] = 0;
    chunk_path(path, chunk);
    r = cf_read(path, p, CHUNK);
    if (r == CF_NOTFOUND)
        for (i = 0; i < CHUNK; i++) p[i] = 0xE5;
    else if (r != CF_OK)
        return 0;
    g_chunk[best] = (uint8_t)chunk;
    g_used[best] = g_clock;
    return p;
}

/* returns the BIOS result: 0 = OK, 1 = error */
static uint8_t disk_io(uint8_t *mem, int write)
{
    uint32_t pos = ((uint32_t)g_track * SPT + g_sector) * 128;
    uint8_t *ram = mem + 0x10000;
    const uint8_t *src;

    if (g_drive >= DRIVES || g_sector >= SPT || pos >= disk_size(g_drive) || (write && !g_drive))
        return 1;
    if (!g_drive) {
        src = disk_a + pos;
    } else if (!g_files) {
        src = ram + pos;
    } else {
        src = chunk_get(ram, pos / CHUNK);
        if (!src) return 1;
        if (write) {
            g_changed[(uint32_t)(src - ram) / CHUNK] = 1;
            g_unsaved = 1;
            g_savefail = g_idle = 0;
        }
        src += pos % CHUNK;
    }
    for (uint32_t i = 0; i < 128; i++) {
        uint8_t *m = &mem[(uint16_t)(g_dma + i)];
        if (write) ((uint8_t *)src)[i] = *m;    /* never drive A:, see above */
        else *m = src[i];
    }
    return 0;
}

/* empties the cache and finds out whether B: can be a disk on the cartridge storage */
static void disk_init(uint8_t *cache)
{
    g_clock = 0;
    g_unsaved = g_savefail = g_idle = 0;
    for (uint32_t i = 0; i < SLOTS; i++) {
        g_chunk[i] = 0xFF;
        g_changed[i] = 0;
        g_used[i] = 0;
    }
    g_files = 1;
    if (!chunk_get(cache, 0)) {
        g_files = 0;
        for (uint32_t i = 0; i < RAMDISK; i++) cache[i] = 0xE5;     /* empty directory */
    }
}

/* ---------------------------------------------------------------- system start */
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void jump(uint8_t *p, uint32_t to) { p[0] = 0xC3; put16(p + 1, to); }

static void make_bios(uint8_t *mem)
{
    for (uint32_t i = 0; i < BIOS_FUNCS; i++) {
        uint8_t *stub = mem + BIOS_STUBS + 3 * i;
        jump(mem + BIOS + 3 * i, BIOS_STUBS + 3 * i);
        stub[0] = 0xD3; stub[1] = (uint8_t)i; stub[2] = 0xC9;
    }
    for (uint32_t d = 0; d < DRIVES; d++) {
        uint8_t *h = mem + DPH + 16 * d, *b = mem + DPB + 16 * d;
        put16(h + 8, DIRBUF);                   /* XLT, scratch and CSV stay 0 */
        put16(h + 10, DPB + 16 * d);
        put16(h + 14, ALV + 32 * d);
        put16(b, SPT);
        b[2] = 3; b[3] = 7; b[4] = 0;           /* BSH, BLM, EXM: 1 KB blocks */
        put16(b + 5, disk_size(d) / 1024 - 1);  /* DSM */
        if (d && g_files) {
            put16(b + 7, 127);                  /* DRM: 128 directory entries = 4 blocks */
            b[9] = 0xF0;                        /* AL0; AL1, CKS, OFF = 0 */
        } else {
            put16(b + 7, 63);
            b[9] = 0xC0;
        }
    }
}

/* warm start: reload CCP and BDOS; the rest of the memory stays as it is (SAVE) */
static void boot(uint8_t *mem)
{
    if (!disk_save(mem + 0x10000)) con_str("\r\nDrive B: could not be saved!\r\n");
    for (uint32_t i = 0; i < SYS_SIZE; i++) mem[CCP + i] = cpm_sys[i];
    make_bios(mem);
    jump(mem, BIOS + 3);
    jump(mem + 5, BDOS);
    if ((mem[CDISK] & 15) >= DRIVES) mem[CDISK] = 0;
    g_drive = 0;
    g_track = g_sector = 0;
    g_dma = 0x80;
    z80_init(&g_z, mem);
    g_z.sp = 0x80;
    g_z.c = mem[CDISK];
    g_z.pc = CCP;
}

/* ---------------------------------------------------------------- BIOS */
uint8_t z80_in(z80_t *z, uint16_t port) { (void)z; (void)port; return 0xFF; }

void z80_out(z80_t *z, uint16_t port, uint8_t val)
{
    switch (port & 0xFF) {
    case F_BOOT:
    case F_WBOOT:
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
    case F_READER:
        z->a = 0x1A;                    /* end of file */
        break;
    case F_HOME:
        g_track = 0;
        break;
    case F_SELDSK:
        z->hl = 0;
        if (z->c < DRIVES) {
            g_drive = z->c;
            z->hl = (uint16_t)(DPH + 16 * z->c);
        }
        break;
    case F_SETTRK: g_track = z->bc; break;
    case F_SETSEC: g_sector = z->bc; break;
    case F_SETDMA: g_dma = z->bc; break;
    case F_READ:   z->a = disk_io(z->mem, 0); break;
    case F_WRITE:  z->a = disk_io(z->mem, 1); break;
    case F_LISTST: z->a = 0xFF; break;          /* no printer: LIST accepts and drops */
    case F_SECTRAN: z->hl = z->bc; break;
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

    if (!g_wait) {
        g_idle = 0;
    } else if (g_unsaved && !g_savefail && ++g_idle >= SAVE_DELAY) {
        g_idle = 0;
        if (!disk_save(g_z.mem + 0x10000)) con_str("\r\nDrive B: could not be saved!\r\n");
    }
}

/* ---------------------------------------------------------------- engine interface */
static void cold_start(uint8_t *mem)
{
    if (g_booted) disk_save(mem + 0x10000);
    disk_init(mem + 0x10000);
    g_booted = 1;
    for (uint32_t i = 0; i < 0x10000; i++) mem[i] = 0;
    g_kin = g_kout = g_kseq = g_bench = 0;
    g_bt = g_bus = g_bstart = 0;
    g_inv = g_esc = 0;
    font_init();
    scr_clear();
    con_str("A8PICO-CPM  64K CP/M 2.2\r\nA: read-only disk  B: ");
    con_str(g_files ? "256K on the cartridge\r\n" : "16K RAM disk (not saved)\r\n");
    boot(mem);
    g_dirty = 1;
}

int a8_entry(const a8_launch_t *desc)
{
    if (!desc || desc->version != 1 || desc->size < 0xAC || desc->work_size < 0x10000 + RAMDISK)
        return 0;
    g_booted = 0;                       /* the first command does the cold start */
    g_z.mem = desc->work_base;
    cf_init(desc);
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
        if (!g_booted) cold_start(g_z.mem);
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
