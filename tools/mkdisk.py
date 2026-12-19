#!/usr/bin/env python3
"""
mkdisk.py — builds the CP/M system file and the image of drive A: for the engine

  mkdisk.py <cpm.bin> <source.dsk> <out.sys> <out.img> [--add FILE ...]

cpm.bin      64K CP/M 2.2 as saved by MOVCPM: CCP + BDOS (5.5 KB) at offset 17 * 128
source.dsk   IBM 3740 disk (77 tracks, 26 sectors of 128 bytes, skew 6, 2 system tracks)
out.sys      CCP + BDOS for E400h
out.img      1 KB blocks, 64 directory entries, no skew, no system tracks (see cpm.c)
--add        also puts these host files on the disk
"""
import os, sys

# Digital Research programs only; the other files on the source disk have other owners
FILES = ['STAT.COM', 'PIP.COM', 'ED.COM', 'DDT.COM', 'ASM.COM', 'LOAD.COM', 'DUMP.COM',
         'SUBMIT.COM', 'XSUB.COM']
DIR_ENTRIES = 64
BLOCK = 1024

SPEED_COM = bytes([                 # measures the emulation speed, see F_BENCH in cpm.c
    0x3E, 0x01,         # 0100        LD   A,1
    0xD3, 0x40,         # 0102        OUT  (40),A     ; start
    0x01, 0x00, 0x00,   # 0104        LD   BC,0
    0x7E,               # 0107 LOOP:  LD   A,(HL)     ; 74 T x 65536
    0x23,               # 0108        INC  HL
    0xAA,               # 0109        XOR  D
    0x57,               # 010A        LD   D,A
    0xCD, 0x17, 0x01,   # 010B        CALL DUMMY
    0x0B,               # 010E        DEC  BC
    0x78,               # 010F        LD   A,B
    0xB1,               # 0110        OR   C
    0x20, 0xF4,         # 0111        JR   NZ,LOOP
    0xAF,               # 0113        XOR  A
    0xD3, 0x40,         # 0114        OUT  (40),A     ; print the result
    0xC9,               # 0116        RET
    0xC9,               # 0117 DUMMY: RET
])


def read_3740(d):
    """{name: data} of the files of user 0"""
    skew = [(i * 6 + i // 13) % 26 for i in range(26)]

    def block(b):
        out = b''
        for n in range(b * 8, b * 8 + 8):
            t, s = divmod(n, 26)
            o = ((t + 2) * 26 + skew[s]) * 128
            out += d[o:o + 128]
        return out
    directory = block(0) + block(1)
    ext = {}
    for i in range(0, len(directory), 32):
        e = directory[i:i + 32]
        if e[0] == 0:
            n = bytes(c & 0x7F for c in e[1:12]).decode()
            name = f"{n[:8].strip()}.{n[8:].strip()}"
            data = b''.join(block(b) for b in e[16:32] if b)
            ext.setdefault(name, {})[e[12]] = data[:e[15] * 128]
    return {n: b''.join(v for _, v in sorted(x.items())) for n, x in ext.items()}


def build(files):
    dir_blocks = DIR_ENTRIES * 32 // BLOCK
    entries, blocks = [], []
    for name, data in files:
        base, _, ext = name.upper().partition('.')
        if not 1 <= len(base) <= 8 or len(ext) > 3:
            sys.exit(f"not an 8.3 name: {name}")
        for x in range(0, max(1, -(-len(data) // 16384))):
            part = data[x * 16384:(x + 1) * 16384]
            nums = []
            for o in range(0, len(part), BLOCK):
                nums.append(dir_blocks + len(blocks))
                blocks.append(part[o:o + BLOCK].ljust(BLOCK, b'\x1A'))
            entries.append(bytes([0]) + base.ljust(8).encode() + ext.ljust(3).encode()
                           + bytes([x, 0, 0, -(-len(part) // 128)]) + bytes(nums).ljust(16, b'\0'))
    if len(entries) > DIR_ENTRIES or dir_blocks + len(blocks) > 256:
        sys.exit("disk full")
    return b''.join(entries).ljust(DIR_ENTRIES * 32, b'\xE5') + b''.join(blocks)


def main():
    a = sys.argv[1:]
    if len(a) < 4:
        sys.exit(__doc__)
    cpm = open(a[0], 'rb').read()[17 * 128:][:0x1600]
    if len(cpm) != 0x1600 or cpm[:3] != b'\xC3\x5C\xE7' or cpm[0x806:0x809] != b'\xC3\x11\xEC':
        sys.exit("cpm.bin is not a 64K CP/M 2.2 (CCP at E400h, BDOS at EC06h)")
    src = read_3740(open(a[1], 'rb').read())
    files = [(n, src[n]) for n in FILES] + [('SPEED.COM', SPEED_COM)]
    if '--add' in a:
        files += [(os.path.basename(f), open(f, 'rb').read()) for f in a[a.index('--add') + 1:]]
    img = build(files)
    open(a[2], 'wb').write(cpm)
    open(a[3], 'wb').write(img)
    print(f"drive A: {len(files)} files, {len(img) // 1024} KB")


if __name__ == '__main__':
    main()
