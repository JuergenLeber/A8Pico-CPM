import struct,collections
from capstone import *
from capstone.arm import *
BASE=0x10080200
class Eng:
    def __init__(s,path):
        e=open(path,'rb').read(); s.e=e
        s.h=struct.unpack_from('<16I',e,0)
        s.HS=s.h[4]; s.IS=s.h[5]; s.img=e[s.HS:s.HS+s.IS]
        ro,n=s.h[9],s.h[10]
        s.REL={}
        for i in range(n):
            o,v=struct.unpack_from('<II',e,ro+i*8); s.REL[o]=(v>>24,v&0xffffff)
        s.sect=[struct.unpack_from('<10I',e,0x40+i*0x28) for i in range(s.h[11])]
        s.md=Cs(CS_ARCH_ARM,CS_MODE_THUMB); s.md.detail=True
    def lit(s,a):
        if a in s.REL: return ('rel',)+s.REL[a]
        if 0<=a<=len(s.img)-4: return ('abs',struct.unpack_from('<I',s.img,a)[0])
    def name(s,v):
        if v and v[0]=='rel': return ('IMG' if v[1]==0 else 'S%d'%(v[1]-1))+'+%#x'%v[2]
        if v: return '%#x'%v[1]
    def dis(s,off,n=120,stop=True,out=print):
        for i,ins in enumerate(s.md.disasm(s.img[off:off+n*4],BASE+off)):
            c=''
            if ins.mnemonic=='ldr' and '[pc' in ins.op_str:
                imm=int(ins.op_str.split('#')[1].rstrip(']'),16); c='  ; ='+str(s.name(s.lit(((ins.address+4)&~3)+imm-BASE)))
            if ins.mnemonic=='bl': c='  ; IMG+%#x'%(int(ins.op_str.lstrip('#'),16)-BASE)
            out(f"{ins.address-BASE:06x}: {ins.mnemonic:7s} {ins.op_str}{c}")
            if i>=n or (stop and ((ins.mnemonic.startswith('pop') and 'pc' in ins.op_str) or (ins.mnemonic=='bx' and ins.op_str=='lr'))): break
    def find_imm_field(s,val):
        # sites with ldr rX,[rY,#val] or movs rZ,#val; ldr rX,[rY,rZ]
        hits=[]
        for off in range(0,len(s.img)-2,2):
            pass
        return hits
