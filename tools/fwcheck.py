#!/usr/bin/env python3
"""
fwcheck.py — runs the A8R1 validation function of the original firmware in the
Unicorn emulator against an engine, then simulates the engine itself.

  fwcheck.py <firmware.bin|.uf2> <file.MPE|engine.a8r> [--run]

firmware: A8PicoCart-MPE (1.6.39: validator at 0x1000ABD4). In other versions the
validator is found automatically (functions with literal 'A8R1', test with a
corrupted copy). Note: runtime assumptions (descriptor, bus) are NOT re-checked.
--run: relocates the engine like the firmware, calls a8_entry(desc) and then the
       command handler with commands 0x10/0x11/0x12, and prints the reply page.
"""
import struct, sys, zlib
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_HOOK_CODE
from unicorn.arm_const import *

VALIDATOR = 0x1000ABD4
FLASH = 0x10000000
RAM = 0x20000000
CB_ADDR = 0x20030000          # read callback (Python hook)
STOP = 0x20030010             # return address -> emu_stop
CTX = 0x20031000              # loader context (0x8C*2 bytes)
REGIONS = 0x20032000          # region table: 6 x {base,size}
HDRBUF = 0x20033000
STACK_TOP = 0x2003F000
ENGINE_BASE = 0x10080000
ROMTAB = 0x20009DE0           # bootrom function table (memset, memcpy, ...)
ROMSTUBS = 0x20030100
# Engine memory map as measured on hardware (1.6.56). The globals (region 1) and the
# 8 KB pages lie OUTSIDE the 80 KB work RAM, so the engine may use all of it.
WORK_BASE, WORK_SIZE = 0x2000A220, 0x14000
REGION1 = 0x20003BC0          # globals at +0x2000
PAGES8K = (0x20026220, 0x20028220)   # bank 0/1 = work base + (bank + 14) * 8 KB
DESC, DESC_SIZE = 0x2003B6D8, 0xB4
D5XX = 0x2003BF80
TIMER = 0x40054000            # RP2040 timer, TIMERAWL at +0x28


def load_fw(path):
    d = open(path, 'rb').read()
    if d[:4] == b'UF2\n':
        out = {}
        for i in range(0, len(d), 512):
            b = d[i:i + 512]
            m0, m1, fl, addr, sz = struct.unpack_from('<5I', b)
            if m0 == 0x0A324655:
                out[addr] = b[32:32 + sz]
        lo = min(out); hi = max(a + len(v) for a, v in out.items())
        img = bytearray(b'\xff' * (hi - lo))
        for a, v in out.items():
            img[a - lo:a - lo + len(v)] = v
        return bytes(img)
    return d


def extract_engine(d):
    if d[:4] == b'A8P1':
        n = struct.unpack_from('<I', d, 0x14)[0]
        for i in range(n):
            o = 0x80 + i * 0x80
            fl, sz, off, ssz, c = struct.unpack_from('<5I', d, o + 64)
            if d[off:off + 4] == b'A8R1':
                return d[off:off + sz]
        sys.exit("no A8R1 in package")
    return d


def make_uc(fw):
    uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
    uc.mem_map(FLASH, 0x100000)
    uc.mem_write(FLASH, fw)
    uc.mem_map(RAM, 0x42000)
    uc.mem_map(TIMER, 0x1000)                # plain memory: time stands still
    uc.mem_write(CB_ADDR, b'\x70\x47' * 8)   # bx lr
    uc.mem_write(STOP, b'\x00\xbf' * 4)      # nop
    # The firmware calls memset/memcpy through a bootrom pointer table in RAM
    # (1.6.39: 0x20009DE0, 1.6.56: 0x20009C90). Found via the SDK stub
    # "ldr r3,[pc,#4]; ldr r3,[r3,#k]; bx r3"; the table used by memset is the one
    # referenced by the last stub of this kind (aeabi_mem* wrapper).
    uc.mem_write(ROMSTUBS, b'\x70\x47' * 16)
    uc.mem_write(find_romtab(fw), b''.join(struct.pack('<I', (ROMSTUBS + 4 * i) | 1) for i in range(8)))
    uc.hook_add(UC_HOOK_CODE, _rom_hook, begin=ROMSTUBS, end=ROMSTUBS + 0x20)
    return uc


