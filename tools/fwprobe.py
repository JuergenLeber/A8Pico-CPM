#!/usr/bin/env python3
"""
fwprobe.py — quick compatibility check of a (new) A8PicoCart MPE firmware
against the interface reconstructed on 1.6.39.

  fwprobe.py <A8PicoCart-MPE.uf2> [engine.a8r|PACKAGE.MPE]

Looks for: version, package magics, A8R1 validator, services table
(version 1, size 0x78), bus interface (1, 0x1C, 0x4000, 0x400), VM interface (1, 0x30, ...),
known loader strings. With an engine: firmware validator test.
"""
import re, struct, sys, os
sys.path.insert(0, os.path.dirname(__file__))
import fwcheck as F

REF = {  # values in 1.6.39 (1.6.56: validator 0x1000FE14, services 0x1003A080,
         #  bus 0x1003A01C (size 0x20), VM 0x10043578/0x100495C4, descriptor 0x2003B6D8, size 0xB4)
    'validator': 0x1000ABD4, 'services': 0x10032554, 'bus_if': 0x100324F8,
    'vm_if': [0x1003BB58, 0x10041BA4],
}


def main():
    fw = F.load_fw(sys.argv[1])
    B = F.FLASH
    vers = sorted(set(m.decode() for m in re.findall(rb'\b1\.\d+\.\d+\b', fw)))
    print(f"image {len(fw):#x} bytes, version strings: {', '.join(vers[:6])}")
    for m in [b'A8P1', b'A8R1', b'A8L1', b'A8V1', b'A8E1', b'A8X1', b'A8H2', b'HAPP']:
        print(f"  magic {m.decode()}: {'yes' if m in fw else 'MISSING'}")
    for s in [b'MPE executable/read/ABI error', b'package-init-ok', b'/SYS/MPEWORK.BIN', b'/A8X1CACHE.DAT']:
        print(f"  string {s.decode()!r}: {'yes' if s in fw else 'missing'}")
    vs = F.find_validator(fw)
    print(f"  validator candidates: {[hex(v) for v in vs]} (1.6.39: {REF['validator']:#x})")
    isf = lambda x: B <= x < B + len(fw) and x & 1
    svc, bus, vm = [], [], []
    for o in range(0, len(fw) - 0x40, 4):
        w = struct.unpack_from('<12I', fw, o)
        if w[0] == 1 and w[1] == 0x78 and isf(w[4]) and isf(w[5]): svc.append(B + o)
        if w[0] == 1 and w[1] in (0x1C, 0x20) and w[2:4] == (0x4000, 0x400) and isf(w[4]): bus.append(B + o)
        if w[0] == 1 and w[1] == 0x30 and w[3] == 0x14000 and isf(w[4]): vm.append(B + o)
    print(f"  services table (1,0x78): {[hex(x) for x in svc]} (1.6.39: {REF['services']:#x})")
    print(f"  bus interface (1,0x1C/0x20,0x4000,0x400): {[hex(x) for x in bus]} (1.6.39: {REF['bus_if']:#x})")
    print(f"  VM interface (1,0x30,..,0x14000): {[hex(x) for x in vm]} (1.6.39: {[hex(x) for x in REF['vm_if']]})")
    if len(sys.argv) > 2:
        eng = F.extract_engine(open(sys.argv[2], 'rb').read())
        v = F.pick_validator(fw, eng)
        if v is None:
            print("  engine: NO validator accepts it — format probably changed")
        else:
            print(f"  engine: accepted by validator {v:#x}")
    print("Note: offsets inside the descriptor and the $D5xx protocol are not checked here;"
          " that requires a hardware test or disassembly (tools/re/).")


if __name__ == '__main__':
    main()
