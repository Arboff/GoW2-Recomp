import struct, sys
class Ram:
    def __init__(s, path): s.b = open(path,'rb').read()
    def w(s,a): a&=0x1ffffff; return struct.unpack_from('<I', s.b, a)[0]
    def h(s,a): a&=0x1ffffff; return struct.unpack_from('<H', s.b, a)[0]
    def f(s,a): a&=0x1ffffff; return struct.unpack_from('<f', s.b, a)[0]
    def cstr(s,a,n=64):
        a&=0x1ffffff; e=s.b.find(b'\0',a,a+n); return s.b[a:e if e>=0 else a+n].decode('latin1')
    def hexd(s,a,n):
        for o in range(0,n,16):
            ws=[s.w(a+o+i) for i in range(0,16,4)]
            print('%08x: %s' % (a+o, ' '.join('%08x'%x for x in ws)))
