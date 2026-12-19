/*
 * a8mpe_abi.h — reverse-engineered draft of the A8PicoCart MPE package/engine interface
 *
 * Source: A8PicoCart-MPE.uf2 firmware 1.6.39 (flash image 0x10000000..0x10043500)
 *         DOOM.MPE (current Power Engine release), GGVM.MPE (Game Gear VM, 14.10.2026),
 *         TRITARI.MPE 1.33E (from the MHS-GAME-SUPPORT releases)
 * Revision 2: profiles, VM interface (+0x78), Doom runtime protocol
 * Revision 3: CRC rules, all loader checks, command-handler model, $D5xx protocol;
 *             verified with the firmware's own validator under Unicorn
 * Revision 4: compared with firmware 1.6.56 (see end of file)
 * Revision 5: protocol and descriptor measured on hardware (1.6.56, 19.12.2026)
 *
 * Status: DRAFT from static analysis only. Nothing here has been tested on hardware.
 *   [confirmed] read directly from the loader's checks, verified against real packages
 *               or measured on hardware
 *   [likely]    plausible from code/data, not yet confirmed
 *   [open]      unknown
 *
 * Only own descriptions of the interface; contains no code from the firmware.
 */
#ifndef A8MPE_ABI_H
#define A8MPE_ABI_H
#include <stdint.h>

#define FOURCC(a,b,c,d) ((uint32_t)(a)|((uint32_t)(b)<<8)|((uint32_t)(c)<<16)|((uint32_t)(d)<<24))

/* Package magics found in the firmware's format table (0x10014af8 / 0x10014b38):
 *   A8P1  package container (DOOM.MPE)                         [confirmed]
 *   A8R1  relocatable RP2040 engine, member of an A8P1         [confirmed]
 *   A8H1/A8H2/A8H3/A8HS  HamsterOS desktop packages (6502)     [confirmed, A8H2 documented by MHS]
 *   A8L1  RP2040 library (IMAGE.LIB), called via mailbox $50   [confirmed]
 *   A8V1/A8E1  native VM (7800VM.MPE, Tritari)                 [likely]
 *   A8X1  runtime in /SYS/A8X1.MPE                             [open]
 *   A8N1/A8D1/A8M1  further types; A8D1 = older Doom format    [open]
 *   HAPP  HamsterOS scratch apps (6502, CALC.APP etc.)         [confirmed]
 */
#define A8P1_MAGIC FOURCC('A','8','P','1')
#define A8R1_MAGIC FOURCC('A','8','R','1')

/* ---------------------------------------------------------------- A8P1 container */
/* Header 0x80 bytes, followed by n_entries directory records of 0x80 bytes.     */
typedef struct {
    uint32_t magic;        /* 'A8P1'                                    [confirmed] */
    uint32_t version;      /* 1                                         [confirmed] */
    uint32_t file_size;    /* total file size                           [confirmed] */
    uint32_t crc32;        /* CRC32 (zlib) over file[0x80..end]         [confirmed] */
    uint32_t hdr_size;     /* 0x80                                      [confirmed] */
    uint32_t n_entries;    /* 1..16, 3 in DOOM.MPE                      [confirmed] */
    uint32_t entry_size;   /* 0x80                                      [confirmed] */
    uint32_t engine_idx;   /* 0x1c directory index of the engine: 1     [confirmed] */
    uint32_t client_idx;   /* 0x20 directory index of client.bin: 0     [confirmed] */
    uint32_t res_idx;      /* 0x24 directory index of resources.bin, 0xFFFFFFFF = none
                              (Doom 2, VM packages none)                [confirmed] */
    uint32_t flags;        /* 0x28 A8P1_F_*, Doom 0x11, VM 0; copied to desc+0x08 [confirmed] */
    uint32_t profile;      /* 0x2c 0..2, copied to desc->profile: Doom 1, VM 2 [confirmed] */
    uint32_t hdr_crc32;    /* CRC32 over the 0x80 header with this field = 0 [confirmed] */
    char     sys_pkg[4];   /* 0x34 0 or 4 characters A-Z/0-9: name of a package needed in
                              /SYS ("Put %.4s.MPE in SYS")              [likely] */
    uint32_t sys_arg[2];   /* 0x38 must be 0 if sys_pkg is 0; meaning   [open] */
    char     id[24];       /* "DOOM"                                    [likely] */
    char     title[40];    /* "Doom" (menu title)                       [likely] */
} a8p1_header_t;
/* Checks of the header parser (1.6.56: 0x1000F798):                [confirmed]
 *   - the three indices are < n_entries (res_idx may be 0xFFFFFFFF) and all different
 *   - flags has no bits above 4, profile <= 2
 *   - bit 0 needs profile 1 or 2, bit 1 needs profile 0; not both
 *   - bit 2 needs resources and excludes bits 0, 1, 4; bit 3 only together with bit 2
 *   - bit 4 only as 0x11 with profile 1
 *   - bits 2 and 4 need sys_pkg = 0
 * Resources are not tied to a profile: 1, 0, 2, 0, 2 (VM package with resources.bin)
 * passes these checks, but has not been tried on hardware. */
