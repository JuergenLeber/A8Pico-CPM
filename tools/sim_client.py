#!/usr/bin/env python3
"""
sim_client.py — end-to-end simulation without hardware:
  6502 client (py65) <-> mock A8PicoCart bus <-> ARM engine (Unicorn, relocated)

  sim_client.py <firmware.uf2> <PACKAGE.MPE> [--mode vm|fb] [--keys N]
  sim_client.py <firmware.uf2> <PACKAGE.MPE> --type "text\\n" [--expect "text"] [--png FILE]
                [--store DIR] [--fail N] [--no-services]
      types the text on the simulated keyboard (after a start-up phase; \\p = pause), ends when
      everything has been typed and checks that the screen contains --expect.
      \\x81-\\x8a = F1-F10, \\u2191 \\u2193 \\u2190 \\u2192 = cursor keys.
      --png saves the bitmap of an ANTIC mode F screen.
      --store keeps the files of the simulated cartridge storage in a host folder.
      --fail N: writing to the storage fails after N successful writes.

Models the bus behaviour from firmware 1.6.39 (bus loop 0x10038164):
  vm: write $D5EF -> $D500=1 (busy), engine handler(cmd, args, page8k, page, 0),
      status -> $D500, page -> $D580-$D5FF
  fb: status/page -> cartridge window $A000 (page[0] is overwritten by the status)
At the end it prints the Atari text screen (40x24).
"""
import os, re, struct, sys, zlib
sys.path.insert(0, __import__('os').path.dirname(__file__))
import fwcheck as F
import simfs
from py65.devices.mpu6502 import MPU
from py65.memory import ObservableMemory
from unicorn import UC_HOOK_MEM_READ
from unicorn.arm_const import *


class Engine:
    def __init__(self, fw, eng, store=None, fail=None, services=True):
        self.uc = F.make_uc(fw)
        h, image, secs = F.relocate(eng, F.sect_bases())
        self.h = h
        self.uc.mem_write(F.ENGINE_BASE + 0x200, bytes(image))
        for b, d in secs:
            self.uc.mem_write(b, bytes(d))
        # emulation ends at the STOP address by itself ('until'); a hook on every
        # instruction would make the Z80 slices very slow
        self.time = 0
        self.uc.hook_add(UC_HOOK_MEM_READ, self.timer, begin=F.TIMER + 0x28, end=F.TIMER + 0x2B)
        self.D5 = F.D5XX
        self.bank = 1                        # the firmware starts with bank 1
        self.uc.mem_write(F.DESC, F.make_desc())
        self.fs = None
        if services and simfs.available(fw):
            self.fs = simfs.SimFS(self.uc, store, fail)
            self.uc.mem_write(F.DESC + 0xA4, struct.pack('<I', simfs.SERVICES))
        assert self.call(h[6], F.DESC) == 1, "a8_entry failed"

    def timer(self, uc, access, addr, size, value, _):
        """TIMERAWL: no real time here, every read advances it by 200 us."""
        self.time += 200
        uc.mem_write(F.TIMER + 0x28, struct.pack('<I', self.time & 0xFFFFFFFF))

    def call(self, fn, *a):
        uc = self.uc
        sp = F.STACK_TOP - 0x100
        if len(a) > 4:
            uc.mem_write(sp, struct.pack('<I', a[4]))
        for r, v in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), a[:4]):
            uc.reg_write(r, v)
        uc.reg_write(UC_ARM_REG_SP, sp)
        uc.reg_write(UC_ARM_REG_LR, F.STOP | 1)
        uc.emu_start(F.ENGINE_BASE + 0x200 + fn, F.STOP, timeout=10_000_000)
        if uc.reg_read(UC_ARM_REG_PC) & ~1 != F.STOP:
            sys.exit(f"engine function {fn:#x} did not return")
        return uc.reg_read(UC_ARM_REG_R0) & 0xFF

    def command(self, cmd, args, d5):
        page, argp, p8k = 0x2003C1AC, 0x20039000, F.PAGES8K[self.bank]
        self.uc.mem_write(argp, bytes(args))
        self.uc.mem_write(page, b'\0' * 256)
        self.uc.mem_write(self.D5, bytes(d5))
        st = self.call(self.h[7], cmd, argp, p8k, page, 0)
        if st == 2:
            self.bank ^= 1
        return (st, bytes(self.uc.mem_read(page, 256)), bytearray(self.uc.mem_read(self.D5, 256)),
                bytes(self.uc.mem_read(p8k, 0x2000)))


