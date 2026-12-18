#!/usr/bin/env python3
"""
a8pack.py — builds A8R1 engines and A8P1 packages for the A8PicoCart MPE firmware

  a8pack.py engine <engine.elf> <out.a8r> [--entry a8_entry] [--command a8_command]
  a8pack.py package <out.MPE> --client client.bin --engine engine.a8r
                    [--id A8HELLO] [--title "..."] [--extra name=file ...]
  a8pack.py info <file.MPE|file.a8r>

Formats (reverse engineered from firmware 1.6.39, see docs/SUMMARY.md):
  A8R1: header 0x200 | code image | section init data (4-aligned) | relocations (8 bytes each)
  A8P1: header 0x80 | directory (n x 0x80) | members (0x200 alignment as in MHS packages)
All CRCs are standard CRC32 (zlib).
"""
import argparse, struct, sys, zlib

try:
    from elftools.elf.elffile import ELFFile
    from elftools.elf.relocation import RelocationSection
except ImportError:  # only needed for 'engine'
    ELFFile = None

A8R1 = 0x31523841
A8P1 = 0x31503841
HDR_R = 0x200
SECT_BASE = 0x01000000          # symbolic base of section i: 0x01000000 + i*0x20000
SECT_STRIDE = 0x20000

R_ARM_ABS32, R_ARM_TARGET1 = 2, 38
PC_REL_OK = {0, 3, 10, 11, 25, 30, 47, 48, 102, 103, 104, 105, 106}  # NONE, REL32, THM_CALL, THM_JUMP...


def crc32(b):
    return zlib.crc32(b) & 0xFFFFFFFF


def align(v, a):
    return (v + a - 1) & ~(a - 1)


