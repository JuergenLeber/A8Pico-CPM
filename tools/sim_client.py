#!/usr/bin/env python3
"""
sim_client.py — end-to-end simulation without hardware:
  6502 client (py65) <-> mock A8PicoCart bus <-> ARM engine (Unicorn, relocated)

  sim_client.py <firmware.uf2> <PACKAGE.MPE> [--mode vm|fb] [--keys N]

Models the bus behaviour from firmware 1.6.39 (bus loop 0x10038164):
  vm: write $D5EF -> $D500=1 (busy), engine handler(cmd, args, page8k, page, 0),
      status -> $D500, page -> $D580-$D5FF
  fb: status/page -> cartridge window $A000 (page[0] is overwritten by the status)
At the end it prints the Atari text screen (40x24).
"""
import struct, sys
sys.path.insert(0, __import__('os').path.dirname(__file__))
import fwcheck as F
from py65.devices.mpu6502 import MPU
from py65.memory import ObservableMemory
from unicorn.arm_const import *


class Engine:
    def __init__(self, fw, eng):
        self.uc = F.make_uc(fw)
        h, image, secs = F.relocate(eng, {t: 0x2000A370 for t in range(6)})
        self.h = h
        self.uc.mem_write(F.ENGINE_BASE + 0x200, bytes(image))
        for b, d in secs:
            self.uc.mem_write(b, bytes(d))
        self.uc.hook_add(F.UC_HOOK_CODE, lambda uc, a, s, _: uc.emu_stop() if a == F.STOP else None)
        self.desc = 0x2003B80C
        self.D5 = 0x2003C0AC
        dd = bytearray(0xAC)
        struct.pack_into('<4I', dd, 0, 1, 0xAC, 0, 2)
        struct.pack_into('<2I', dd, 0x20, 0x2000A370, 0x14000)
        struct.pack_into('<I', dd, 0x5C, self.D5)
        self.uc.mem_write(self.desc, bytes(dd))
        assert self.call(h[6], self.desc) == 1, "a8_entry failed"

    def call(self, fn, *a):
        uc = self.uc
        sp = F.STACK_TOP - 0x100
        if len(a) > 4:
            uc.mem_write(sp, struct.pack('<I', a[4]))
        for r, v in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), a[:4]):
            uc.reg_write(r, v)
        uc.reg_write(UC_ARM_REG_SP, sp)
        uc.reg_write(UC_ARM_REG_LR, F.STOP | 1)
        uc.emu_start(F.ENGINE_BASE + 0x200 + fn, F.STOP, count=2_000_000)
        return uc.reg_read(UC_ARM_REG_R0) & 0xFF

    def command(self, cmd, args, d5):
        page, argp = 0x2003C1AC, 0x20039000
        self.uc.mem_write(argp, bytes(args))
        self.uc.mem_write(page, b'\0' * 256)
        self.uc.mem_write(0x20020000, b'\0' * 0x2000)
        self.uc.mem_write(self.D5, bytes(d5))
        st = self.call(self.h[7], cmd, argp, 0x20020000, page, 0)
        return (st, bytes(self.uc.mem_read(page, 256)), bytearray(self.uc.mem_read(self.D5, 256)),
                bytes(self.uc.mem_read(0x20020000, 0x2000)))


def main():
    fw = F.load_fw(sys.argv[1])
    pkg = open(sys.argv[2], 'rb').read()
    mode = 'fb' if '--mode' in sys.argv and sys.argv[sys.argv.index('--mode') + 1] == 'fb' else 'vm'
    keys = int(sys.argv[sys.argv.index('--keys') + 1]) if '--keys' in sys.argv else 1
    # extract client + engine
    n = struct.unpack_from('<I', pkg, 0x14)[0]
    members = {}
    for i in range(n):
        o = 0x80 + i * 0x80
        name = pkg[o:o + 64].split(b'\0')[0].decode().lower()
        fl, sz, off, ssz, c = struct.unpack_from('<5I', pkg, o + 64)
        members[name] = pkg[off:off + sz]
    eng = Engine(fw, members['engine.a8r'])

    mem = ObservableMemory()
    mpu = MPU(memory=mem)
    client = members['client.bin']
    cart = bytearray(client)                 # contents of the $A000 window
    d5 = bytearray(256)
    args = bytearray(15)
    log = []
    state = {'key_until': 0, 'keys_left': keys, 'responses': 0, 'cart_buf': False,
             'busmode': 1, 'bank': 0, 'buf60': bytes(1024)}

    def rd_cart(addr):
        return cart[addr - 0xA000]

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
                # $A000 window = 8 KB page, $D580.. = buf60 (banked); bank ^= 1
                d5[:] = nd5
                if st == 2:
                    if state['busmode'] == 2:           # window only from the 2nd reply on (measured)
                        cart[:] = p8k
                    state['busmode'] = 2
                    d5[1:] = page[1:]
                    d5[1] = state['bank']
                    state['bank'] ^= 1
                d5[0] = st
            else:
                cart[:] = b'\0' * 0x2000
                cart[:128] = page[:128]
                cart[0] = st

    def rd_skstat(addr):
        # key "pressed" for a while after every reply
        if state['keys_left'] and mpu.processorCycles < state['key_until']:
            return 0xFB
        return 0xFF

    mem.subscribe_to_read(range(0xA000, 0xC000), rd_cart)
    mem.subscribe_to_read(range(0xD500, 0xD600), rd_d5)
    mem.subscribe_to_write(range(0xD500, 0xD600), wr_d5)
    mem.subscribe_to_read([0xD20F], rd_skstat)

    # cartridge start: like the OS, jump via $BFFA
    mpu.pc = cart[0x1FFA] | (cart[0x1FFB] << 8)
    next_nmi = 30000
    last_resp = 0
    for step in range(4_000_000):
        mpu.step()
        if mpu.processorCycles >= next_nmi:
            next_nmi += 29868                 # ~1 frame PAL
            if mem[0xD40E] & 0x40 and mem[0xFFFA] | mem[0xFFFB]:
                # NMI: push PC/P, jump via $FFFA
                pc = mpu.pc
                mpu.stPush(pc >> 8); mpu.stPush(pc & 0xFF); mpu.stPush(mpu.p & ~0x10)
                mpu.p |= 0x04
                mpu.pc = mem[0xFFFA] | (mem[0xFFFB] << 8)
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

    # render screen
    scr = 0x7400
    def i2a(c):
        c &= 0x7F
        if c < 0x40: return chr(c + 0x20)
        if c < 0x60: return chr(c - 0x40) if c - 0x40 >= 0x20 else '.'
        return chr(c)
    print(f"mode {mode}, commands: " + ", ".join(f"{c:#04x}->{s if isinstance(s, str) else hex(s)}" for c, s in log))
    print("+" + "-" * 40 + "+")
    for r in range(24):
        print("|" + "".join(i2a(mem[scr + r * 40 + x]) for x in range(40)) + "|")
    print("+" + "-" * 40 + "+")


if __name__ == '__main__':
    main()
