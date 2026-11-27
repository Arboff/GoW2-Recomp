# usage: jtcheck.py <elf> <generated.cpp> <jr_pc_hex> <table_va_hex> <count>
import sys,re,struct
elf,cpp,jrpc,tva,cnt=sys.argv[1],sys.argv[2],sys.argv[3],int(sys.argv[4],16),int(sys.argv[5])
b=open(elf,'rb').read()
phoff=struct.unpack_from('<I',b,0x1c)[0]; phnum=struct.unpack_from('<H',b,0x2c)[0]
segs=[struct.unpack_from('<6I',b,phoff+32*i) for i in range(phnum)]
def rd(va):
    for t,off,v,pa,fs,ms in segs:
        if t==1 and v<=va<v+fs: return struct.unpack_from('<I',b,off+va-v)[0]
tbl=[rd(tva+4*i) for i in range(cnt)]
src=open(cpp).read()
k=src.index('// 0x%s: ' % jrpc.lower())
seg=src[k:]; seg=seg[:seg.index('dispatchGuestBranch')]
cases=set(int(x,16) for x in re.findall(r'case 0x([0-9A-Fa-f]+)u',seg))
missing=sorted(set(tbl)-cases)
print('targets',len(set(tbl)),'cases',len(cases),'missing',[hex(x) for x in missing])
