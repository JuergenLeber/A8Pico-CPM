import sys,struct
from capstone import *
d=open('fw.bin','rb').read();B=0x10000000
md=Cs(CS_ARCH_ARM,CS_MODE_THUMB); md.skipdata=True
strs={}
def lit(a):
    o=a-B
    if 0<=o<len(d)-4: return struct.unpack_from('<I',d,o)[0]
def sat(v):
    if v and B<=v<B+len(d):
        o=v-B; e=d.find(b'\0',o)
        s=d[o:e]
        if 3<len(s)<80 and all(32<=c<127 for c in s): return s.decode()
s=int(sys.argv[1],16)-B; e=int(sys.argv[2],16)-B
for ins in md.disasm(d[s:e],B+s):
    c=''
    if ins.mnemonic=='ldr' and '[pc' in ins.op_str:
        imm=int(ins.op_str.split('#')[1].rstrip(']'),16)
        a=((ins.address+4)&~3)+imm; v=lit(a); c=f'  ; ={v:#x}' if v is not None else ''
        t=sat(v); c+=f' "{t}"' if t else ''
    print(f"{ins.address:08x}: {ins.mnemonic:7s} {ins.op_str}{c}")
