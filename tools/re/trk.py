import sys,collections
sys.path.insert(0,'/home/claude/mhs/dl')
from englib import Eng,BASE
from capstone.arm import *
def track(E,G):
    """G=(kind,addend) global holding desc ptr. Returns field reads and indirect calls."""
    fields=collections.Counter(); calls=collections.Counter(); sites=collections.defaultdict(set)
    regs={}; off=0; fstart=0; img=E.img
    while off<len(img)-2:
        got=False
        for ins in E.md.disasm(img[off:off+64],BASE+off):
            got=True; a=ins.address-BASE; m=ins.mnemonic; ops=ins.operands; off=a+ins.size
            R=lambda op: ins.reg_name(op.reg)
            if m.startswith('push') and 'lr' in ins.op_str: regs={}; fstart=a
            try:
                if m.startswith('ldr') and len(ops)==2 and ops[1].type==ARM_OP_MEM:
                    rd=R(ops[0]); mem=ops[1].mem; base=ins.reg_name(mem.base); disp=mem.disp; b=regs.get(base)
                    if mem.index:
                        ib=regs.get(ins.reg_name(mem.index))
                        disp=ib[1] if ib and ib[0]=='imm' else None
                    if base=='pc': regs[rd]=E.lit(((ins.address+4)&~3)+disp-BASE); continue
                    if disp is None: regs.pop(rd,None); continue
                    if b and b[0]=='rel' and (b[1],b[2]+disp)==G: regs[rd]=('D',()); continue
                    if b and b[0]=='D':
                        path=b[1]+(disp,)
                        if m=='ldr': fields[path]+=1; sites[path].add(fstart); regs[rd]=('D',path)
                        else: fields[path]+=1; sites[path].add(fstart); regs.pop(rd,None)
                        continue
                    regs.pop(rd,None)
                elif m in('adds','add','subs','sub') and ops and ops[-1].type==ARM_OP_IMM:
                    src=R(ops[1]) if len(ops)==3 else R(ops[0]); b=regs.get(src); k=ops[-1].imm*(1 if m.startswith('add') else -1)
                    regs[R(ops[0])]=('rel',b[1],b[2]+k) if b and b[0]=='rel' else ('imm',b[1]+k) if b and b[0]=='imm' else None
                elif m=='lsls' and len(ops)==3 and ops[2].type==ARM_OP_IMM:
                    b=regs.get(R(ops[1])); regs[R(ops[0])]=('imm',b[1]<<ops[2].imm) if b and b[0]=='imm' else None
                elif m in('mov','movs') and len(ops)==2:
                    regs[R(ops[0])]=regs.get(R(ops[1])) if ops[1].type==ARM_OP_REG else ('imm',ops[1].imm)
                elif m in('blx','bx') and ops[0].type==ARM_OP_REG:
                    t=regs.get(R(ops[0]))
                    if t and t[0]=='D': calls[t[1]]+=1; sites[('call',)+t[1]].add(fstart)
                    for r in('r0','r1','r2','r3','r12','lr'): regs.pop(r,None)
                elif m=='bl':
                    for r in('r0','r1','r2','r3','r12','lr'): regs.pop(r,None)
                elif ops and ops[0].type==ARM_OP_REG and not m.startswith(('str','cmp','tst','cmn','stm','push','pop','b')):
                    regs.pop(R(ops[0]),None)
            except Exception: regs={}
        if not got: off+=2
    return fields,calls,sites
def fmt(p): return '.'.join('%#x'%x for x in p)
if __name__=='__main__':
    E=Eng(sys.argv[1]); G=(int(sys.argv[2]),int(sys.argv[3],16))
    f,c,s=track(E,G)
    print('FIELDS'); [print('  desc',fmt(k),v) for k,v in sorted(f.items())]
    print('CALLS');  [print('  desc',fmt(k),v,'in',sorted('%#x'%x for x in s[('call',)+k])[:5]) for k,v in sorted(c.items())]
