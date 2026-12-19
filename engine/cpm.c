/*
 * cpm.c — A8R1 engine: CP/M 2.2 on the Z80 core, BIOS and an 80x24 terminal
 *
 * Commands from the Atari client ($D5EF):
 *   $31 RESET  cold start; always replies with a screen (status 2)
 *   $30 RUN    one time slice. args[0] = ASCII key or $81-$8A for F1-F10 (the Z80 gets
 *              ESC P to ESC Y, F1-F4 as on the VT52), args[1] = key sequence number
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
 * Drives, all with 64 sectors per track and no skew:
 *   A: read-only image in flash
 *   B: 256 KB on the cartridge storage, in 64 files of 4 KB (/CPM/B/B00.DAT-B63.DAT; a
 *      missing file reads as empty). Four of them are cached in the 16 KB work RAM
 *      behind the Z80 memory. Changes are saved at every warm start, when the Z80 has
 *      been waiting for a key for a moment, and when the cache needs the space.
 *      Without usable file services in the firmware, B: is a 16 KB RAM disk instead.
 *   C: read-only view of the normal files in the cartridge folder /CPM/C. Its directory is
 *      made up from the folder whenever the BDOS logs the drive in (after a warm start).
 *      Every file occupies consecutive 4 KB blocks, which share the cache with B:.
 *      EXPORT.COM writes files into the folder, CD.COM selects a subfolder (F_EXPORT).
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
#define DPB         (BIOS + 0xB0)       /* 16 bytes per drive (15 used) */
#define DIRBUF      (BIOS + 0x100)
#define ALV         (BIOS + 0x180)      /* A:, B: 32 bytes = 256 blocks, C: 256 bytes */
#define IOBYTE      0x0003
#define CDISK       0x0004
#define SYS_SIZE    (BIOS - CCP)
#define BIOS_FUNCS  17
enum { F_BOOT, F_WBOOT, F_CONST, F_CONIN, F_CONOUT, F_LIST, F_PUNCH, F_READER, F_HOME,
       F_SELDSK, F_SETTRK, F_SETSEC, F_SETDMA, F_READ, F_WRITE, F_LISTST, F_SECTRAN,
       F_BENCH = 0x40,                  /* not part of CP/M, used by SPEED.COM */
       F_EXPORT = 0x41 };               /* used by EXPORT.COM and CD.COM, see export() */

#define DRIVES      3
enum { DRIVE_A, DRIVE_B, DRIVE_C };
#define SPT         64                  /* 128-byte sectors per track */
#define RAMDISK     0x4000              /* also the size of the cache */
#define CHUNK       0x1000              /* size of a file of drive B: */
#define CHUNKS      64
#define SLOTS       (RAMDISK / CHUNK)
#define NO_CHUNK    0xFFFF
#define C_DIR       "/CPM/C/"
#define C_MAXDIR    (CF_MAXPATH - 12)   /* leaves room for NAME.EXT */
#define C_BLOCKS    2048                /* of 4 KB = 8 MB, the maximum of CP/M 2.2 */
#define C_DIRBLOCKS 3                   /* 384 entries: enough for C_FILES files in 8 MB */
#define C_FILES     128
#define C_CHUNK     0x1000              /* cache number of block 0 of C: */
#define SAVE_DELAY  25                  /* slices waiting for a key before saving */

extern const uint8_t cpm_sys[], disk_a[], disk_a_end[];     /* blobs.s */

#define COLS 80
#define ROWS 24

