import sys
from py65.devices.mpu6502 import MPU
from py65.disassembler import Disassembler
def dis(data,base,start,n):
    m=MPU(); m.memory[base:base+len(data)]=list(data)
    d=Disassembler(m); a=start; out=[]
    for _ in range(n):
        l,t=d.instruction_at(a); out.append(f"{a:04X}: {' '.join('%02X'%m.memory[a+i] for i in range(l)):9s} {t}"); a+=l
    return out
if __name__=='__main__':
    data=open(sys.argv[1],'rb').read(); base=int(sys.argv[2],16); s=int(sys.argv[3],16); n=int(sys.argv[4])
    print('\n'.join(dis(data,base,s,n)))