#define A8P1_NO_RES   0xFFFFFFFFu
#define A8P1_F_DOOM   0x01     /* must match bit 0 of the A8R1 flags   [likely] */
#define A8P1_F_BUS_IF 0x10     /* desc->bus is set                     [confirmed] */

typedef struct {
    char     name[64];     /* "client.bin", "engine.a8r", "resources.bin" [confirmed] */
    uint32_t flags;        /* 0                                         [open] */
    uint32_t size;         /*                                           [confirmed] */
    uint32_t offset;       /* file offset                               [confirmed] */
    uint32_t stored_size;  /* = size (compression possible?)            [likely] */
    uint32_t crc32;        /* CRC32 of the member                       [confirmed] */
    uint32_t zero[11];
} a8p1_entry_t;
/* client.bin    8 KB of 6502 code, served in the $A000 window; copies itself
 *               to Atari RAM ($2000...) and runs from there         [confirmed]
 * engine.a8r    A8R1 engine (see below)                            [confirmed]
 * resources.bin data; its size is handed to the engine in
 *               launch descriptor +0x14 (Doom checks it)            [confirmed] */

/* ---------------------------------------------------------------- A8R1 engine */
/* Checked by the loader (0x1000abd4). The image is written to flash at
 * 0x10080000 and runs XIP from flash (not from SRAM!).              [confirmed] */
typedef struct {
    uint32_t magic;        /* 'A8R1'                                    [confirmed] */
    uint32_t version;      /* 1                                         [confirmed] */
    uint32_t file_size;    /*                                           [confirmed] */
    uint32_t crc32;        /* CRC32 over file[0x200..end]               [confirmed] */
    uint32_t hdr_size;     /* must be 0x200                             [confirmed] */
    uint32_t image_size;   /* code image after the header, 4-byte aligned [confirmed] */
    uint32_t entry;        /* offset (thumb bit set) < image_size       [confirmed] */
    uint32_t command_fn;   /* command handler (VM model: GGVM, Tritari) [confirmed]   */
    uint32_t init_fn;      /* Doom model. EXACTLY ONE of command_fn/init_fn
                              must be != 0, thumb and < image_size    [confirmed] */
    uint32_t reloc_off;    /* = end of image + section data (4-aligned) [confirmed] */
    uint32_t reloc_count;  /* count*8 == file_size - reloc_off           [confirmed] */
    uint32_t n_sections;   /* <= 8                                      [confirmed] */
    uint32_t flags;        /* bit0: Doom model (allows region types 2-5, needs pre_fn);
                              VM model = 0; other bits 0           [confirmed] */
    uint32_t hdr_crc32;    /* CRC32 over the 0x200 header with this field = 0 [confirmed] */
    uint32_t pre_fn;       /* 0 or offset; if set the loader calls it before
                              the start, result != 0 = OK           [confirmed] */
    uint32_t zero3c;       /* bytes 0x3c..0x3f must be 0            [confirmed] */
    /* followed at 0x40 by n_sections records of 0x28 bytes */
} a8r1_header_t;