static z80_t    g_z;
static uint8_t  g_scr[ROWS * COLS];         /* ASCII, bit 7 = inverse */
static uint8_t  g_cx, g_cy, g_dirty;        /* g_cx == COLS: wrap before the next character */
static uint8_t  g_savex, g_savey;           /* ESC j */
static uint8_t  g_inv, g_esc, g_row;        /* inverse mode, escape state, row of ESC Y */
static uint8_t  g_font[128 * 8];            /* rows as low nibbles, in RAM for speed */
static uint8_t  g_keys[32], g_kin, g_kout, g_kseq;
static uint8_t  g_wait;                     /* CONIN without a key: end the slice */
static uint8_t  g_bench;                    /* 1 = start requested, 2 = report requested */
static uint8_t  g_booted, g_files;          /* g_files: B: is on the cartridge storage */
static uint16_t g_chunk[SLOTS];             /* cache: chunk of B:, C_CHUNK + block of C: */
static uint8_t  g_changed[SLOTS];
static uint32_t g_used[SLOTS], g_clock;
static uint8_t  g_unsaved, g_savefail, g_idle;
static uint8_t  g_drive;
static uint16_t g_track, g_sector, g_dma;
static struct {                             /* files of C: */
    uint32_t size;
    uint16_t start;                         /* first block */
    char     name[11];                      /* as in a CP/M directory */
} g_cfile[C_FILES];
static uint32_t g_cfiles;
static char     g_cdir[C_MAXDIR];           /* folder shown as C:, ends with a slash */
static a8_dirent_t g_ent[8];
static uint32_t g_export;                   /* bytes still missing in the exported file */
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
/* ADM-3A control codes plus the escape sequences of the VT52 and the Heath/Zenith H19:
 *   ^H left  ^J down  ^K up  ^L right  ^^ home  ^Z clear
 *   ESC = r c, ESC Y r c   cursor to row r, column c (both + 20h)
 *   ESC A/B/C/D  up/down/right/left   ESC H home   ESC E clear   ESC I up, scrolls
 *   ESC J / K    clear to end of screen / line      ESC p / q     inverse on / off
 *   ESC b / o    clear to start of screen / line    ESC l         clear line
 *   ESC L / M    insert / delete line               ESC N         delete character
 *   ESC j / k    save / restore cursor              ESC x n, ESC y n   ignored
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

static void line_delete(uint32_t row);

static void line_feed(void)
{
    if (g_cy < ROWS - 1) { g_cy++; return; }
    line_delete(0);
}

/* the lines from 'row' on move down / up */
static void line_insert(uint32_t row)
{
    for (uint32_t i = ROWS * COLS; i-- > (row + 1) * COLS;) g_scr[i] = g_scr[i - COLS];
    blank(row * COLS, (row + 1) * COLS);
}

static void line_delete(uint32_t row)
{
    for (uint32_t i = row * COLS; i < (ROWS - 1) * COLS; i++) g_scr[i] = g_scr[i + COLS];
    blank((ROWS - 1) * COLS, ROWS * COLS);
}