# KBCODE -> character without/with SHIFT (as on the Atari keyboard)
KEYS = {}
for base, row in ((0, "lj;\0\0k+*o\0pu\ni-=v\0c\0\0bxz4\x0036\x1b521, .n\0m/\0r\0ey\ttwq9\x0007\b8<>fhd\0\0gsa"),
                  (0x40, "LJ:\0\0K\\^O\0PU\0I_|V\0C\0\0BXZ$\0#&\0%\"![\0]N\0M?\0R\0EY\0TWQ(\0)'\0@\0\0FHD\0\0GSA")):
    assert len(row) == 64
    for code, ch in enumerate(row):
        if ch != '\0':
            KEYS.setdefault(ch, base | code)
for ch in 'abcdefghijklmnopqrstuvwxyz':      # CTRL + letter = \x01..\x1a (if no own key)
    KEYS.setdefault(chr(ord(ch) & 0x1F), 0x80 | KEYS[ch])


OPTION = 0x100                               # console key held down with the key
for ch, base in zip('{}~`', ',.-/'):
    KEYS[ch] = OPTION | KEYS[base]
for i, base in enumerate('1234567890'):      # \x81..\x8a = F1..F10
    KEYS[chr(0x81 + i)] = OPTION | KEYS[base]
for ch, base in zip('\u2191\u2193\u2190\u2192', '-=+*'):      # cursor keys
    KEYS[ch] = 0x80 | KEYS[base]