typedef struct {
    uint32_t region;       /* 0..5: memory region type, see descriptor +0x30 [confirmed] */
    uint32_t offset;       /* offset inside the region, 4-aligned       [confirmed] */
    uint32_t size;         /*                                           [confirmed] */
    uint32_t init_size;    /* initialised bytes (.data) <= size         [confirmed] */
    uint32_t data_off;     /* file offset of the init data; must equal the running
                              position (0x200 + image_size + sum of the previous
                              init_sizes rounded up to 4)          [confirmed] */
    uint32_t vtoken;       /* must be 0x01000000 + i*0x20000 (i = record index)
                              → symbolic base for relocations      [confirmed] */
    uint32_t crc32;        /* CRC32 of the init data, 0 if none         [confirmed] */
    uint8_t  zero[12];     /* must be 0                                 [confirmed] */
} a8r1_section_t;
/* VM model (flags=0): only region type 1, offset+size within 0x2000..0x4000 (8 KB).
 * Rest of the header after the last section record: zero.            [confirmed]
 *
 * Relocation entry (8 bytes, strictly ascending by 'where', 4-aligned):
 *   where  = kind<<24 | offset   (kind 0 = code image, n = section n-1)
 *   target = kind<<24 | addend
 * The 32-bit word at 'where' in the file must equal the addend; the loader writes
 * base(kind) + addend there. Code image base = 0x10080200 (flash).    [confirmed] */

/* Command handler (VM model), called by the firmware for every Atari command
 * (measured on hardware with firmware 1.6.56):
 *   r0 cmd   = byte written to $D5EF. $12-$15 are intercepted by the firmware
 *              (0x10011E6C); use your own commands from $20 on.     [confirmed]
 *   r1 args  = copy of $D5E0-$D5EE (15 bytes)                       [confirmed]
 *   r2 page8k= 8 KB page in the work RAM (double-buffered, bank)     [confirmed]
 *   r3 page  = 256-byte reply buffer ON THE FIRMWARE STACK — write at most 256 bytes! [confirmed]
 *   [sp] a5  = 5th argument (open)
 *   Return 0x02 = "reply ready":                                [confirmed]
 *     $D500 = 0x02, $D501 = bank (0/1, alternating), $D502-$D57F = page[2..0x7F]
 *     (126 usable bytes; $D580-$D5FF shows the 1 KB buffer desc+0x60 instead,
 *     banked via $D5EC&7). The 8 KB page belongs to the bank in $D501, but
 *     the window $A000-$BFFF does NOT switch by itself: the client selects it
 *     with a write (any value) to $D500+bank. Bank 0 (0x20026220) is selected at
 *     the start and holds client.bin, bank 1 = 0x20028220; the first reply goes
 *     to bank 1. A write to $D580-$D5DF switches the cartridge off. [confirmed]
 *   Other return values: only $D500 = status, no copy.               [confirmed]
 *   1 = "busy" is reserved; 0x88 = unknown command (GGVM convention). */
typedef uint32_t (*a8_command_fn)(uint32_t cmd, const uint8_t *args, uint8_t *page8k,
                                  uint8_t *page, uint32_t a5);
/* Doom: region1 24 KB, region0 @0xFA00 17 KB, region2 8 KB (= 0x2003C898, the
 * firmware zeroes 0x2004 bytes there), region3 3.8 KB, region5 4 KB .data */

/* ---------------------------------------------------------------- launch descriptor */
/* The firmware builds this block (0x1000dc04) and passes its pointer to the
 * engine in r0 at entry. Doom checks version==1, size>=0xAC and the
 * fields marked "checked".                                          [confirmed] */
typedef struct { uint32_t base, size; } a8_region_t;

