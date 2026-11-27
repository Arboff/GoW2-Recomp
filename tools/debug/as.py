import sys,struct
import os; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ram import Ram
NAMES={0x04:'NextFrame',0x05:'PrevFrame',0x06:'Play',0x07:'Stop',0x0a:'Add',0x0b:'Sub',0x0c:'Mul',0x0d:'Div',0x0e:'Equals',0x0f:'Less',0x10:'And',0x11:'Or',0x12:'Not',0x13:'StrEq',0x17:'Pop',0x1c:'GetVar',0x1d:'SetVar',0x20:'SetTarget2',0x21:'StrAdd',0x22:'GetProp',0x23:'SetProp',0x26:'Trace',0x34:'GetTime',0x3d:'CallFunc',0x52:'CallMethod',0x81:'GotoFrame',0x8b:'SetTarget',0x8c:'GotoLabel',0x96:'Push',0x99:'Jump',0x9d:'If',0x9e:'Call',0x9f:'GotoFrame2'}
def disasm(r, ip, strbase, maxn=200):
    end=ip+maxn
    while ip<end:
        op=r.b[ip&0x1ffffff]; a=ip; ip+=1
        if op==0: print('%08x: End'%a); break
        n=NAMES.get(op,'op%02x'%op)
        if op==0x96:
            t=r.b[ip&0x1ffffff]; ip+=1
            if t: v=struct.unpack_from('<f',r.b,ip&0x1ffffff)[0]; ip+=4; print('%08x: Push %g'%(a,v))
            else:
                idx=struct.unpack_from('<H',r.b,ip&0x1ffffff)[0]; ip+=2
                print('%08x: Push "%s"  [%x]'%(a, r.cstr(strbase+idx) if idx!=0xffff else '<null>', idx))
        elif op in (0x9d,0x99):
            off=struct.unpack_from('<h',r.b,ip&0x1ffffff)[0]; ip+=2; print('%08x: %s -> %08x'%(a,n,ip+off))
        elif op in (0x8c,0x8b):
            idx=struct.unpack_from('<H',r.b,ip&0x1ffffff)[0]; ip+=2; print('%08x: %s "%s"'%(a,n,r.cstr(strbase+idx)))
        elif op==0x81:
            v=struct.unpack_from('<H',r.b,ip&0x1ffffff)[0]; ip+=2; print('%08x: %s %d'%(a,n,v))
        else: print('%08x: %s'%(a,n))
    return ip
if __name__=='__main__':
    r=Ram(sys.argv[1]); base=r.w(int(sys.argv[2],16)+0x2C)
    for x in sys.argv[3:]: disasm(r,int(x,16),base); print()
