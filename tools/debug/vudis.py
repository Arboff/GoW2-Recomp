"""Minimal VU micro-mode disassembler (upper + lower), for reading VU1 traces.

usage: vudis.py vu1_code.bin [start_hex] [count]
As a module: dis_upper(u), dis_lower(l).
"""
import sys, struct

BC = 'xyzw'
FIELD = lambda d: ''.join(c for c, b in zip('xyzw', (8, 4, 2, 1)) if d & b)

UPPER_BC = {0x00: 'ADD', 0x04: 'SUB', 0x08: 'MADD', 0x0c: 'MSUB', 0x10: 'MAX', 0x14: 'MINI', 0x18: 'MUL'}
UPPER = {0x1c: 'MULq', 0x1d: 'MAXi', 0x1e: 'MULi', 0x1f: 'MINIi', 0x20: 'ADDq', 0x21: 'MADDq', 0x22: 'ADDi',
         0x23: 'MADDi', 0x24: 'SUBq', 0x25: 'MSUBq', 0x26: 'SUBi', 0x27: 'MSUBi', 0x28: 'ADD', 0x29: 'MADD',
         0x2a: 'MUL', 0x2b: 'MAX', 0x2c: 'SUB', 0x2d: 'MSUB', 0x2e: 'OPMSUB', 0x2f: 'MINI'}
UPPER_EXT_BC = {0x00: 'ADDA', 0x04: 'SUBA', 0x08: 'MADDA', 0x0c: 'MSUBA', 0x18: 'MULA'}
UPPER_EXT = {0x10: 'ITOF0', 0x11: 'ITOF4', 0x12: 'ITOF12', 0x13: 'ITOF15', 0x14: 'FTOI0', 0x15: 'FTOI4',
             0x16: 'FTOI12', 0x17: 'FTOI15', 0x1c: 'MULAq', 0x1d: 'ABS', 0x1e: 'MULAi', 0x1f: 'CLIP',
             0x20: 'ADDAq', 0x21: 'MADDAq', 0x22: 'ADDAi', 0x23: 'MADDAi', 0x24: 'SUBAq', 0x25: 'MSUBAq',
             0x26: 'SUBAi', 0x27: 'MSUBAi', 0x28: 'ADDA', 0x29: 'MADDA', 0x2a: 'MULA', 0x2c: 'SUBA',
             0x2d: 'MSUBA', 0x2e: 'OPMULA', 0x2f: 'NOP'}
LOWER_EXT = {0x30: 'MOVE', 0x31: 'MR32', 0x34: 'LQI', 0x35: 'SQI', 0x36: 'LQD', 0x37: 'SQD', 0x38: 'DIV',
             0x39: 'SQRT', 0x3a: 'RSQRT', 0x3b: 'WAITQ', 0x3c: 'MTIR', 0x3d: 'MFIR', 0x3e: 'ILWR', 0x3f: 'ISWR',
             0x40: 'RNEXT', 0x41: 'RGET', 0x42: 'RINIT', 0x43: 'RXOR', 0x64: 'MFP', 0x68: 'XTOP', 0x69: 'XITOP',
             0x6c: 'XGKICK', 0x70: 'ESADD', 0x71: 'ERSADD', 0x72: 'ELENG', 0x73: 'ERLENG', 0x74: 'EATANxy',
             0x75: 'EATANxz', 0x76: 'ESUM', 0x78: 'ESQRT', 0x79: 'ERSQRT', 0x7a: 'ERCPR', 0x7b: 'WAITP',
             0x7c: 'ESIN', 0x7d: 'EATAN', 0x7e: 'EEXP'}
LOWER = {0x00: 'LQ', 0x01: 'SQ', 0x04: 'ILW', 0x05: 'ISW', 0x08: 'IADDIU', 0x09: 'ISUBIU', 0x10: 'FCEQ',
         0x11: 'FCSET', 0x12: 'FCAND', 0x13: 'FCOR', 0x14: 'FSEQ', 0x15: 'FSSET', 0x16: 'FSAND', 0x17: 'FSOR',
         0x18: 'FMEQ', 0x1a: 'FMAND', 0x1b: 'FMOR', 0x1c: 'FCGET', 0x20: 'B', 0x21: 'BAL', 0x24: 'JR',
         0x25: 'JALR', 0x28: 'IBEQ', 0x29: 'IBNE', 0x2c: 'IBLTZ', 0x2d: 'IBGTZ', 0x2e: 'IBLEZ', 0x2f: 'IBGEZ'}


def regs(i):
    return (i >> 16) & 31, (i >> 11) & 31, (i >> 6) & 31  # ft, fs, fd


def dis_upper(u):
    flags = ''.join(f for f, b in (('I', 31), ('E', 30), ('M', 29), ('D', 28), ('T', 27)) if u >> b & 1)
    dest = FIELD((u >> 21) & 15)
    ft, fs, fd = regs(u)
    op = u & 0x3f
    if op >= 0x3c:
        f2 = (u & 3) | ((u >> 4) & 0x7c)
        base = f2 & ~3
        if base in UPPER_EXT_BC and f2 < 0x10 or base == 0x18:
            name = UPPER_EXT_BC[base] + BC[f2 & 3]
            s = '%s.%s ACC, vf%d, vf%d%s' % (name, dest, fs, ft, BC[f2 & 3])
        else:
            name = UPPER_EXT.get(f2, 'U?%02x' % f2)
            s = 'NOP' if name == 'NOP' else '%s.%s vf%d, vf%d' % (name, dest, ft, fs) if name.startswith(('ITOF', 'FTOI', 'ABS')) else '%s.%s vf%d, vf%d' % (name, dest, fs, ft)
    elif (op & ~3) in UPPER_BC and op < 0x1c:
        s = '%s%s.%s vf%d, vf%d, vf%d%s' % (UPPER_BC[op & ~3], BC[op & 3], dest, fd, fs, ft, BC[op & 3])
    else:
        s = '%s.%s vf%d, vf%d, vf%d' % (UPPER.get(op, 'U?%02x' % op), dest, fd, fs, ft)
    return ('[%s] ' % flags if flags else '') + s


