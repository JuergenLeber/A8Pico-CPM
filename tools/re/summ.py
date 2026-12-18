import struct,sys
from capstone import *
d=open('fw.bin','rb').read();B=0x10000000
md=Cs(CS_ARCH_ARM,CS_MODE_THUMB)
def lit(a):
    o=a-B
    if 0<=o<=len(d)-4: return struct.unpack_from('<I',d,o)[0]
def sat(v):
    if v and B<=v<B+len(d):
        o=v-B; e=d.find(b'\0',o); s=d[o:e]
        if 3<len(s)<80 and all(32<=c<127 or c in(9,10) for c in s): return s.decode().strip()
def summ(fa,maxn=300):
    s=fa-B; n=0; lits=[];bls=[];strs=[]; end=None; ldrs=[]
    for ins in md.disasm(d[s:s+maxn*4],fa):
        n+=1
        if ins.mnemonic=='ldr' and '[pc' in ins.op_str:
            imm=int(ins.op_str.split('#')[1].rstrip(']'),16)
            v=lit(((ins.address+4)&~3)+imm)
            t=sat(v)
            if t: strs.append(t)
            elif v is not None: lits.append(hex(v))
        if ins.mnemonic=='bl': bls.append(ins.op_str.lstrip('#'))
        if (ins.mnemonic.startswith('pop') and 'pc' in ins.op_str) or (ins.mnemonic=='bx' and ins.op_str=='lr'):
            end=ins.address; break
        if n>=maxn: break
    return n,end,strs,lits[:8],bls[:10]
if __name__=='__main__':
    for a in sys.argv[1:]:
        n,end,s,l,b=summ(int(a,16)&~1)
        print(f"== {a} insns={n} end={hex(end) if end else None}\n  str={s[:6]}\n  lit={l}\n  bl={b}")