typedef struct {
    uint32_t version;          /* 0x00 = 1                     (checked)    */
    uint32_t size;             /* 0x04 >= 0xAC                 (checked)    */
    uint32_t flags;            /* 0x08 = flags of the A8P1 header         [confirmed] */
    uint32_t profile;          /* 0x0c 1 = Doom-style package (bus interface, resources),
                                       2 = VM package (GGVM, Tritari: VM interface +0x78).
                                       Each engine checks for its profile.       [confirmed] */
    uint32_t unk10;
    uint32_t resources_size;   /* 0x14 size of resources.bin   (checked)    */
    int    (*read_res)(uint32_t ctx /* = +0x10 */, uint32_t off, void *buf, uint32_t len);
                               /* 0x18 read resources.bin (Doom: header 0x40 bytes
                                  at offset 0, result 0 = error)     [likely] */
    void    *fn1c;             /* 0x1c host callback                [open] */
    uint8_t *work_base;        /* 0x20 engine work RAM (0x2000A370), 4-aligned [confirmed] */
    uint32_t work_size;        /* 0x24 >= 0x14000 (80 KB), checked by all three engines [confirmed] */
    uint32_t unk28;
    uint32_t sz_2c;            /* 0x2c = 0x2000 (8 KB)              [likely] */
    a8_region_t region[5];     /* 0x30..0x57 regions for the section types [likely] */
    volatile uint8_t *atari_in; /* 0x58 = 0x2003C5AC: input block FROM the Atari (Doom):
                                  [0] joystick bits (low-active), [1] trigger,
                                  [2] KBCODE, [3] console keys, [4..5] 16-bit frame
                                  counter, [6] command code, [0x0f] request flag
                                  (engine waits with WFE until != 0, then clears it) [likely, strong] */
    volatile uint8_t *d5xx;    /* 0x5c = 0x2003C0AC, 256 bytes = $D500-$D5FF, which the
                                  bus loop (0x10038164) serves to the Atari. Doom writes:
                                  [0] status (4 = busy, 1 = ready), [1] toggle,
                                  [0x33..0x36] header incl. 16-bit length @0x34,
                                  [0x38]/[0x39] count/~count, [0x3a..0x3b] 'M','2',
                                  [0x3c] sequence++, [0x40..0x7f] 64-byte data chunk,
                                  [0xf0]/[0xf1] checksum/~checksum   [likely, strong] */
    uint8_t *buf60;            /* 0x60 = 0x2003C1AC                 [open] */
    uint32_t unk64;
    uint8_t *cart_buf;         /* 0x68 = 0x20028370; also used by the bus
                                  loop → cartridge window ($A000)? [likely] */
    void    *fn6c, *fn70;      /* host callbacks                    [open] */
    int    (*set_irq_handler)(void (*fn)(void));
                               /* 0x74 installs fn as the TIMER_IRQ_3 handler
                                  (irq_set_exclusive_handler); the firmware only accepts
                                  addresses inside the engine image. Doom registers its
                                  tick routine with it.              [confirmed] */
    const struct a8_vm_if *vm; /* 0x78 VM interface (profile 2), see below [confirmed] */
    const char *path2;         /* 0x7c second path/name string (GGVM copies 256 bytes) [likely] */
    void    *fn80[5];          /* 0x80..0x93 host callbacks         [open] */
    uint32_t unk94;
    uint32_t unk98, unk9c;
    uint32_t unka0;
    const struct a8_services *svc; /* 0xa4 services table (files), see below. NOT used by
                                      any of the engines Doom/GGVM/Tritari [confirmed] */
    const struct a8_bus_if  *bus;  /* 0xa8 only with A8P1_F_BUS_IF;
                                      Doom requires it          [confirmed] */
} a8_launch_t;

