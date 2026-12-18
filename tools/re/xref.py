import sys,struct
from capstone import *
B=0x10000000
d=open('fw.bin','rb').read()
md=Cs(CS_ARCH_ARM,CS_MODE_THUMB); md.detail=False
def lits(target):
    t=struct.pack('<I',target); r=[];i=0
    while True:
        i=d.find(t,i)
        if i<0: break
        if i%4==0: r.append(i)
        i+=1
    return r
def refs(litoff):
    # find thumb LDR rX,[pc,#imm] (0x48xx-0x4fxx) referencing litoff
    out=[]
    for i in range(max(0,litoff-1024),litoff,2):
        h=struct.unpack_from('<H',d,i)[0]
        if (h>>11)==0b01001:
            imm=(h&0xff)*4; tgt=((i+4)&~3)+imm
            if tgt==litoff: out.append(i)
    return out
def funcstart(off):
    for i in range(off,max(0,off-8192),-2):
        h=struct.unpack_from('<H',d,i)[0]
        if (h&0xff00)==0xb500: return i  # push {...,lr}
    return None
def dis(start,n=400):
    for ins in md.disasm(d[start:start+n*2],B+start):
        print(f"{ins.address:08x}: {ins.mnemonic:8s} {ins.op_str}")
        if ins.mnemonic.startswith('pop') and 'pc' in ins.op_str: break
if __name__=='__main__':
    s=sys.argv[1].encode()
    i=d.find(s); print('str at',hex(B+i))
    for l in lits(B+i):
        for r in refs(l):
            f=funcstart(r); print('lit',hex(B+l),'ref',hex(B+r),'func',hex(B+f) if f is not None else None)
