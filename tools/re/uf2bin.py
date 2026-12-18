import sys,struct
d=open(sys.argv[1],'rb').read(); out={}
fam=set()
for i in range(0,len(d),512):
    b=d[i:i+512]
    m0,m1,fl,addr,sz,bn,nb,fam_=struct.unpack('<IIIIIIII',b[:32])
    if m0!=0x0A324655: continue
    fam.add(hex(fam_)); out[addr]=b[32:32+sz]
lo=min(out); hi=max(a+len(v) for a,v in out.items())
img=bytearray(b'\xff'*(hi-lo))
for a,v in out.items(): img[a-lo:a-lo+len(v)]=v
open(sys.argv[2],'wb').write(img); print(hex(lo),hex(hi),len(img),fam)
