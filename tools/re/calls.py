import struct,sys
d=open('fw.bin','rb').read();B=0x10000000
def bl_targets():
    res=[]
    for i in range(0,len(d)-4,2):
        h1,h2=struct.unpack_from('<HH',d,i)
        if (h1&0xf800)==0xf000 and (h2&0xd000)==0xd000:
            S=(h1>>10)&1; imm10=h1&0x3ff; J1=(h2>>13)&1; J2=(h2>>11)&1; imm11=h2&0x7ff
            I1=1-(J1^S); I2=1-(J2^S)
            off=(S<<24)|(I1<<23)|(I2<<22)|(imm10<<12)|(imm11<<1)
            if S: off-=1<<25
            res.append((i,i+4+off))
    return res
T=bl_targets()
def callers(t): return [B+i for i,x in T if x==t-B]
if __name__=='__main__':
    for a in sys.argv[1:]:
        print(a,[hex(x) for x in callers(int(a,16))])
