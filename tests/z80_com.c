/*
 * z80_com.c — runs a CP/M .COM test program (ZEXDOC, ZEXALL, ...) on the host
 *
 *   z80_com <file.com>
 *
 * Only BDOS functions 2 and 9 (console output) exist. Exit code 1 if the program
 * prints "ERROR" or never reaches a warm start.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "z80.h"

#define BDOS 0xF000

static uint8_t mem[0x10000];
static int done, errors;

static void out_char(int c)
{
    static const char pat[] = "ERROR";
    static unsigned pos;
    pos = c == pat[pos] ? pos + 1 : c == pat[0];
    if (pos == sizeof pat - 1) { errors++; pos = 0; }
    if (c != '\r') putchar(c);
    fflush(stdout);
}

uint8_t z80_in(z80_t *z, uint16_t port) { (void)z; (void)port; return 0xFF; }

void z80_out(z80_t *z, uint16_t port, uint8_t val)
{
    (void)val;
    if ((port & 0xFF) == 0) {
        done = z->stop = 1;
    } else if (z->c == 2) {
        out_char(z->e);
    } else if (z->c == 9) {
        for (uint16_t a = z->de; mem[a] != '$'; a++) out_char(mem[a]);
    }
}

int main(int argc, char **argv)
{
    z80_t z;
    FILE *f;
    unsigned long long t = 0;

    if (argc != 2 || !(f = fopen(argv[1], "rb"))) {
        fprintf(stderr, "usage: z80_com <file.com>\n");
        return 2;
    }
    if (!fread(mem + 0x100, 1, BDOS - 0x100, f)) return 2;
    fclose(f);
    memcpy(mem, "\xD3\x00", 2);                     /* warm start: OUT (0),A */
    memcpy(mem + 5, "\xC3\x00\xF0", 3);             /* JP BDOS */
    memcpy(mem + BDOS, "\xD3\x01\xC9", 3);          /* OUT (1),A / RET */
    z80_init(&z, mem);
    z.pc = 0x100;
    while (!done && !z.halted && t < 100000000000ull)
        t += z80_run(&z, 1000000);
    printf("\n%llu T-states, %d error(s)%s\n", t, errors, done ? "" : ", NOT FINISHED");
    return errors || !done;
}