def find_romtab(fw):
    tabs = []
    i = 0
    while True:
        i = fw.find(bytes.fromhex('014b1b681847'), i)
        if i < 0:
            break
        tabs.append(struct.unpack_from('<I', fw, ((i + 4) & ~3) + 4)[0])
        i += 2
    return tabs[-1] if tabs else ROMTAB


def _rom_hook(uc, addr, size, _):
    i = (addr - ROMSTUBS) // 4
    r0, r1, r2 = (uc.reg_read(r) for r in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2))
    if i == 0:      # memset(dst, val, n)
        uc.mem_write(r0, bytes([r1 & 0xFF]) * r2)
    elif i == 1:    # memcpy(dst, src, n)
        uc.mem_write(r0, bytes(uc.mem_read(r1, r2)))
    else:
        raise RuntimeError(f"bootrom function #{i} not emulated")


def bl_targets(fw):
    t = set()
    for i in range(0, len(fw) - 4, 2):
        h1, h2 = struct.unpack_from('<HH', fw, i)
        if (h1 & 0xF800) == 0xF000 and (h2 & 0xD000) == 0xD000:
            S = (h1 >> 10) & 1; J1 = (h2 >> 13) & 1; J2 = (h2 >> 11) & 1
            off = (S << 24) | ((1 - (J1 ^ S)) << 23) | ((1 - (J2 ^ S)) << 22) | ((h1 & 0x3FF) << 12) | ((h2 & 0x7FF) << 1)
            if S: off -= 1 << 25
            t.add(i + 4 + off)
    return t


def find_validator(fw):
    """Finds the A8R1 validator in any firmware version: functions that load the
    literal 'A8R1' (0x31523841); start = nearest BL target before it."""
    magic = struct.pack('<I', 0x31523841)
    targets = sorted(bl_targets(fw))
    cands = []
    i = 0
    while True:
        i = fw.find(magic, i)
        if i < 0:
            break
        if i % 4 == 0:
            for r in range(max(0, i - 1024), i, 2):
                h = struct.unpack_from('<H', fw, r)[0]
                if (h >> 11) == 0b01001 and ((r + 4) & ~3) + (h & 0xFF) * 4 == i:
                    starts = [t for t in targets if t <= r]
                    if starts:
                        cands.append(FLASH + starts[-1])
        i += 1
    return sorted(set(cands))


def pick_validator(fw, eng):
    """Tries all candidates: the validator accepts the engine and rejects a corrupted copy."""
    bad = bytearray(eng); bad[0x200] ^= 0xFF
    for c in find_validator(fw):
        try:
            if run_validator(fw, eng, c)[0] == 1 and run_validator(fw, bytes(bad), c)[0] == 0:
                return c
        except Exception:
            continue
    return None


def run_validator(fw, eng, validator=None):
    validator = validator or VALIDATOR
    uc = make_uc(fw)
    calls = []

    def hook(uc, addr, size, _):
        if addr == CB_ADDR:
            off, buf, ln = uc.reg_read(UC_ARM_REG_R1), uc.reg_read(UC_ARM_REG_R2), uc.reg_read(UC_ARM_REG_R3)
            ok = off + ln <= len(eng)
            if ok:
                uc.mem_write(buf, eng[off:off + ln])
            calls.append((off, ln))
            uc.reg_write(UC_ARM_REG_R0, 1 if ok else 0)
        elif addr == STOP:
            uc.emu_stop()
    uc.hook_add(UC_HOOK_CODE, hook)
    regions = b''.join(struct.pack('<II', 0x20010000, 0x10000) for _ in range(6))
    uc.mem_write(REGIONS, regions)
    sp = STACK_TOP - 0x40
    uc.mem_write(sp, struct.pack('<I', REGIONS))      # 5th argument on the stack
    uc.reg_write(UC_ARM_REG_SP, sp)
    uc.reg_write(UC_ARM_REG_R0, CTX)
    uc.reg_write(UC_ARM_REG_R1, CB_ADDR | 1)
    uc.reg_write(UC_ARM_REG_R2, 0x1234)               # cookie
    uc.reg_write(UC_ARM_REG_R3, len(eng))
    uc.reg_write(UC_ARM_REG_LR, STOP | 1)
    uc.emu_start(validator | 1, STOP, count=20_000_000)
    r0 = uc.reg_read(UC_ARM_REG_R0)
    return r0, len(calls)


