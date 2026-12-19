#!/usr/bin/env python3
"""
asm80.py — small 8080 assembler for the CP/M programs in cpm/

  asm80.py <in.asm> <out.com>

Understands the syntax of Digital Research's ASM.COM as far as it is needed here: one
statement per line, labels with a colon, ORG, EQU, DB, DW, DS, END, expressions with + and -
(numbers with suffix H, 'text', $). The sources can also be assembled with ASM and LOAD.
"""
import re, sys

REG = {r: i for i, r in enumerate('BCDEHLMA')}
PAIR = {'B': 0, 'D': 1, 'H': 2, 'SP': 3, 'PSW': 3}
COND = {c: i for i, c in enumerate(('NZ', 'Z', 'NC', 'C', 'PO', 'PE', 'P', 'M'))}
PLAIN = dict(NOP=0x00, RLC=0x07, RRC=0x0F, RAL=0x17, RAR=0x1F, DAA=0x27, CMA=0x2F, STC=0x37,
             CMC=0x3F, HLT=0x76, RET=0xC9, PCHL=0xE9, SPHL=0xF9, XTHL=0xE3, XCHG=0xEB, DI=0xF3, EI=0xFB)
ALU = {m: i for i, m in enumerate(('ADD', 'ADC', 'SUB', 'SBB', 'ANA', 'XRA', 'ORA', 'CMP'))}
ALUI = {m: i for i, m in enumerate(('ADI', 'ACI', 'SUI', 'SBI', 'ANI', 'XRI', 'ORI', 'CPI'))}
WORD = dict(SHLD=0x22, LHLD=0x2A, STA=0x32, LDA=0x3A, JMP=0xC3, CALL=0xCD)
for c, i in COND.items():
    PLAIN['R' + c] = 0xC0 | i << 3
    WORD['J' + c] = 0xC2 | i << 3
    WORD['C' + c] = 0xC4 | i << 3
PAIRS = dict(LXI=0x01, DAD=0x09, INX=0x03, DCX=0x0B, STAX=0x02, LDAX=0x0A, POP=0xC1, PUSH=0xC5)
TOKEN = re.compile(r"\s*('(?:[^']|'')*'|[0-9][0-9A-F]*H|[0-9]+|[A-Z][A-Z0-9]*|[$+-])", re.I)


def split(s, sep):
    """splits outside of 'text'"""
    return re.findall(rf"(?:'[^']*'|[^'{sep}])+", s)


class Asm:
    def __init__(self):
        self.sym, self.final, self.pc = {}, False, 0

    def value(self, s):
        total, sign, pos = 0, 1, 0
        while pos < len(s.rstrip()):
            m = TOKEN.match(s, pos)
            if not m:
                raise ValueError(f"expression {s!r}")
            t, pos = m[1].upper(), m.end()
            if t in '+-':
                sign = 1 if t == '+' else -1
                continue
            if t[0] == "'":
                v = ord(m[1][1])
            elif t == '$':
                v = self.pc
            elif t[0].isdigit():
                v = int(t[:-1], 16) if t[-1] == 'H' else int(t)
            elif t in self.sym or not self.final:
                v = self.sym.get(t, 0)
            else:
                raise ValueError(f"unknown symbol {t}")
            total, sign = total + sign * v, 1
        return total & 0xFFFF

    def byte(self, s):
        v = self.value(s)
        if self.final and 0x100 <= v < 0xFF80:
            raise ValueError(f"not a byte: {s}")
        return [v & 0xFF]

    def word(self, s):
        v = self.value(s)
        return [v & 0xFF, v >> 8]

    def code(self, op, a):
        if op == 'DB':
            out = []
            for x in a:
                out += x[1:-1].encode() if len(x) > 3 and x[0] == "'" else self.byte(x)
            return out
        if op == 'DW': return sum((self.word(x) for x in a), [])
        if op == 'DS': return [0] * self.value(a[0])
        r = [x.upper() for x in a]
        if op in PLAIN and not a: return [PLAIN[op]]
        if op == 'MOV' and r != ['M', 'M']: return [0x40 | REG[r[0]] << 3 | REG[r[1]]]
        if op == 'MVI': return [0x06 | REG[r[0]] << 3] + self.byte(a[1])
        if op in ALU: return [0x80 | ALU[op] << 3 | REG[r[0]]]
        if op in ALUI: return [0xC6 | ALUI[op] << 3] + self.byte(a[0])
        if op in ('INR', 'DCR'): return [(0x04 if op == 'INR' else 0x05) | REG[r[0]] << 3]
        if op in PAIRS:
            return [PAIRS[op] | PAIR[r[0]] << 4] + (self.word(a[1]) if op == 'LXI' else [])
        if op in WORD: return [WORD[op]] + self.word(a[0])
        if op in ('IN', 'OUT'): return [0xDB if op == 'IN' else 0xD3] + self.byte(a[0])
        if op == 'RST': return [0xC7 | self.value(a[0]) << 3]
        raise ValueError(f"unknown instruction {op}")

    def run(self, src):
        out, self.pc, seen = bytearray(), 0x100, set()
        for n, line in enumerate(src.splitlines(), 1):
            try:
                m = re.match(r"(?:(\w+):|(\w+)(?=\s+EQU\b))?\s*(\w+)?\s*(.*?)\s*$",
                             (split(line, ';') or [''])[0] if not line.startswith(';') else '', re.I)
                label, op = (m[1] or m[2] or '').upper(), (m[3] or '').upper()
                args = [x.strip() for x in split(m[4], ',')]
                if label:
                    if label in seen:
                        raise ValueError(f"{label} defined twice")
                    seen.add(label)
                    self.sym[label] = self.value(args[0]) if op == 'EQU' else self.pc
                if op == 'END': break
                if op in ('', 'EQU'): continue
                if op == 'ORG':
                    if out or self.value(args[0]) != 0x100:
                        raise ValueError("only ORG 100H at the start")
                    continue
                code = self.code(op, args)
                out += bytes(code)
                self.pc += len(code)
                if op != 'DS': self.end = len(out)
            except (ValueError, KeyError, IndexError) as e:
                sys.exit(f"line {n}: {e!r}: {line}")
        return bytes(out[:self.end])            # without the DS areas at the end


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, a = open(sys.argv[1]).read(), Asm()
    a.run(src)
    a.final = True
    open(sys.argv[2], 'wb').write(a.run(src))


if __name__ == '__main__':
    main()