def s11(x):
    x &= 0x7ff
    return x - 0x800 if x & 0x400 else x


def dis_lower(l, pc=None):
    if l in (0, 0x8000033c):
        return 'NOP'
    op = (l >> 25) & 0x7f
    ft, fs, fd = regs(l)
    dest = FIELD((l >> 21) & 15)
    if op == 0x40:
        f = l & 0x3f
        if f == 0x30: return 'IADD vi%d, vi%d, vi%d' % (fd, fs, ft)
        if f == 0x31: return 'ISUB vi%d, vi%d, vi%d' % (fd, fs, ft)
        if f == 0x32:
            imm = (l >> 6) & 31
            imm = imm - 32 if imm & 16 else imm
            return 'IADDI vi%d, vi%d, %d' % (ft, fs, imm)
        if f == 0x34: return 'IAND vi%d, vi%d, vi%d' % (fd, fs, ft)
        if f == 0x35: return 'IOR vi%d, vi%d, vi%d' % (fd, fs, ft)
        if f >= 0x3c:
            f2 = (l & 3) | ((l >> 4) & 0x7c)
            n = LOWER_EXT.get(f2, 'L?%02x' % f2)
            if n in ('XTOP', 'XITOP'): return '%s vi%d' % (n, ft)
            if n == 'XGKICK': return 'XGKICK vi%d' % fs
            if n in ('LQI', 'LQD'): return '%s.%s vf%d, (vi%d%s)' % (n, dest, ft, fs, '++' if n == 'LQI' else '--')
            if n in ('SQI', 'SQD'): return '%s.%s vf%d, (vi%d%s)' % (n, dest, fs, ft, '++' if n == 'SQI' else '--')
            if n in ('ILWR', 'ISWR'): return '%s.%s vi%d, (vi%d)' % (n, dest, ft, fs)
            if n == 'MTIR': return 'MTIR vi%d, vf%d%s' % (ft, fs, BC[(l >> 21) & 3])
            if n == 'MFIR': return 'MFIR.%s vf%d, vi%d' % (dest, ft, fs)
            if n in ('DIV', 'RSQRT'): return '%s Q, vf%d%s, vf%d%s' % (n, fs, BC[(l >> 21) & 3], ft, BC[(l >> 23) & 3])
            if n == 'SQRT': return 'SQRT Q, vf%d%s' % (ft, BC[(l >> 23) & 3])
            return '%s.%s vf%d, vf%d' % (n, dest, ft, fs)
        return 'L?40/%02x' % f
    name = LOWER.get(op, 'L?%02x' % op)
    imm11 = s11(l)
    if name == 'LQ': return 'LQ.%s vf%d, %d(vi%d)' % (dest, ft, imm11, fs)
    if name == 'SQ': return 'SQ.%s vf%d, %d(vi%d)' % (dest, fs, imm11, ft)
    if name in ('ILW', 'ISW'): return '%s.%s vi%d, %d(vi%d)' % (name, dest, ft, imm11, fs)
    if name in ('IADDIU', 'ISUBIU'):
        imm15 = (l & 0x7ff) | ((l >> 10) & 0x7800)
        return '%s vi%d, vi%d, 0x%x' % (name, ft, fs, imm15)
    if name in ('B', 'BAL', 'IBEQ', 'IBNE', 'IBLTZ', 'IBGTZ', 'IBLEZ', 'IBGEZ'):
        tgt = '%+d' % imm11 if pc is None else '0x%x' % (pc + 8 + imm11 * 8)
        if name == 'B': return 'B %s' % tgt
        if name == 'BAL': return 'BAL vi%d, %s' % (ft, tgt)
        if name in ('IBEQ', 'IBNE'): return '%s vi%d, vi%d, %s' % (name, ft, fs, tgt)
        return '%s vi%d, %s' % (name, fs, tgt)
    if name in ('JR', 'JALR'): return '%s vi%d' % (name, fs) if name == 'JR' else 'JALR vi%d, vi%d' % (ft, fs)
    if name in ('FCSET', 'FCAND', 'FCOR', 'FCEQ'): return '%s 0x%x' % (name, l & 0xffffff)
    if name in ('FSSET', 'FSAND', 'FSOR', 'FSEQ'): return '%s vi%d, 0x%x' % (name, ft, ((l >> 10) & 0x800) | (l & 0x7ff))
    if name in ('FMAND', 'FMOR', 'FMEQ'): return '%s vi%d, vi%d' % (name, ft, fs)
    if name == 'FCGET': return 'FCGET vi%d' % ft
    return name


if __name__ == '__main__':
    code = open(sys.argv[1], 'rb').read()
    start = int(sys.argv[2], 16) if len(sys.argv) > 2 else 0
    count = int(sys.argv[3]) if len(sys.argv) > 3 else 64
    prev_i = False
    for pc in range(start, min(len(code), start + count * 8), 8):
        lo, up = struct.unpack_from('<II', code, pc)
        ibit = up >> 31 & 1
        low = ('LOI 0x%08x (%g)' % (lo, struct.unpack('<f', struct.pack('<I', lo))[0])) if ibit else dis_lower(lo, pc)
        print('%04x: %-40s | %s' % (pc, dis_upper(up), low))