# ---------------------------------------------------------------- A8R1
def build_engine(elf_path, out_path, entry_sym, cmd_sym, init_sym=None, sect_type=1, sect_off=0x2000):
    if ELFFile is None:
        sys.exit("pyelftools missing: pip install pyelftools")
    f = open(elf_path, 'rb')
    elf = ELFFile(f)

    img_secs, s0_secs = [], []
    for s in elf.iter_sections():
        if not (s['sh_flags'] & 2):      # SHF_ALLOC
            continue
        if s['sh_size'] == 0:
            continue
        (s0_secs if s['sh_addr'] >= SECT_BASE else img_secs).append(s)

    # code image (address 0..)
    img_end = max((s['sh_addr'] + s['sh_size'] for s in img_secs), default=0)
    image = bytearray(align(img_end, 4))
    for s in img_secs:
        if s['sh_type'] == 'SHT_NOBITS':
            sys.exit(f"NOBITS section {s.name} in the code image is not allowed")
        image[s['sh_addr']:s['sh_addr'] + s['sh_size']] = s.data()

    # section 0 (.data + .bss)
    s0_end = max((s['sh_addr'] + s['sh_size'] for s in s0_secs), default=SECT_BASE)
    s0_size = align(s0_end - SECT_BASE, 4)
    init = bytearray()
    for s in sorted(s0_secs, key=lambda x: x['sh_addr']):
        if s['sh_type'] != 'SHT_NOBITS':
            o = s['sh_addr'] - SECT_BASE
            if len(init) < o + s['sh_size']:
                init.extend(b'\0' * (o + s['sh_size'] - len(init)))
            init[o:o + s['sh_size']] = s.data()
    for s in s0_secs:  # NOBITS must not lie in front of initialised data
        if s['sh_type'] == 'SHT_NOBITS' and s['sh_addr'] - SECT_BASE < len(init):
            sys.exit(".bss lies in front of .data — fix the linker script order")
    if s0_size > 0x2000:
        sys.exit(f"globals too large: {s0_size:#x} > 0x2000 (VM limit)")

    def region_of(addr):
        if addr < SECT_BASE:
            return 0, addr
        if SECT_BASE <= addr < SECT_BASE + SECT_STRIDE:
            return 1, addr - SECT_BASE
        raise ValueError(f"address {addr:#x} outside image/section 0")

    # relocations
    relocs = {}
    for rs in elf.iter_sections():
        if not isinstance(rs, RelocationSection):
            continue
        tgt = elf.get_section(rs['sh_info'])
        if not (tgt['sh_flags'] & 2):
            continue
        for r in rs.iter_relocations():
            t = r['r_info_type']
            loc = r['r_offset']                         # final virtual address (lld --emit-relocs)
            if t in (R_ARM_ABS32, R_ARM_TARGET1):
                lk, lo = region_of(loc)
                buf = image if lk == 0 else init
                if lk == 1 and lo + 4 > len(init):
                    sys.exit(f"relocation in uninitialised memory at {loc:#x}")
                val = struct.unpack_from('<I', buf, lo)[0]
                tk, ta = region_of(val & ~1 if False else val)
                if ta >= (1 << 24):
                    sys.exit("addend too large")
                struct.pack_into('<I', buf, lo, ta)        # word = addend
                relocs[(lk << 24) | lo] = (tk << 24) | ta
            elif t in PC_REL_OK:
                sym = elf.get_section(rs['sh_link']).get_symbol(r['r_info_sym'])
                if t in (3,) and sym is not None:
                    a = region_of(loc)[0]
                    b = region_of(sym['st_value'])[0] if sym['st_value'] else a
                    if a != b:
                        sys.exit(f"PC-relative reference across regions at {loc:#x}")
            else:
                sys.exit(f"unsupported relocation type {t} at {loc:#x}")

    syms = {}
    st = elf.get_section_by_name('.symtab')
    for s in st.iter_symbols():
        syms[s.name] = s['st_value']

    def sym(n, required=True):
        if n is None:
            return 0
        if n not in syms:
            if required:
                sys.exit(f"symbol {n} missing")
            return 0
        v = syms[n]
        if not (v & 1):
            sys.exit(f"{n} is not a Thumb function")
        return v

    entry = sym(entry_sym)
    cmd = sym(cmd_sym, required=False) if cmd_sym else 0
    initf = sym(init_sym, required=False) if init_sym else 0
    if (cmd != 0) == (initf != 0):
        sys.exit("exactly one of command handler (+0x1C) or init (+0x20) must be set")

    n_sect = 1 if s0_size else 0
    data_off = HDR_R + len(image)
    init_pad = align(len(init), 4)
    reloc_off = data_off + init_pad
    rel = sorted(relocs.items())
    rel_blob = b''.join(struct.pack('<II', w, t) for w, t in rel)
    file_size = reloc_off + len(rel_blob)

    hdr = bytearray(HDR_R)
    struct.pack_into('<16I', hdr, 0,
                     A8R1, 1, file_size, 0, HDR_R, len(image), entry, cmd, initf,
                     reloc_off, len(rel), n_sect, 0, 0, 0, 0)
    if n_sect:
        struct.pack_into('<7I', hdr, 0x40,
                         sect_type, sect_off, s0_size, len(init), data_off,
                         SECT_BASE, crc32(bytes(init)) if init else 0)
    body = bytes(image) + bytes(init) + b'\0' * (init_pad - len(init)) + rel_blob
    struct.pack_into('<I', hdr, 0x0C, crc32(body))
    struct.pack_into('<I', hdr, 0x34, crc32(bytes(hdr)))   # field 0x34 is still 0
    out = bytes(hdr) + body
    open(out_path, 'wb').write(out)
    print(f"A8R1 {out_path}: image {len(image):#x}, globals {s0_size:#x} (init {len(init):#x}), "
          f"{len(rel)} relocs, entry {entry:#x}, command {cmd:#x}, {len(out)} bytes")
    return out