/* ---------------------------------------------------------------- services table */
/* Static in flash (1.6.56: 0x1003A080). Signatures and checks below were read from the
 * 1.6.56 disassembly; cartfile.c uses them.                         [confirmed]
 *   - ctx is ignored. Paths are absolute ("/DIR/FILE.EXT"); /SYS and some system files
 *     are protected.
 *   - Results: >= 0 OK, -1 invalid argument or file system error, -2 not available now,
 *     -3 size/offset out of range, -4 not found, -5 busy (a write is open),
 *     -7 exists already, -8 wrong token or no write open
 *   - Reading other files is allowed while a write is open, list_dir and stat are not (-5).
 *   - One file at a time can be written, only as a whole and in order: create, write...,
 *     commit. The old file stays valid until commit has read the new one back and
 *     compared its CRC32; any failure restores it.
 *   - Mapping a file with vm->open_map() blocks create/mkdir/remove/rename (-2). */
typedef struct { uint32_t serial, session; } a8_token_t;    /* passed by value */

typedef struct {
    char     name[0x60];       /* long name if there is one, max. 94 characters */
    uint32_t size;             /* 0x60 */
    uint8_t  is_dir;           /* 0x64 */
    uint8_t  zero[3];
} a8_dirent_t;

typedef struct a8_services {
    uint32_t version;          /* 0x00 = 1 */
    uint32_t size;             /* 0x04 = 0x78 */
    uint32_t caps;             /* 0x08 = 0x00018DBF capability bitmask [likely] */
    uint32_t reserved;
    int    (*list_dir)(const void *ctx, const char *path, uint32_t start, a8_dirent_t *ent,
                       uint32_t max);
                               /* 0x10 entries from number 'start' on, max = 1..16; returns
                                  their number. -3 if a name is too long */
    int    (*read)(const void *ctx, const char *path, uint32_t offset, void *buf, uint32_t len);
                               /* 0x14 len <= 4096; returns the number of bytes read */
    int    (*stat)(const void *ctx, const char *path, a8_dirent_t *ent);   /* 0x18 */
    int    (*create)(const void *ctx, const char *path, uint32_t size, uint32_t crc32,
                     uint32_t flags, a8_token_t *token);
                               /* 0x1c flags bit0 = replace an existing file,
                                  bit1 = compare with crc32 at commit; size <= 16 MB */
    int    (*write)(const void *ctx, a8_token_t token, uint32_t offset, const void *buf,
                    uint32_t len);
                               /* 0x20 offset = bytes written so far, len <= 4096 */
    int    (*commit)(const void *ctx, a8_token_t token);    /* 0x24 */
    int    (*abort)(const void *ctx, a8_token_t token);     /* 0x28 */
    int    (*mkdir)(const void *ctx, const char *path);     /* 0x2c */
    int    (*remove)(const void *ctx, const char *path, uint32_t is_dir);       /* 0x30 */
    int    (*rename)(const void *ctx, const char *from, const char *to);        /* 0x34 */
    void    *fn38[16];         /* 0x38..0x74; 0x6c/0x70 empty        [open] */
} a8_services_t;

/* ---------------------------------------------------------------- bus interface */
/* Static in flash at 0x100324F8. Doom checks version==1, size>=0x1c,
 * +0x08==0x4000 and that +0x10/+0x14/+0x18 are non-zero.            [confirmed] */
typedef struct a8_bus_if {
    uint32_t version;          /* 1                                 [confirmed] */
    uint32_t size;             /* 0x1c                              [confirmed] */
    uint32_t window;           /* 0x4000 (16 KB, RD4+RD5?)          [likely] */
    uint32_t unk0c;            /* 0x400                             [open] */
    int    (*attach)(uint32_t arg /* desc+0x64 */, void *buf_a, void *buf_b);
                               /* 0x10 Doom: buf_a = region[4].base+0xB000,
                                  buf_b = region[4].base+0xAC00 (0x400 = +0x0c bytes).
                                  Probably hands the buffers to the bus loop
                                  (cartridge window / display list)  [likely] */
    volatile uint32_t *frame;  /* 0x14 counter; Doom waits with WFE until > 1 [likely] */
    volatile uint32_t *flip;   /* 0x18 bit0 = active buffer/side   [likely] */
    /* beyond the declared size: 0, fn 0x1000BE09, 0x1000C871, 0x1000C831 */
} a8_bus_if_t;