static void escape(uint32_t c)
{
    uint32_t line = g_cy * COLS, pos = line + (g_cx < COLS ? g_cx : COLS - 1);
    if (g_esc == 4) {                           /* parameter of ESC x, ESC y */
        g_esc = 0;
        return;
    }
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
    case 'I': if (g_cy) g_cy--; else line_insert(0); break;
    case 'J': blank(pos, ROWS * COLS); break;
    case 'K': blank(pos, line + COLS); break;
    case 'b': blank(0, pos + 1); break;
    case 'o': blank(line, pos + 1); break;
    case 'l': blank(line, line + COLS); break;
    case 'L': line_insert(g_cy); g_cx = 0; break;
    case 'M': line_delete(g_cy); g_cx = 0; break;
    case 'N':
        for (; pos < line + COLS - 1; pos++) g_scr[pos] = g_scr[pos + 1];
        g_scr[pos] = ' ';
        break;
    case 'j': g_savex = g_cx; g_savey = g_cy; break;
    case 'k': g_cx = g_savex; g_cy = g_savey; break;
    case 'x': case 'y': g_esc = 4; break;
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

/* keyboard buffer; a full one drops the key */
static void key_put(uint32_t c)
{
    uint32_t next = (g_kin + 1u) & (sizeof g_keys - 1);
    if (next == g_kout) return;
    g_keys[g_kin] = (uint8_t)c;
    g_kin = (uint8_t)next;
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
    if (drive == DRIVE_A) return (uint32_t)(disk_a_end - disk_a);
    if (drive == DRIVE_C) return C_BLOCKS * CHUNK;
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

/* characters allowed in file names by both CP/M and FAT */
static int name_char(uint32_t c)
{
    static const char bad[] = "\"*,./:;<=>?[\\]|";
    if (c <= ' ' || c >= 0x7F) return 0;
    for (uint32_t i = 0; bad[i]; i++)
        if (c == (uint8_t)bad[i]) return 0;
    return 1;
}

/* "name.ext" -> "NAME    EXT"; 0 if it is not a possible CP/M name */
static int cpm_name(char *to, const char *s)
{
    uint32_t i = 0, end = 8;
    for (uint32_t n = 0; n < 11; n++) to[n] = ' ';
    for (; *s; s++) {
        uint32_t c = (uint8_t)*s;
        if (c == '.' && end == 8 && i) { i = 8; end = 11; continue; }
        if (i >= end || !name_char(c)) return 0;
        to[i++] = (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
    }
    return i != 0;
}

/* "NAME    EXT" (attribute bits are ignored) -> path in the folder of C:; 0 if impossible */
static int c_path(char *p, const char *name)
{
    uint32_t i, gap = 0;
    for (i = 0; g_cdir[i]; i++) *p++ = g_cdir[i];
    for (i = 0; i < 11; i++) {
        uint32_t c = name[i] & 0x7F;
        if (i == 8) gap = 0;
        if (c == ' ') {
            if (!i) return 0;
            gap = 1;
            continue;
        }
        if (gap || !name_char(c)) return 0;
        if (i == 8) *p++ = '.';
        *p++ = (char)c;
    }
    *p = 0;
    return 1;
}

/* lists a folder given with a slash at the end, see cf_list */
static int c_list(const char *dir, uint32_t start, uint32_t max)
{
    char path[C_MAXDIR];
    uint32_t i = 0;
    while ((path[i] = dir[i]) != 0) i++;
    path[i - 1] = 0;
    return cf_list(path, start, g_ent, max);
}

static uint32_t blocks_of(uint32_t size) { return (size + CHUNK - 1) / CHUNK; }

/* reads the folder; files that do not fit CP/M are left out. 0 = folder not readable */
static int c_login(void)
{
    uint32_t block = C_DIRBLOCKS, start = 0;
    const uint32_t max = sizeof g_ent / sizeof *g_ent;
    int r;

    for (uint32_t i = 0; i < SLOTS; i++)
        if (g_chunk[i] >= C_CHUNK && g_chunk[i] != NO_CHUNK) {
            g_chunk[i] = NO_CHUNK;
            g_used[i] = 0;
        }
    g_cfiles = 0;
    do {
        r = c_list(g_cdir, start, max);
        if (r == CF_NOTFOUND) break;            /* no folder: empty disk */
        if (r == CF_RANGE && start) break;      /* the firmware cannot list the rest */
        if (r < 0) return 0;
        for (int i = 0; i < r && g_cfiles < C_FILES; i++) {
            const a8_dirent_t *e = &g_ent[i];
            if (e->is_dir || e->size > (C_BLOCKS - block) * CHUNK
                || !cpm_name(g_cfile[g_cfiles].name, e->name))
                continue;
            g_cfile[g_cfiles].size = e->size;
            g_cfile[g_cfiles++].start = (uint16_t)block;
            block += blocks_of(e->size);
        }
        start += max;
    } while (r == (int)max && g_cfiles < C_FILES);
    return 1;
}

/* directory entry n of C:. One entry describes up to 32 KB (8 blocks, 2 extents). */
static void c_entry(uint8_t *p, uint32_t n)
{
    uint32_t i, f, recs = 0, ext, high;
    for (i = 0; i < 32; i++) p[i] = 0;
    for (f = 0; f < g_cfiles; f++) {
        uint32_t entries;
        recs = (g_cfile[f].size + 127) / 128;
        entries = recs ? (recs + 255) / 256 : 1;
        if (n < entries) break;
        n -= entries;
    }
    if (f == g_cfiles) {
        p[0] = 0xE5;
        return;
    }
    recs -= n * 256;
    if (recs > 256) recs = 256;
    high = recs > 128;
    ext = n * 2 + high;
    for (i = 0; i < 11; i++) p[1 + i] = (uint8_t)g_cfile[f].name[i];
    p[12] = ext & 31;
    p[14] = (uint8_t)(ext >> 5);
    p[15] = (uint8_t)(recs - high * 128);
    for (i = 0; i * 32 < recs; i++) {
        uint32_t b = g_cfile[f].start + n * 8 + i;
        p[16 + 2 * i] = (uint8_t)b;
        p[17 + 2 * i] = (uint8_t)(b >> 8);
    }
}

/* fills p with a block of C:; 0 on errors */
static int c_block(uint8_t *p, uint32_t block)
{
    if (block < C_DIRBLOCKS) {
        for (uint32_t i = 0; i < CHUNK / 32; i++) c_entry(p + i * 32, block * (CHUNK / 32) + i);
        return 1;
    }
    for (uint32_t f = 0; f < g_cfiles; f++) {
        uint32_t off, len;
        char path[CF_MAXPATH];
        if (block < g_cfile[f].start
            || block >= g_cfile[f].start + blocks_of(g_cfile[f].size)) continue;
        off = (block - g_cfile[f].start) * CHUNK;
        len = g_cfile[f].size - off;
        if (len > CHUNK) len = CHUNK;
        for (uint32_t i = len; i < CHUNK; i++) p[i] = 0x1A;
        return c_path(path, g_cfile[f].name) && cf_read(path, off, p, len) == CF_OK;
    }
    return 0;
}

static int b_chunk(uint8_t *p, uint32_t chunk)
{
    char path[16];
    int r;
    chunk_path(path, chunk);
    r = cf_read(path, 0, p, CHUNK);
    if (r == CF_NOTFOUND)
        for (uint32_t i = 0; i < CHUNK; i++) p[i] = 0xE5;
    return r == CF_OK || r == CF_NOTFOUND;
}

/* returns the cached chunk or 0 on errors */
static uint8_t *chunk_get(uint8_t *cache, uint32_t chunk)
{
    uint32_t i, best = 0;
    uint8_t *p;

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
    g_chunk[best] = NO_CHUNK;
    g_used[best] = 0;
    if (chunk >= C_CHUNK ? !c_block(p, chunk - C_CHUNK) : !b_chunk(p, chunk)) return 0;
    g_chunk[best] = (uint16_t)chunk;
    g_used[best] = g_clock;
    return p;
}

/* returns the BIOS result: 0 = OK, 1 = error */
static uint8_t disk_io(uint8_t *mem, int write)
{
    uint32_t pos = ((uint32_t)g_track * SPT + g_sector) * 128;
    uint8_t *ram = mem + 0x10000;
    const uint8_t *src;

    if (g_drive >= DRIVES || g_sector >= SPT || pos >= disk_size(g_drive)
        || (write && g_drive != DRIVE_B))
        return 1;
    if (g_drive == DRIVE_A) {
        src = disk_a + pos;
    } else if (!g_files) {
        src = ram + pos;
    } else {
        src = chunk_get(ram, pos / CHUNK + (g_drive == DRIVE_C ? C_CHUNK : 0));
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
        if (write) ((uint8_t *)src)[i] = *m;    /* only drive B:, see above */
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
        g_chunk[i] = NO_CHUNK;
        g_changed[i] = 0;
        g_used[i] = 0;
    }
    g_files = 1;
    if (!chunk_get(cache, 0)) {
        g_files = 0;
        for (uint32_t i = 0; i < RAMDISK; i++) cache[i] = 0xE5;     /* empty directory */
    }
}

/* CD.COM: the command line at 'arg' (length, text) selects the folder of C:. Names may
 * contain spaces. Without a name it shows the folder and its subfolders. */
static uint8_t change_dir(const uint8_t *mem, uint16_t arg)
{
    static const char root[] = C_DIR;
    char dir[C_MAXDIR];
    uint32_t i, n = 0, len = mem[arg];
    const uint32_t max = sizeof g_ent / sizeof *g_ent;
    int r;

#define ARG(k) (mem[(uint16_t)(arg + 1 + (k))])
    if (!g_files) { con_str("Not available\r\n"); return 1; }
    while (len && ARG(len - 1) == ' ') len--;
    for (i = 0; i < len && ARG(i) == ' '; i++) ;
    if (i < len) {
        const char *from = ARG(i) == '/' || ARG(i) == '\\' ? root : g_cdir;
        while ((dir[n] = from[n]) != 0) n++;
        while (i < len) {
            uint32_t start = i, size;
            while (i < len && ARG(i) != '/' && ARG(i) != '\\') i++;
            size = i++ - start;
            if (!size || (size == 1 && ARG(start) == '.')) continue;
            if (size == 2 && ARG(start) == '.' && ARG(start + 1) == '.') {
                if (n > sizeof root - 1) do n--; while (dir[n - 1] != '/');
                continue;
            }
            if (n + size + 2 > sizeof dir) goto bad;
            for (uint32_t k = 0; k < size; k++) dir[n++] = (char)ARG(start + k);
            dir[n++] = '/';
        }
        dir[n] = 0;
        r = c_list(dir, 0, 1);
        /* /CPM/C itself may be missing, then the drive is empty */
        if (r < 0 && r != CF_RANGE && n > sizeof root - 1) goto bad;
        for (i = 0; i <= n; i++) g_cdir[i] = dir[i];
        con_str("C: = ");
        con_str(g_cdir);
        return 0;
    }
#undef ARG
    con_str("C: = ");
    con_str(g_cdir);
    for (i = 0;; i += max) {
        r = c_list(g_cdir, i, max);
        for (int k = 0; k < r; k++)
            if (g_ent[k].is_dir && g_ent[k].name[0] != '.') {
                con_str("\r\n  ");
                con_str(g_ent[k].name);
                con_out('/');
            }
        if (r < (int)max) return 0;
    }
bad:
    con_str("Folder not found");
    return 1;
}

/* EXPORT.COM writes a file into the folder of C:. Register C =
 *   1  begin: DE = FCB with the name, HL = records, B = bytes to leave out at the end
 *   2  the next 128 bytes are at DE
 *   3  end
 *   4  CD.COM: change_dir(DE)
 * Returns 0 = OK, 1 = error (the file is cancelled, an old one is still there). */
static uint8_t export(z80_t *z)
{
    uint8_t buf[128];
    char path[CF_MAXPATH];
    uint32_t i, len;

    switch (z->c) {
    case 1:
        cf_cancel();
        /* B: cannot save anything while the file is open */
        if (!g_files || !disk_save(z->mem + 0x10000)) return 1;
        for (i = 0; i < 11; i++) buf[i] = z->mem[(uint16_t)(z->de + 1 + i)];
        g_export = z->hl * 128u;
        if (z->b > 128 || z->b > g_export || !c_path(path, (char *)buf)) return 1;
        g_export -= z->b;
        return cf_create(path, g_export) != CF_OK;
    case 2:
        len = g_export < 128 ? g_export : 128;
        if (!len) return 0;
        for (i = 0; i < len; i++) buf[i] = z->mem[(uint16_t)(z->de + i)];
        g_export -= len;
        return cf_append(buf, len) != CF_OK;
    case 3:
        if (!g_export) return cf_commit() != CF_OK;
        break;
    case 4:
        cf_cancel();
        return change_dir(z->mem, z->de);
    }
    cf_cancel();
    return 1;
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
        if (d == DRIVE_C) {
            b[2] = 5; b[3] = 31; b[4] = 1;      /* 4 KB blocks, 2 extents per entry */
            put16(b + 5, C_BLOCKS - 1);
            put16(b + 7, C_DIRBLOCKS * CHUNK / 32 - 1);
            b[9] = 0xE0;
        } else if (d && g_files) {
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
    cf_cancel();                                /* EXPORT was interrupted */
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
        if (z->c == DRIVE_C && (!g_files || (!(z->e & 1) && !c_login()))) {
            if ((z->mem[CDISK] & 15) == DRIVE_C) z->mem[CDISK] = 0;     /* else an endless loop */
            break;
        }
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
    case F_EXPORT: z->a = export(z); break;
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
    cf_cancel();
    if (g_booted) disk_save(mem + 0x10000);
    disk_init(mem + 0x10000);
    g_booted = 1;
    for (uint32_t i = 0; i < 0x10000; i++) mem[i] = 0;
    g_kin = g_kout = g_kseq = g_bench = 0;
    g_bt = g_bus = g_bstart = 0;
    g_inv = g_esc = g_savex = g_savey = 0;
    for (uint32_t i = 0; i < sizeof C_DIR; i++) g_cdir[i] = C_DIR[i];
    font_init();
    scr_clear();
    con_str("A8PICO-CPM  64K CP/M 2.2\r\nA: read-only disk  B: ");
    con_str(g_files ? "256K on the cartridge\r\n" : "16K RAM disk (not saved)\r\n");
    if (g_files) con_str("C: read-only, shows the files in the folder /CPM/C\r\n");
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
            uint32_t key = args[0], fkey = key - 0x81;
            g_kseq = args[1];
            if (fkey >= 10) {
                key_put(key);
            } else if (((g_kout - g_kin - 1u) & (sizeof g_keys - 1)) >= 2) {
                key_put(0x1B);                  /* both or none */
                key_put('P' + fkey);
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