def bitmap_text(lines, png=None):
    """recognises the 4x8 characters of engine/font.h in a 320x192 bitmap"""
    if len(lines) != 192:
        sys.exit(f"display list has {len(lines)} mode F lines instead of 192")
    if png:
        raw = b''.join(b'\0' + bytes(l) for l in lines)
        chunk = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
        open(png, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>2I5B', 320, 192, 1, 0, 0, 0, 0))
                              + chunk(b'IDAT', zlib.compress(raw)) + chunk(b'IEND', b''))
    src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'engine', 'font.h')).read()
    glyphs = {}
    for i, g in enumerate(re.findall(r'"([0-7]{7})"', src)):
        cell = tuple(int(d) << 1 for d in g) + (0,)
        assert cell not in glyphs, f"characters {glyphs[cell]!r} and {chr(32 + i)!r} look the same"
        glyphs[cell] = chr(32 + i)
    glyphs.update({tuple(v ^ 15 for v in k): c for k, c in list(glyphs.items())})      # inverse
    return ["".join(glyphs.get(tuple(lines[r * 8 + y][x // 2] >> (0 if x & 1 else 4) & 15 for y in range(8)), '\u00bf')
                    for x in range(80)) for r in range(24)]


def main():
    fw = F.load_fw(sys.argv[1])
    pkg = open(sys.argv[2], 'rb').read()
    mode = 'fb' if '--mode' in sys.argv and sys.argv[sys.argv.index('--mode') + 1] == 'fb' else 'vm'
    keys = int(sys.argv[sys.argv.index('--keys') + 1]) if '--keys' in sys.argv else 1
    def opt(name):
        return sys.argv[sys.argv.index(name) + 1] if name in sys.argv else None
    text, expect = opt('--type'), opt('--expect')
    if text is not None:
        text = text.replace('\\p', '\\0' * 10).encode().decode('unicode_escape')   # \p = pause of 60 frames
    START, HOLD = 90, 6                     # frames: start-up phase, per key (half down, half up)
    # extract client + engine
    n = struct.unpack_from('<I', pkg, 0x14)[0]
    members = {}
    for i in range(n):
        o = 0x80 + i * 0x80
        name = pkg[o:o + 64].split(b'\0')[0].decode().lower()
        fl, sz, off, ssz, c = struct.unpack_from('<5I', pkg, o + 64)
        members[name] = pkg[off:off + sz]
    eng = Engine(fw, members['engine.a8r'], opt('--store'),
                 int(opt('--fail')) if opt('--fail') else None, '--no-services' not in sys.argv)

    mem = ObservableMemory()
    mpu = MPU(memory=mem)
    client = members['client.bin']
    # The window shows one of the two 8 KB pages. Bank 0 holds client.bin at the start and
    # stays selected until the client writes to $D500+bank; replies do not switch it.
    pages = [bytearray(client), bytearray(0x2000)]
    cart = pages[0]                          # fallback mode and start vector
    d5 = bytearray(256)
    args = bytearray(15)
    log = []
    state = {'key_until': 0, 'keys_left': keys, 'responses': 0, 'cart_buf': False,
             'busmode': 1, 'bank': 1, 'buf60': bytes(1024),
             'frame': 0, 'kb': 0, 'window': 0}

    def rd_cart(addr):
        if state['window'] is None:
            return 0xFF                       # cartridge off ($D580-$D5DF written)
        return pages[state['window']][addr - 0xA000]

    def rd_d5(addr):
        o = addr - 0xD500
        if mode == 'vm':
            if o >= 0x80 and state['busmode'] == 2:
                return state['buf60'][(args[12] & 7) * 128 + (o - 0x80)]
            return d5[o]
        return 0xD5                           # open bus

    def wr_d5(addr, val):
        o = addr - 0xD500
        if 0xE0 <= o <= 0xEE:
            args[o - 0xE0] = val
        elif o < 0x80 and mode == 'vm':
            state['window'] = o & 1           # bank 1 = page 1, all others = page 0
        elif o < 0xE0 or o > 0xEF:
            state['window'] = None
        elif o == 0xEF and val:
            if val in (0x12, 0x13, 0x14, 0x15):      # firmware intercepts these
                log.append((val, 'FW'))
                state['responses'] += 1
                d5[0] = 0x00
                return
            st, page, nd5, p8k = eng.command(val, args, d5)
            log.append((val, st))
            state['responses'] += 1
            if mode == 'vm':
                # firmware 1.6.56 as measured on hardware (19.12.2026):
                # status 2 -> bus mode 2, $D501..$D5FF = page[1..] with [1] = bank,
                # 8 KB page -> window bank [1], $D580.. = buf60 (banked); bank ^= 1
                d5[:] = nd5
                if st == 2:
                    pages[state['bank']][:] = p8k
                    state['busmode'] = 2
                    d5[1:] = page[1:]
                    d5[1] = state['bank']
                    state['bank'] ^= 1
                d5[0] = st
            else:
                cart[:] = b'\0' * 0x2000
                cart[:128] = page[:128]
                cart[0] = st

    def typed():
        """character whose key is down in the current frame, or None"""
        n = state['frame'] - START
        if n < 0 or n // HOLD >= len(text) or n % HOLD >= HOLD // 2:
            return None
        return text[n // HOLD] if text[n // HOLD] != '\0' else None

    def rd_kbcode(addr):
        ch = typed() if text is not None else None
        if ch is not None:
            state['kb'] = KEYS[ch] & 0xFF
        return state['kb']

    def rd_consol(addr):
        ch = typed() if text is not None else None
        return 3 if ch is not None and KEYS[ch] & OPTION else 7

    def rd_skstat(addr):
        if text is not None:
            return 0xFF if typed() is None else 0xFB
        # key "pressed" for a while after every reply
        if state['keys_left'] and mpu.processorCycles < state['key_until']:
            return 0xFB
        return 0xFF

    mem.subscribe_to_read(range(0xA000, 0xC000), rd_cart)
    mem.subscribe_to_read(range(0xD500, 0xD600), rd_d5)
    mem.subscribe_to_write(range(0xD500, 0xD600), wr_d5)
    mem.subscribe_to_read([0xD01F], rd_consol)
    mem.subscribe_to_read([0xD20F], rd_skstat)
    mem.subscribe_to_read([0xD209], rd_kbcode)

    # cartridge start: like the OS, jump via $BFFA
    mpu.pc = cart[0x1FFA] | (cart[0x1FFB] << 8)
    next_nmi = 30000
    last_resp = 0
    for step in range(4_000_000 if text is None else 40_000_000):
        mpu.step()
        if text is not None and state['frame'] > START + HOLD * len(text) + 5:
            break
        if mpu.processorCycles >= next_nmi:
            next_nmi += 29868                 # ~1 frame NTSC
            state['frame'] += 1
            if mem[0xD40E] & 0x40 and mem[0xFFFA] | mem[0xFFFB]:
                # NMI: push PC/P, jump via $FFFA
                pc = mpu.pc
                mpu.stPush(pc >> 8); mpu.stPush(pc & 0xFF); mpu.stPush(mpu.p & ~0x10)
                mpu.p |= 0x04
                mpu.pc = mem[0xFFFA] | (mem[0xFFFB] << 8)
        if text is not None:
            continue
        if state['responses'] != last_resp:
            last_resp = state['responses']
            if state['responses'] <= keys:
                state['key_until'] = mpu.processorCycles + 400000
            else:
                state['keys_left'] = 0
        if state['responses'] > keys and mpu.processorCycles > state.get('done_at', 1 << 60):
            break
        if state['responses'] > keys and 'done_at' not in state:
            state['done_at'] = mpu.processorCycles + 600000

    # walk the display list like ANTIC: address and mode of every mode line
    lines = []
    dl, scr = mem[0xD402] | mem[0xD403] << 8, 0
    while mem[dl] != 0x41 and len(lines) < 240:
        op = mem[dl]
        dl = dl & 0xFC00 | dl + 1 & 0x3FF
        if op & 0x0F < 2:
            continue
        if op & 0x40:
            scr = mem[dl] | mem[dl + 1] << 8
            dl += 2
        lines.append((op & 0x0F, scr))
        scr = scr & 0xF000 | scr + 40 & 0xFFF       # the address counter wraps at 4 KB
    if lines[0][0] == 15:
        rows = bitmap_text([[mem[a + x] for x in range(40)] for _, a in lines], opt('--png'))
    else:
        rows = None
    scr = lines[0][1]
    def i2a(c):
        c &= 0x7F
        if c < 0x40: return chr(c + 0x20)
        if c < 0x60: return chr(c - 0x40) if c - 0x40 >= 0x20 else '.'
        return chr(c)
    if text is None:
        print(f"mode {mode}, commands: " + ", ".join(f"{c:#04x}->{s if isinstance(s, str) else hex(s)}" for c, s in log))
    else:
        n2 = sum(s == 2 for _, s in log)
        bad = [(hex(c), s) for c, s in log if s not in (0, 2)]
        print(f"{state['frame']} frames, {len(log)} commands, {n2} with a new screen, errors: {bad or 'none'}, "
              f"screen at ${scr:04X} (speed figures are not real: simulated timer)")
        if eng.fs and eng.fs.log:
            print("storage: " + ", ".join(eng.fs.log))
    if rows is None:
        rows = ["".join(i2a(mem[scr + r * 40 + x]) for x in range(40)) for r in range(24)]
    print("+" + "-" * len(rows[0]) + "+")
    for r in rows:
        print("|" + r + "|")
    print("+" + "-" * len(rows[0]) + "+")
    if expect is not None and not any(expect in r for r in rows):
        sys.exit(f"expected text not on the screen: {expect!r}")


if __name__ == '__main__':
    main()
