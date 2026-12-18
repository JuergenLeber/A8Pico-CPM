import struct,sys,os
def parse(path,outdir=None):
    d=open(path,'rb').read()
    n=struct.unpack_from('<I',d,0x14)[0]
    ents=[]
    for i in range(n):
        o=0x80+i*0x80
        name=d[o:o+64].split(b'\0')[0].decode()
        fl,sz,off,ssz,crc=struct.unpack_from('<5I',d,o+64)
        ents.append((name,fl,sz,off,ssz,crc))
        if outdir:
            os.makedirs(outdir,exist_ok=True); open(os.path.join(outdir,name),'wb').write(d[off:off+sz])
    return d,ents
if __name__=='__main__':
    for p in sys.argv[1:]:
        d,e=parse(p,p+'.x')
        print(p,[hex(x) for x in struct.unpack_from('<12I',d,0)])
        print('  id',d[0x40:0x58].split(b'\0')[0],'title',d[0x58:0x80].split(b'\0')[0])
        for x in e: print('  ',x[0],[hex(v) for v in x[1:]])