def relocate(eng, sect_bases):
    """Like the firmware: image at ENGINE_BASE+0x200, patch relocs."""
    h = struct.unpack_from('<16I', eng, 0)
    isz, roff, rcnt, ns = h[5], h[9], h[10], h[11]
    image = bytearray(eng[0x200:0x200 + isz])
    secs = []
    for i in range(ns):
        typ, off, sz, init, doff, tok, c = struct.unpack_from('<7I', eng, 0x40 + i * 0x28)
        data = bytearray(sz)
        data[:init] = eng[doff:doff + init]
        secs.append((sect_bases[typ] + off, data))
    bases = [ENGINE_BASE + 0x200] + [b for b, _ in secs]
    bufs = [image] + [d for _, d in secs]
    for i in range(rcnt):
        w, t = struct.unpack_from('<II', eng, roff + i * 8)
        struct.pack_into('<I', bufs[w >> 24], w & 0xFFFFFF, bases[t >> 24] + (t & 0xFFFFFF))
    return h, image, secs


def sect_bases():
    """Region bases for relocate(); the VM model only allows type 1."""
    return {1: REGION1}


def make_desc():
    dd = bytearray(DESC_SIZE)
    struct.pack_into('<4I', dd, 0, 1, DESC_SIZE, 0, 2)
    struct.pack_into('<2I', dd, 0x20, WORK_BASE, WORK_SIZE)
    struct.pack_into('<I', dd, 0x5C, D5XX)
    return bytes(dd)


def run_engine(fw, eng):
    uc = make_uc(fw)
    h, image, secs = relocate(eng, sect_bases())
    uc.mem_write(ENGINE_BASE + 0x200, bytes(image))
    for b, d in secs:
        uc.mem_write(b, bytes(d))
    uc.hook_add(UC_HOOK_CODE, lambda uc, a, s, _: uc.emu_stop() if a == STOP else None)

    uc.mem_write(DESC, make_desc())

    def call(fn, *args):
        regs = [UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3]
        sp = STACK_TOP - 0x100
        if len(args) > 4:
            uc.mem_write(sp, struct.pack('<I', args[4]))
        for r, v in zip(regs, args[:4]):
            uc.reg_write(r, v)
        uc.reg_write(UC_ARM_REG_SP, sp)
        uc.reg_write(UC_ARM_REG_LR, STOP | 1)
        uc.emu_start(ENGINE_BASE + 0x200 + fn, STOP, count=2_000_000)
        return uc.reg_read(UC_ARM_REG_R0)

    entry, cmdfn = h[6], h[7]
    print(f"  a8_entry(desc) -> {call(entry, DESC)}")
    page, args = 0x2003C1AC, 0x20039000
    uc.mem_write(args, bytes(range(1, 16)))
    for c in (0x20, 0x21, 0x20, 0x55):
        uc.mem_write(page, b'\0' * 256)
        st = call(cmdfn, c, args, PAGES8K[1], page, 0)
        p = bytes(uc.mem_read(page + 2, 126))
        print(f"  cmd {c:#04x} -> status {st:#04x}")
        if c == 0x20:
            print("     $A000: |" + bytes(uc.mem_read(PAGES8K[1], 80)).decode('ascii', 'replace') + "|")
            for i in range(0, 126, 32):
                print("     |" + p[i:i + 32].decode('ascii', 'replace') + "|")
        elif st == 2:
            print("     " + p[:32].hex(' '))


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    fw = load_fw(sys.argv[1])
    eng = extract_engine(open(sys.argv[2], 'rb').read())
    v = VALIDATOR
    try:
        known = run_validator(fw, eng, v)[0] in (0, 1) and fw[v - FLASH:v - FLASH + 2] != b'\xff\xff'
    except Exception:
        known = False
    ver = next((t for t in __import__('re').findall(rb'1\.\d+\.\d+', fw)), b'?').decode()
    if not known or v not in find_validator(fw):
        v = pick_validator(fw, eng)
        if v is None:
            sys.exit(f"firmware {ver}: no A8R1 validator found — format changed?")
    ok, n = run_validator(fw, eng, v)
    print(f"firmware {ver}, validator 0x{v:08X}: {'ACCEPTED' if ok else 'REJECTED'} (r0={ok}, {n} read calls)")
    if '--run' in sys.argv:
        run_engine(fw, eng)
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