/* ---------------------------------------------------------------- VM interface (profile 2) */
/* Static template in flash at 0x1003BB58 (a second one at 0x10041BA4), in RAM at
 * 0x20003CDC. GGVM checks version==1, size>0x1b, base==desc->work_base,
 * open_map/fn14 != NULL; with size>0x27 also fn1c/fn20/fn24.         [confirmed] */
typedef struct a8_vm_if {
    uint32_t version;          /* 1                                    [confirmed] */
    uint32_t size;             /* 0x30                                 [confirmed] */
    uint8_t *work_base;        /* = desc->work_base (0x2000A370)       [confirmed] */
    uint32_t work_size;        /* 0x14000                              [confirmed] */
    uint32_t (*open_map)(const char *path, const uint8_t *const **blocks);
                               /* 0x10 opens a file and returns its size; *blocks
                                  points to a table of pointers to 512-byte blocks
                                  (readable straight from flash via XIP). The firmware
                                  uses /A8X1CACHE.DAT for it. GGVM loads ROMs this way. [likely, strong] */
    void    *fn14;             /* 0x14                                 [open] */
    const char *selected;      /* 0x18 path of the selected file (RAM 0x20003CA0) [likely] */
    void    *fn1c, *fn20, *fn24; /* write the work file /SYS/MPEWORK.BIN (max. 0x80080
                                    bytes) as a whole: begin(size), write(buf, len),
                                    finish(commit). Shared by all packages; use the
                                    services table for own files        [confirmed] */
    uint8_t *buf28;            /* 0x28 = 0x20026370                    [open] */
    void    *fn2c;             /* 0x2c resume(size, offset, crc) of the work file [likely] */
} a8_vm_if_t;

/* ---------------------------------------------------------------- 1.6.56 vs. 1.6.39 */
/* Package format, loader checks, command-handler call (r0..r3, [sp]) and the bus loop
 * ($D5E0-$D5EF, $D500, $D580 banks) are UNCHANGED; only the addresses moved.
 * Changes:
 *   - descriptor size 0xB4 (was 0xAC); new field +0xB0 (pointer, only set
 *     under a condition)                                           [confirmed]
 *   - bus interface size 0x20 (was 0x1C), new function at +0x1C     [confirmed]
 * Addresses 1.6.56: validator 0x1000FE14, descriptor builder 0x1001306C,
 *   runtime 0x10015B02 / 0x1003FFD2, bus loop 0x1003FCD8, descriptor RAM 0x2003B6D8,
 *   $D5xx mirror 0x2003BF80, atari_in 0x2003C480, buf60 0x2003C080, cart_buf 0x20028220,
 *   work_base 0x2000A220, services 0x1003A080, bus_if 0x1003A01C.
 * → Engines should check desc->size >= 0xAC, not == 0xAC.
 *
 * Descriptor read on hardware (1.6.56, VM package):
 *   +00 version 1   +04 size 0xB4   +0C profile 2
 *   +18 read_res 0x10012BF5   +1C 0x10015E31   +20 work_base 0x2000A220   +24 0x14000
 *   +28 0x20003BC0  +2C 0x2000
 *   region[0] 0x2000A220/0x14000  region[1] 0x20003BC0/0x6000 (globals at +0x2000)
 *   region[2] 0x2003C86C/0x2004   region[3] 0x2003E898/0x0F00  region[4] 0x2002C6B0/0xF000
 *   +58 atari_in 0x2003C480  +5C d5xx 0x2003BF80  +60 buf60 0x2003C080 (1 KB)
 *   +64 0x20026220  +68 cart_buf 0x20028220  +6C 0x1001251D  +70 0x10010B65
 *   +74 set_irq_handler 0x100124E5  +78 vm 0x20003B8C */

#endif