# ---------------------------------------------------------------- A8P1
def build_package(out_path, members, pid, title, profile_fields=(1, 0, 0xFFFFFFFF, 0, 2)):
    """members: list of (name, bytes). profile_fields = header +0x1C..+0x2C.
    Default = values of GGVM/Tritari (VM model)."""
    n = len(members)
    pos = align(0x80 + n * 0x80, 0x200)
    dirb = bytearray()
    blobs = bytearray()
    for name, data in members:
        e = bytearray(0x80)
        nb = name.encode()[:63]
        e[:len(nb)] = nb
        struct.pack_into('<5I', e, 64, 0, len(data), pos + len(blobs), len(data), crc32(data))
        dirb += e
        blobs += data
        blobs += b'\0' * (align(len(blobs), 0x200) - len(blobs))
    # the last member is not padded (as in GGVM: file_size = offset + size)
    last_len = len(members[-1][1])
    blobs = blobs[:len(blobs) - (align(last_len, 0x200) - last_len)] if last_len % 0x200 else blobs
    gap = pos - (0x80 + n * 0x80)
    body = bytes(dirb) + b'\0' * gap + bytes(blobs)
    hdr = bytearray(0x80)
    struct.pack_into('<12I', hdr, 0, A8P1, 1, 0x80 + len(body), 0, 0x80, n, 0x80, *profile_fields)
    idb = pid.encode()[:23]
    hdr[0x40:0x40 + len(idb)] = idb
    tb = title.encode()[:39]
    hdr[0x58:0x58 + len(tb)] = tb
    struct.pack_into('<I', hdr, 0x0C, crc32(body))
    struct.pack_into('<I', hdr, 0x30, crc32(bytes(hdr)))
    out = bytes(hdr) + body
    open(out_path, 'wb').write(out)
    print(f"A8P1 {out_path}: {n} members, {len(out)} bytes")
    return out


# ---------------------------------------------------------------- Info/Check
def check_a8r1(e, verbose=True):
    """Re-implements the checks of the firmware loader (0x1000ABD4) for the VM model."""
    err = []
    h = struct.unpack_from('<16I', e, 0)
    magic, ver, fsize, crc, hs, isz, entry, cmd, initf, roff, rcnt, ns, flags, hcrc, pre, z = h
    if magic != A8R1 or ver != 1: err.append("magic/version")
    if fsize != len(e): err.append("file size")
    if hs != 0x200: err.append("header size")
    if isz == 0 or isz & 3 or isz > fsize - 0x200: err.append("image size")
    if not (entry & 1) or entry >= isz: err.append("entry")
    if (cmd != 0) == (initf != 0): err.append("exactly one of +0x1C/+0x20")
    for v in (cmd, initf, pre):
        if v and (not (v & 1) or v >= isz): err.append(f"function offset {v:#x}")
    if ns > 8: err.append("section count")
    if flags & ~1: err.append("flags")
    if pre == 0 and (flags & 1): err.append("flags bit0 requires pre_fn (+0x38)")
    if e[0x3C:0x40] != b'\0\0\0\0': err.append("bytes 0x3C-0x3F")
    hz = bytearray(e[:0x200]); hz[0x34:0x38] = b'\0' * 4
    if crc32(bytes(hz)) != hcrc: err.append("header CRC")
    pos = 0x200 + isz
    sizes = [isz]
    for i in range(ns):
        typ, off, sz, init, doff, tok, scrc = struct.unpack_from('<7I', e, 0x40 + i * 0x28)
        if typ > 5: err.append(f"S{i} type")
        if sz == 0 or (sz | off) & 3: err.append(f"S{i} size/alignment")
        if init > sz: err.append(f"S{i} init>size")
        if doff != pos: err.append(f"S{i} data_off {doff:#x} != {pos:#x}")
        if tok != (i + 0x80) << 17: err.append(f"S{i} vtoken")
        if any(e[0x40 + i * 0x28 + 0x1C:0x40 + i * 0x28 + 0x28]): err.append(f"S{i} reserved")
        if typ > 1 and not (flags & 1): err.append(f"S{i} type>1 requires flags bit0")
        if typ == 1 and not (flags & 1) and not (0x2000 <= off and off + sz <= 0x4000):
            err.append(f"S{i} type 1 must lie in 0x2000..0x4000")
        if init and crc32(e[doff:doff + init]) != scrc: err.append(f"S{i} CRC")
        pos += align(init, 4)
        sizes.append(sz)
    if any(e[0x40 + ns * 0x28:0x200]): err.append("header rest not zero")
    if roff != pos: err.append(f"reloc_off {roff:#x} != {pos:#x}")
    if rcnt * 8 != fsize - roff: err.append("reloc count")
    prev = -1
    for i in range(rcnt):
        w, t = struct.unpack_from('<II', e, roff + i * 8)
        wk, wo, tk, ta = w >> 24, w & 0xFFFFFF, t >> 24, t & 0xFFFFFF
        if wk > ns or tk > ns: err.append(f"R{i} kind"); continue
        if w & 3: err.append(f"R{i} alignment")
        if wo + 4 > sizes[wk]: err.append(f"R{i} location outside")
        if ta > sizes[tk]: err.append(f"R{i} target outside")
        if w <= prev: err.append(f"R{i} not ascending")
        prev = w
        if wk == 0:
            word = struct.unpack_from('<I', e, 0x200 + wo)[0]
        else:
            d = struct.unpack_from('<7I', e, 0x40 + (wk - 1) * 0x28)
            word = struct.unpack_from('<I', e, d[4] + wo)[0]
        if word != ta: err.append(f"R{i} word {word:#x} != addend {ta:#x}")
    if crc32(e[0x200:]) != crc: err.append("file CRC")
    if verbose:
        print(f"  A8R1 check: {'OK' if not err else 'ERRORS: ' + ', '.join(err)}")
    return err


