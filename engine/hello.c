/*
 * hello.c — minimal A8R1 test engine (A8Pico-CPM) for the A8PicoCart MPE firmware
 *           (tested on hardware with firmware 1.6.56)
 *
 * Model "command handler" (like GGVM/Tritari, header field +0x1C):
 *   - The firmware calls a8_entry(desc) once ("package-init").
 *     Return != 0 = OK.
 *   - Afterwards the firmware calls a8_command(...) for every command the
 *     Atari client writes to $D5EF (arguments beforehand in $D5E0-$D5EE).
 *     The return value is the status byte the Atari then reads at $D500
 *     (VM mode) or $A000 (fallback mode). 1 means "busy" and must not be returned.
 *
 * Arguments of a8_command (from the firmware disassembly, see docs):
 *   r0 cmd      command byte from $D5EF
 *   r1 args     copy of the 15 argument bytes $D5E0-$D5EE
 *   r2 page8k   VM mode: 8 KB page in the work RAM (may also be 0)
 *   r3 page     VM mode: 256-byte reply page (read at $D580-$D5FF, bank 0)
 *               fallback mode: cartridge buffer (read at $A000)
 *   [sp] a5     5th argument (meaning open)
 */
#include <stdint.h>
#include "a8mpe_abi.h"

#define ST_OK       0x02    /* same convention as GGVM */
#define ST_UNKNOWN  0x88    /* GGVM: unknown command */
#define ST_NOPAGE   0x89    /* firmware value for "no handler/page" */

#define CMD_HELLO   0x10
#define CMD_DESC    0x11
#define CMD_HELLO0  0x13

/* Globals live in section 0 (region type 1, offset 0x2000). Whether the
 * firmware zeroes them is unknown, so a8_entry sets them explicitly. */
static const a8_launch_t *g_desc;
static uint32_t g_calls;

static void copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t n)
{
    while (n--) *dst++ = *src++;
}

static uint32_t put_str(uint8_t *dst, uint32_t pos, const char *s)
{
    while (*s) dst[pos++] = (uint8_t)*s++;
    return pos;
}

static uint32_t put_hex8(uint8_t *dst, uint32_t pos, uint32_t v)
{
    static const char hex[] = "0123456789ABCDEF";
    for (int sh = 28; sh >= 0; sh -= 4) dst[pos++] = (uint8_t)hex[(v >> sh) & 15];
    return pos;
}

int a8_entry(const a8_launch_t *desc)
{
    if (!desc || desc->version != 1 || desc->size < 0xAC)
        return 0;
    g_desc = desc;
    g_calls = 0;
    return 1;
}

/*
 * Version 3 — protocol as measured on hardware (firmware 1.6.56, VM mode 2):
 *   - Commands $12-$15 are intercepted by the firmware (0x10011E6C), the engine
 *     only sees the others. That is why our commands start at $20.
 *   - Return 0x02 = "reply ready": the firmware copies the 256-byte page (r3)
 *     to $D501-$D5FF, puts the bank number (0/1, alternating) into $D501 and
 *     shows the 8 KB page (r2) in the cartridge window $A000-$BFFF.
 *     $D580-$D5FF however shows a different 1 KB buffer (desc+0x60, banked via $D5EC).
 *     → usable: page[2..0x7F] = $D502-$D57F (126 bytes) and 8 KB at $A000.
 *   - r3 is a 256-byte buffer ON THE FIRMWARE STACK: never write past it!
 *   - Other return values: no copy, only the status goes to $D500.
 *   - The 8 KB pages alternate between bank 1 and bank 0, but the window stays on
 *     bank 0 until the client writes to $D500+bank. The hello client never does, so
 *     it only sees every second page; CMD_V3_INIT at startup uses up bank 1.
 *     (cpm.s selects the bank properly.)
 */
#define CMD_V3_HELLO 0x20
#define CMD_V3_DESC  0x21
#define CMD_V3_INIT  0x22   /* first status-2 reply only switches the reply mode */
#define PAGE_SIZE    256
#define PAGE8K_SIZE  0x2000

static void fill(uint8_t *dst, uint8_t v, uint32_t n)
{
    while (n--) *dst++ = v;
}

uint32_t a8_command(uint32_t cmd, const uint8_t *args, uint8_t *page8k,
                    uint8_t *page, uint32_t a5)
{
    (void)args; (void)a5;
    g_calls++;
    cmd &= 0xFF;
    if (!page)
        return ST_NOPAGE;

    switch (cmd) {
    case CMD_V3_HELLO: {
        fill(page, ' ', 128);
        fill(page + 128, 0, PAGE_SIZE - 128);
        uint32_t p = put_str(page, 2, "HELLO FROM THE RP2040! THIS LINE CAME VIA $D502-$D57F. CALL #");
        put_hex8(page, p, g_calls);
        if (page8k) {
            fill(page8k, ' ', 160);
            p = put_str(page8k, 0, "AND THIS ONE COMES FROM THE 8K PAGE IN  THE CARTRIDGE WINDOW $A000-$BFFF. CALL #");
            put_hex8(page8k, p, g_calls);
            put_str(page8k, 120, "ENGINE RUNNING - READY FOR CP/M :-)     ");
        }
        return ST_OK;
    }
    case CMD_V3_INIT:
        fill(page, 0, PAGE_SIZE);
        if (page8k) fill(page8k, 0, 256);
        return ST_OK;
    case CMD_V3_DESC:
        if (!g_desc) return ST_UNKNOWN;
        fill(page, 0, PAGE_SIZE);
        copy_bytes(page + 2, (const uint8_t *)g_desc, 126);
        if (page8k) copy_bytes(page8k, (const uint8_t *)g_desc, 0xB4 <= g_desc->size ? 0xB4 : 0xAC);
        return ST_OK;
    default:
        return ST_UNKNOWN;
    }
}