def info(path):
    d = open(path, 'rb').read()
    m = struct.unpack_from('<I', d, 0)[0]
    if m == A8P1:
        h = struct.unpack_from('<13I', d, 0)
        print(f"A8P1 v{h[1]} size {h[2]:#x} entries {h[5]} fields+1C..2C {[hex(x) for x in h[7:12]]}")
        print(f"  id {d[0x40:0x58].split(b'\0')[0]} title {d[0x58:0x80].split(b'\0')[0]}")
        ok = crc32(d[0x80:]) == h[3]
        hz = bytearray(d[:0x80]); hz[0x30:0x34] = b'\0' * 4
        ok2 = crc32(bytes(hz)) == h[12]
        print(f"  CRC body {'OK' if ok else 'BAD'}, header {'OK' if ok2 else 'BAD'}")
        for i in range(h[5]):
            o = 0x80 + i * 0x80
            name = d[o:o + 64].split(b'\0')[0].decode()
            fl, sz, off, ssz, c = struct.unpack_from('<5I', d, o + 64)
            good = crc32(d[off:off + sz]) == c
            print(f"  {name:16s} off {off:#8x} size {sz:#8x} CRC {'OK' if good else 'BAD'}")
            if d[off:off + 4] == b'A8R1':
                check_a8r1(d[off:off + sz])
    elif m == A8R1:
        h = struct.unpack_from('<16I', d, 0)
        print("A8R1", [hex(x) for x in h])
        check_a8r1(d)
    else:
        print("unknown format")


def main():
    ap = argparse.ArgumentParser()
    sp = ap.add_subparsers(dest='cmd', required=True)
    a = sp.add_parser('engine'); a.add_argument('elf'); a.add_argument('out')
    a.add_argument('--entry', default='a8_entry'); a.add_argument('--command', default='a8_command')
    p = sp.add_parser('package'); p.add_argument('out')
    p.add_argument('--client', required=True); p.add_argument('--engine', required=True)
    p.add_argument('--id', default='A8HELLO'); p.add_argument('--title', default='A8Pico-CPM Hello (A8R1 test)')
    p.add_argument('--extra', action='append', default=[])
    i = sp.add_parser('info'); i.add_argument('file')
    ar = ap.parse_args()
    if ar.cmd == 'engine':
        out = build_engine(ar.elf, ar.out, ar.entry, ar.command)
        if check_a8r1(out):
            sys.exit(1)
    elif ar.cmd == 'package':
        cl = open(ar.client, 'rb').read()
        if len(cl) != 0x2000:
            sys.exit("client.bin must be exactly 8 KB")
        mem = [('client.bin', cl), ('engine.a8r', open(ar.engine, 'rb').read())]
        for x in ar.extra:
            n, fn = x.split('=', 1)
            mem.append((n, open(fn, 'rb').read()))
        build_package(ar.out, mem, ar.id, ar.title)
        info(ar.out)
    else:
        info(ar.file)


if __name__ == '__main__':
    main()
