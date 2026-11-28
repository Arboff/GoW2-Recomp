"""Instruction translation checker, stage 3: recompute every result in results.bin with an independent
reference model of the EE (from the EE Core Instruction Set Manual and the VU User's Manual) and report the
instructions whose translated code disagrees.

usage: check.py results.bin cases.txt [-v]
"""
import struct
import sys
import math
from collections import defaultdict

import numpy as np

M32 = (1 << 32) - 1
M64 = (1 << 64) - 1
M128 = (1 << 128) - 1

SNAP_FMT = '<' + '16s' * 32 + 'QQQQ' + 'I' + '32f' + 'f' + 'I' + '128f' + '16H' + 'fff' + '4f' + '1024s'
SNAP_SIZE = struct.calcsize(SNAP_FMT)
assert SNAP_SIZE == 2280, SNAP_SIZE
MEM_WINDOW = 0x00200000

f32 = np.float32


def sx(v, bits):
    v &= (1 << bits) - 1
    return v - (1 << bits) if v >> (bits - 1) else v


def sx32_64(v):
    return sx(v, 32) & M64


class State:
    def __init__(self, vals):
        i = 0
        self.gpr = [int.from_bytes(vals[k], 'little') for k in range(32)]
        i = 32
        self.hi, self.lo, self.hi1, self.lo1 = vals[i:i + 4]
        i += 4
        self.sa = vals[i]
        i += 1
        self.f = [f32(x) for x in vals[i:i + 32]]
        i += 32
        self.facc = f32(vals[i])
        i += 1
        self.fcr31 = vals[i]
        i += 1
        flat = vals[i:i + 128]
        self.vf = [[f32(flat[r * 4 + c]) for c in range(4)] for r in range(32)]
        i += 128
        self.vi = list(vals[i:i + 16])
        i += 16
        self.q, self.p, self.i = f32(vals[i]), f32(vals[i + 1]), f32(vals[i + 2])
        i += 3
        self.acc = [f32(x) for x in vals[i:i + 4]]
        i += 4
        self.mem = bytearray(vals[i])

    def copy(self):
        s = State.__new__(State)
        s.gpr = list(self.gpr)
        s.hi, s.lo, s.hi1, s.lo1 = self.hi, self.lo, self.hi1, self.lo1
        s.sa = self.sa
        s.f = list(self.f)
        s.facc = self.facc
        s.fcr31 = self.fcr31
        s.vf = [list(v) for v in self.vf]
        s.vi = list(self.vi)
        s.q, s.p, s.i = self.q, self.p, self.i
        s.acc = list(self.acc)
        s.mem = bytearray(self.mem)
        return s


# ---------------------------------------------------------------- lane helpers (128-bit GPR as int)
def words(v, n=32):
    return [(v >> (k * n)) & ((1 << n) - 1) for k in range(128 // n)]


def join(parts, n=32):
    out = 0
    for k, p in enumerate(parts):
        out |= (p & ((1 << n) - 1)) << (k * n)
    return out


def fbits(x):
    return struct.unpack('<I', struct.pack('<f', float(x)))[0]


def bitsf(b):
    return f32(struct.unpack('<f', struct.pack('<I', b & M32))[0])


def sat(v, bits, signed=True):
    if signed:
        lo, hi = -(1 << (bits - 1)), (1 << (bits - 1)) - 1
    else:
        lo, hi = 0, (1 << bits) - 1
    return max(lo, min(hi, v))


# ---------------------------------------------------------------- PS2 float helpers
FMAX = f32(3.4028234663852886e38)


def ps2(x):
    x = f32(x)
    if math.isinf(x) or math.isnan(x):
        return FMAX if x > 0 or (math.isnan(x)) else -FMAX
    if x != 0 and abs(float(x)) < 1.1754943508222875e-38:
        return f32(0.0)
    return x


def fdiv(a, b):
    if b == 0:
        return FMAX if (a >= 0) == (math.copysign(1, b) > 0) else -FMAX
    return ps2(f32(a) / f32(b))


class Exp:
    """Expected float with an error scale (magnitude of the terms that produced it)."""

    def __init__(self, v, scale=None):
        self.v = f32(v)
        self.scale = abs(float(v)) if scale is None else scale


def add(a, b):
    return Exp(ps2(f32(a) + f32(b)), abs(float(a)) + abs(float(b)))


def sub(a, b):
    return Exp(ps2(f32(a) - f32(b)), abs(float(a)) + abs(float(b)))


def mul(a, b):
    return Exp(ps2(f32(a) * f32(b)))


def madd(acc, a, b):
    p = ps2(f32(a) * f32(b))
    return Exp(ps2(f32(acc) + p), abs(float(acc)) + abs(float(p)))


def msub(acc, a, b):
    p = ps2(f32(a) * f32(b))
    return Exp(ps2(f32(acc) - p), abs(float(acc)) + abs(float(p)))


def close(exp, got):
    if isinstance(exp, Exp):
        tol = 2e-6 * exp.scale + 1e-30
        return abs(float(exp.v) - float(got)) <= tol
    return exp == got


# ---------------------------------------------------------------- reference semantics
class Ctx:
    """Instruction fields."""

    def __init__(self, raw):
        self.raw = raw
        self.rs = (raw >> 21) & 31
        self.rt = (raw >> 16) & 31
        self.rd = (raw >> 11) & 31
        self.sa = (raw >> 6) & 31
        self.imm = raw & 0xFFFF
        self.simm = sx(raw, 16)
        self.dest = (raw >> 21) & 15
        self.bc = raw & 3
        self.fsf = (raw >> 21) & 3
        self.ftf = (raw >> 23) & 3

    def lanes(self):
        # dest bit 3 = x ... bit 0 = w
        return [c for c in range(4) if (self.dest >> (3 - c)) & 1]


def set_gpr64(s, r, v):
    if r:
        s.gpr[r] = (s.gpr[r] & ~M64 & M128) | (v & M64)


def set_gpr128(s, r, v):
    if r:
        s.gpr[r] = v & M128


def g64(s, r):
    return s.gpr[r] & M64


def g32(s, r):
    return s.gpr[r] & M32


def LO128(s):
    return (s.lo & M64) | ((s.lo1 & M64) << 64)


def HI128(s):
    return (s.hi & M64) | ((s.hi1 & M64) << 64)


def setLO128(s, v):
    s.lo, s.lo1 = v & M64, (v >> 64) & M64


def setHI128(s, v):
    s.hi, s.hi1 = v & M64, (v >> 64) & M64


def div_ref(a, b, unsigned):
    """returns (quotient, remainder) for 32-bit EE division incl. the PS2 corner cases."""
    if unsigned:
        a &= M32
        b &= M32
        if b == 0:
            return M32, a
        return a // b, a % b
    a = sx(a, 32)
    b = sx(b, 32)
    if b == 0:
        return (-1 if a >= 0 else 1), a
    if a == -0x80000000 and b == -1:
        return -0x80000000, 0
    q = int(a / b)
    return q, a - q * b


def ref(name, c, b):
    """Return expected State, plus a set of things to ignore in comparison."""
    s = b.copy()
    ignore = set()
    rs, rt, rd, sa = c.rs, c.rt, c.rd, c.sa
    # ---------------- SPECIAL / I-type
    if name == 'sll':
        set_gpr64(s, rd, sx32_64(g32(b, rt) << sa))
    elif name == 'srl':
        set_gpr64(s, rd, sx32_64(g32(b, rt) >> sa))
    elif name == 'sra':
        set_gpr64(s, rd, sx32_64(sx(g32(b, rt), 32) >> sa))
    elif name == 'sllv':
        set_gpr64(s, rd, sx32_64(g32(b, rt) << (g32(b, rs) & 31)))
    elif name == 'srlv':
        set_gpr64(s, rd, sx32_64(g32(b, rt) >> (g32(b, rs) & 31)))
    elif name == 'srav':
        set_gpr64(s, rd, sx32_64(sx(g32(b, rt), 32) >> (g32(b, rs) & 31)))
    elif name == 'movz':
        if g64(b, rt) == 0:
            set_gpr64(s, rd, g64(b, rs))
    elif name == 'movn':
        if g64(b, rt) != 0:
            set_gpr64(s, rd, g64(b, rs))
    elif name == 'mfhi':
        set_gpr64(s, rd, b.hi)
    elif name == 'mthi':
        s.hi = g64(b, rs)
    elif name == 'mflo':
        set_gpr64(s, rd, b.lo)
    elif name == 'mtlo':
        s.lo = g64(b, rs)
    elif name == 'dsllv':
        set_gpr64(s, rd, g64(b, rt) << (g64(b, rs) & 63))
    elif name == 'dsrlv':
        set_gpr64(s, rd, g64(b, rt) >> (g64(b, rs) & 63))
    elif name == 'dsrav':
        set_gpr64(s, rd, sx(g64(b, rt), 64) >> (g64(b, rs) & 63))
    elif name in ('mult', 'multu', 'mult1', 'multu1'):
        u = name.startswith('multu')
        a, bb = g32(b, rs), g32(b, rt)
        p = (a * bb) if u else (sx(a, 32) * sx(bb, 32))
        lo, hi = sx32_64(p), sx32_64(p >> 32)
        if name.endswith('1'):
            s.lo1, s.hi1 = lo, hi
        else:
            s.lo, s.hi = lo, hi
        set_gpr64(s, rd, lo)
    elif name in ('div', 'divu', 'div1', 'divu1'):
        q, r = div_ref(g32(b, rs), g32(b, rt), name.startswith('divu'))
        if name.endswith('1'):
            s.lo1, s.hi1 = sx32_64(q), sx32_64(r)
        else:
            s.lo, s.hi = sx32_64(q), sx32_64(r)
    elif name == 'addu':
        set_gpr64(s, rd, sx32_64(g32(b, rs) + g32(b, rt)))
    elif name == 'subu':
        set_gpr64(s, rd, sx32_64(g32(b, rs) - g32(b, rt)))
    elif name == 'and':
        set_gpr64(s, rd, g64(b, rs) & g64(b, rt))
    elif name == 'or':
        set_gpr64(s, rd, g64(b, rs) | g64(b, rt))
    elif name == 'xor':
        set_gpr64(s, rd, g64(b, rs) ^ g64(b, rt))
    elif name == 'nor':
        set_gpr64(s, rd, ~(g64(b, rs) | g64(b, rt)))
    elif name == 'mfsa':
        set_gpr64(s, rd, b.sa)
    elif name == 'mtsa':
        s.sa = g32(b, rs) & 0x7F
    elif name == 'slt':
        set_gpr64(s, rd, 1 if sx(g64(b, rs), 64) < sx(g64(b, rt), 64) else 0)
    elif name == 'sltu':
        set_gpr64(s, rd, 1 if g64(b, rs) < g64(b, rt) else 0)
    elif name == 'daddu':
        set_gpr64(s, rd, g64(b, rs) + g64(b, rt))
    elif name == 'dsubu':
        set_gpr64(s, rd, g64(b, rs) - g64(b, rt))
    elif name == 'dsll':
        set_gpr64(s, rd, g64(b, rt) << sa)
    elif name == 'dsrl':
        set_gpr64(s, rd, g64(b, rt) >> sa)
    elif name == 'dsra':
        set_gpr64(s, rd, sx(g64(b, rt), 64) >> sa)
    elif name == 'dsll32':
        set_gpr64(s, rd, g64(b, rt) << (sa + 32))
    elif name == 'dsrl32':
        set_gpr64(s, rd, g64(b, rt) >> (sa + 32))
    elif name == 'dsra32':
        set_gpr64(s, rd, sx(g64(b, rt), 64) >> (sa + 32))
    elif name == 'addiu':
        set_gpr64(s, rt, sx32_64(g32(b, rs) + c.simm))
    elif name == 'slti':
        set_gpr64(s, rt, 1 if sx(g64(b, rs), 64) < c.simm else 0)
    elif name == 'sltiu':
        set_gpr64(s, rt, 1 if g64(b, rs) < (c.simm & M64) else 0)
    elif name == 'andi':
        set_gpr64(s, rt, g64(b, rs) & c.imm)
    elif name == 'ori':
        set_gpr64(s, rt, g64(b, rs) | c.imm)
    elif name == 'xori':
        set_gpr64(s, rt, g64(b, rs) ^ c.imm)
    elif name == 'lui':
        set_gpr64(s, rt, sx32_64(c.imm << 16))
    elif name == 'daddiu':
        set_gpr64(s, rt, g64(b, rs) + c.simm)
    elif name == 'mtsab':
        s.sa = ((g32(b, rs) ^ c.imm) & 0xF) << 3
    elif name == 'mtsah':
        s.sa = ((g32(b, rs) ^ c.imm) & 0x7) << 4
    # ---------------- MMI: HI/LO
    elif name in ('madd', 'maddu', 'madd1', 'maddu1'):
        u = name.startswith('maddu')
        one = name.endswith('1')
        hi, lo = (b.hi1, b.lo1) if one else (b.hi, b.lo)
        accv = ((hi & M32) << 32) | (lo & M32)
        a, bb = g32(b, rs), g32(b, rt)
        p = (a * bb) if u else (sx(a, 32) * sx(bb, 32))
        r = (accv + p) & M64
        nlo, nhi = sx32_64(r), sx32_64(r >> 32)
        if one:
            s.lo1, s.hi1 = nlo, nhi
        else:
            s.lo, s.hi = nlo, nhi
        set_gpr64(s, rd, nlo)
    elif name == 'plzcw':
        def lz(x):
            if x >> 31:
                x = ~x & M32
            n = 0
            for bit in range(30, -1, -1):
                if (x >> bit) & 1:
                    break
                n += 1
            return n
        v = g64(b, rs)
        set_gpr64(s, rd, lz(v & M32) | (lz(v >> 32) << 32))
    elif name == 'mfhi1':
        set_gpr64(s, rd, b.hi1)
    elif name == 'mthi1':
        s.hi1 = g64(b, rs)
    elif name == 'mflo1':
        set_gpr64(s, rd, b.lo1)
    elif name == 'mtlo1':
        s.lo1 = g64(b, rs)
    elif name.startswith('pmfhl'):
        L, H = words(LO128(b)), words(HI128(b))
        kind = name.split('.')[1]
        if kind == 'lw':
            set_gpr128(s, rd, join([L[0], H[0], L[2], H[2]]))
        elif kind == 'uw':
            set_gpr128(s, rd, join([L[1], H[1], L[3], H[3]]))
        elif kind == 'slw':
            d0 = sat(sx((H[0] << 32) | L[0], 64), 32) & M64
            d1 = sat(sx((H[2] << 32) | L[2], 64), 32) & M64
            set_gpr128(s, rd, d0 | (d1 << 64))
        elif kind == 'lh':
            Lh, Hh = words(LO128(b), 16), words(HI128(b), 16)
            set_gpr128(s, rd, join([Lh[0], Lh[2], Hh[0], Hh[2], Lh[4], Lh[6], Hh[4], Hh[6]], 16))
        elif kind == 'sh':
            sh = [sat(sx(x, 32), 16) for x in (L[0], L[1], H[0], H[1], L[2], L[3], H[2], H[3])]
            set_gpr128(s, rd, join(sh, 16))
    elif name == 'pmthl.lw':
        R = words(b.gpr[rs])
        L, H = words(LO128(b)), words(HI128(b))
        L[0], H[0], L[2], H[2] = R[0], R[1], R[2], R[3]
        setLO128(s, join(L))
        setHI128(s, join(H))
    elif name in ('psllh', 'psrlh', 'psrah'):
        h = words(b.gpr[rt], 16)
        n = sa & 15
        if name == 'psllh':
            r = [x << n for x in h]
        elif name == 'psrlh':
            r = [x >> n for x in h]
        else:
            r = [sx(x, 16) >> n for x in h]
        set_gpr128(s, rd, join(r, 16))
    elif name in ('psllw', 'psrlw', 'psraw'):
        w = words(b.gpr[rt])
        if name == 'psllw':
            r = [x << sa for x in w]
        elif name == 'psrlw':
            r = [x >> sa for x in w]
        else:
            r = [sx(x, 32) >> sa for x in w]
        set_gpr128(s, rd, join(r))
    elif name in MMI_LANE:
        n, fn = MMI_LANE[name]
        A, B = words(b.gpr[rs], n), words(b.gpr[rt], n)
        set_gpr128(s, rd, join([fn(x, y) for x, y in zip(A, B)], n))
    elif name in MMI_PERM:
        set_gpr128(s, rd, MMI_PERM[name](b.gpr[rs], b.gpr[rt]))
    elif name == 'pext5':
        out = []
        for w in words(b.gpr[rt]):
            out.append(((w & 0x1F) << 3) | (((w >> 5) & 0x1F) << 11) | (((w >> 10) & 0x1F) << 19) | (((w >> 15) & 1) << 31))
        set_gpr128(s, rd, join(out))
    elif name == 'ppac5':
        out = []
        for w in words(b.gpr[rt]):
            out.append(((w >> 3) & 0x1F) | (((w >> 11) & 0x1F) << 5) | (((w >> 19) & 0x1F) << 10) | (((w >> 31) & 1) << 15))
        set_gpr128(s, rd, join(out))
    elif name == 'qfsrv':
        n = b.sa & 0x7F
        v = ((b.gpr[rs] << 128) | b.gpr[rt]) >> n
        set_gpr128(s, rd, v & M128)
    elif name in ('pmaddw', 'pmsubw', 'pmultw', 'pmadduw', 'pmultuw'):
        u = name.endswith('uw')
        A, B = words(b.gpr[rs]), words(b.gpr[rt])
        L, H = words(LO128(b)), words(HI128(b))
        res = []
        for k in (0, 2):
            p = (A[k] * B[k]) if u else (sx(A[k], 32) * sx(B[k], 32))
            accv = (H[k] << 32) | L[k]
            if not u:
                accv = sx(accv, 64)
            if name.startswith('pmadd'):
                p = accv + p
            elif name == 'pmsubw':
                p = accv - p
            res.append(p & M64)
        setLO128(s, sx32_64(res[0]) | (sx32_64(res[1]) << 64))
        setHI128(s, sx32_64(res[0] >> 32) | (sx32_64(res[1] >> 32) << 64))
        set_gpr128(s, rd, res[0] | (res[1] << 64))
    elif name in ('pdivw', 'pdivuw'):
        A, B = words(b.gpr[rs]), words(b.gpr[rt])
        qs, rs_ = [], []
        for k in (0, 2):
            q, r = div_ref(A[k], B[k], name == 'pdivuw')
            qs.append(sx32_64(q))
            rs_.append(sx32_64(r))
        setLO128(s, qs[0] | (qs[1] << 64))
        setHI128(s, rs_[0] | (rs_[1] << 64))
    elif name in ('psllvw', 'psrlvw', 'psravw'):
        A, B = words(b.gpr[rs]), words(b.gpr[rt])
        out = []
        for k in (0, 2):
            n = A[k] & 31
            if name == 'psllvw':
                v = B[k] << n
            elif name == 'psrlvw':
                v = B[k] >> n
            else:
                v = sx(B[k], 32) >> n
            out.append(sx32_64(v))
        set_gpr128(s, rd, out[0] | (out[1] << 64))
    elif name == 'pmfhi':
        set_gpr128(s, rd, HI128(b))
    elif name == 'pmflo':
        set_gpr128(s, rd, LO128(b))
    elif name == 'pmthi':
        setHI128(s, b.gpr[rs])
    elif name == 'pmtlo':
        setLO128(s, b.gpr[rs])
    elif name in ('pmaddh', 'pmsubh', 'pmulth', 'phmadh', 'phmsbh'):
        A, B = words(b.gpr[rs], 16), words(b.gpr[rt], 16)
        p = [sx(A[k], 16) * sx(B[k], 16) for k in range(8)]
        L, H = words(LO128(b)), words(HI128(b))
        if name in ('pmaddh', 'pmsubh', 'pmulth'):
            sign = 1 if name == 'pmaddh' else -1
            order = [(L, 0), (L, 1), (H, 0), (H, 1), (L, 2), (L, 3), (H, 2), (H, 3)]
            for k, (reg, idx) in enumerate(order):
                reg[idx] = (p[k] if name == 'pmulth' else reg[idx] + sign * p[k]) & M32
            setLO128(s, join(L))
            setHI128(s, join(H))
            set_gpr128(s, rd, join([L[0], H[0], L[2], H[2]]))
        else:
            if name == 'phmadh':
                v = [p[1] + p[0], p[3] + p[2], p[5] + p[4], p[7] + p[6]]
            else:
                v = [p[1] - p[0], p[3] - p[2], p[5] - p[4], p[7] - p[6]]
            L[0], H[0], L[2], H[2] = [x & M32 for x in v]
            setLO128(s, join(L))
            setHI128(s, join(H))
            set_gpr128(s, rd, join([L[0], H[0], L[2], H[2]]))
            ignore.add('hilo_odd_words')
    # ---------------- COP1
    elif name == 'mfc1':
        set_gpr64(s, rt, sx32_64(fbits(b.f[rd])))
    elif name == 'mtc1':
        s.f[rd] = bitsf(g32(b, rt))
        ignore.add('fbits_exact_%d' % rd)
    elif name in FPU3:
        s.f[sa] = FPU3[name](b.f[rd], b.f[rt])
    elif name == 'sqrt.s':
        s.f[sa] = Exp(ps2(np.sqrt(abs(float(b.f[rt])))))
    elif name == 'abs.s':
        s.f[sa] = f32(abs(b.f[rd]))
    elif name == 'mov.s':
        s.f[sa] = b.f[rd]
    elif name == 'neg.s':
        s.f[sa] = f32(-b.f[rd])
    elif name == 'rsqrt.s':
        if (fbits(b.f[rt]) & 0x7F800000) == 0:
            s.f[sa] = bitsf((fbits(b.f[rd]) & 0x80000000) | 0x7FFFFFFF)
        else:
            s.f[sa] = Exp(fdiv(b.f[rd], f32(np.sqrt(abs(float(b.f[rt]))))))
    elif name == 'adda.s':
        s.facc = add(b.f[rd], b.f[rt])
    elif name == 'suba.s':
        s.facc = sub(b.f[rd], b.f[rt])
    elif name == 'mula.s':
        s.facc = mul(b.f[rd], b.f[rt])
    elif name == 'madd.s':
        s.f[sa] = madd(b.facc, b.f[rd], b.f[rt])
    elif name == 'msub.s':
        s.f[sa] = msub(b.facc, b.f[rd], b.f[rt])
    elif name == 'madda.s':
        s.facc = madd(b.facc, b.f[rd], b.f[rt])
    elif name == 'msuba.s':
        s.facc = msub(b.facc, b.f[rd], b.f[rt])
    elif name == 'cvt.w.s':
        x = float(b.f[rd])
        v = int(x) if abs(x) < 2147483648.0 else (0x7FFFFFFF if x > 0 else -0x80000000)
        s.f[sa] = bitsf(v & M32)
    elif name == 'cvt.s.w':
        s.f[sa] = f32(sx(fbits(b.f[rd]), 32))
    elif name in ('max.s', 'min.s'):
        s.f[sa] = (max if name == 'max.s' else min)(b.f[rd], b.f[rt])
    elif name in ('c.f.s', 'c.eq.s', 'c.lt.s', 'c.le.s'):
        a, bb = b.f[rd], b.f[rt]
        cond = {'c.f.s': False, 'c.eq.s': a == bb, 'c.lt.s': a < bb, 'c.le.s': a <= bb}[name]
        s.fcr31 = (b.fcr31 & ~(1 << 23)) | ((1 << 23) if cond else 0)
    # ---------------- COP2 moves
    elif name == 'qmfc2':
        v = 0
        for k in range(4):
            v |= fbits(b.vf[rd][k]) << (32 * k)
        set_gpr128(s, rt, v)
    elif name == 'qmtc2':
        if rd:
            s.vf[rd] = [bitsf((b.gpr[rt] >> (32 * k)) & M32) for k in range(4)]
    # ---------------- loads / stores
    elif name in MEM_OPS:
        mem_ref(name, c, b, s)
    # ---------------- VU0 macro
    elif name.startswith('v'):
        vu_ref(name, c, b, s, ignore)
    else:
        return None, None
    return s, ignore


def fpu_div(a, b):
    # The EE FPU has no Inf/NaN: exponent 255 is an ordinary value, so its overflow result is 0x7FFFFFFF.
    if (fbits(b) & 0x7F800000) == 0:
        return bitsf(((fbits(a) ^ fbits(b)) & 0x80000000) | 0x7FFFFFFF)
    return Exp(fdiv(a, b))


FPU3 = {
    'add.s': lambda a, b: add(a, b),
    'sub.s': lambda a, b: sub(a, b),
    'mul.s': lambda a, b: mul(a, b),
    'div.s': fpu_div,
}


def _lanefn(n, op, signed=True, satmode=None):
    m = (1 << n) - 1

    def f(x, y):
        a, b = (sx(x, n), sx(y, n)) if signed else (x, y)
        if op == 'add':
            r = a + b
        elif op == 'sub':
            r = a - b
        elif op == 'gt':
            return m if sx(x, n) > sx(y, n) else 0
        elif op == 'eq':
            return m if x == y else 0
        elif op == 'max':
            return x if sx(x, n) >= sx(y, n) else y
        elif op == 'min':
            return x if sx(x, n) <= sx(y, n) else y
        elif op == 'and':
            return x & y
        elif op == 'or':
            return x | y
        elif op == 'xor':
            return x ^ y
        elif op == 'nor':
            return ~(x | y) & m
        if satmode:
            r = sat(r, n, signed)
        return r & m
    return f


def _abs(n):
    m = (1 << n) - 1

    def f(x, y):
        v = sx(y, n)
        if v == -(1 << (n - 1)):
            return (1 << (n - 1)) - 1
        return abs(v) & m
    return f


MMI_LANE = {
    'paddw': (32, _lanefn(32, 'add')), 'psubw': (32, _lanefn(32, 'sub')), 'pcgtw': (32, _lanefn(32, 'gt')),
    'pmaxw': (32, _lanefn(32, 'max')), 'paddh': (16, _lanefn(16, 'add')), 'psubh': (16, _lanefn(16, 'sub')),
    'pcgth': (16, _lanefn(16, 'gt')), 'pmaxh': (16, _lanefn(16, 'max')), 'paddb': (8, _lanefn(8, 'add')),
    'psubb': (8, _lanefn(8, 'sub')), 'pcgtb': (8, _lanefn(8, 'gt')),
    'paddsw': (32, _lanefn(32, 'add', True, 's')), 'psubsw': (32, _lanefn(32, 'sub', True, 's')),
    'paddsh': (16, _lanefn(16, 'add', True, 's')), 'psubsh': (16, _lanefn(16, 'sub', True, 's')),
    'paddsb': (8, _lanefn(8, 'add', True, 's')), 'psubsb': (8, _lanefn(8, 'sub', True, 's')),
    'pabsw': (32, _abs(32)), 'pabsh': (16, _abs(16)),
    'pceqw': (32, _lanefn(32, 'eq')), 'pminw': (32, _lanefn(32, 'min')), 'pceqh': (16, _lanefn(16, 'eq')),
    'pminh': (16, _lanefn(16, 'min')), 'pceqb': (8, _lanefn(8, 'eq')),
    'padduw': (32, _lanefn(32, 'add', False, 's')), 'psubuw': (32, _lanefn(32, 'sub', False, 's')),
    'padduh': (16, _lanefn(16, 'add', False, 's')), 'psubuh': (16, _lanefn(16, 'sub', False, 's')),
    'paddub': (8, _lanefn(8, 'add', False, 's')), 'psubub': (8, _lanefn(8, 'sub', False, 's')),
    'pand': (32, _lanefn(32, 'and')), 'pxor': (32, _lanefn(32, 'xor')), 'por': (32, _lanefn(32, 'or')),
    'pnor': (32, _lanefn(32, 'nor')),
}


def _perm(n, picker):
    def f(rs, rt):
        S, T = words(rs, n), words(rt, n)
        return join(picker(S, T), n)
    return f


MMI_PERM = {
    'pextlw': _perm(32, lambda S, T: [T[0], S[0], T[1], S[1]]),
    'ppacw': _perm(32, lambda S, T: [T[0], T[2], S[0], S[2]]),
    'pextlh': _perm(16, lambda S, T: [T[0], S[0], T[1], S[1], T[2], S[2], T[3], S[3]]),
    'ppach': _perm(16, lambda S, T: [T[0], T[2], T[4], T[6], S[0], S[2], S[4], S[6]]),
    'pextlb': _perm(8, lambda S, T: [x for k in range(8) for x in (T[k], S[k])]),
    'ppacb': _perm(8, lambda S, T: [T[k] for k in range(0, 16, 2)] + [S[k] for k in range(0, 16, 2)]),
    'padsbh': _perm(16, lambda S, T: [(S[k] - T[k]) & 0xFFFF for k in range(4)] + [(S[k] + T[k]) & 0xFFFF for k in range(4, 8)]),
    'pextuw': _perm(32, lambda S, T: [T[2], S[2], T[3], S[3]]),
    'pextuh': _perm(16, lambda S, T: [T[4], S[4], T[5], S[5], T[6], S[6], T[7], S[7]]),
    'pextub': _perm(8, lambda S, T: [x for k in range(8, 16) for x in (T[k], S[k])]),
    'pinth': _perm(16, lambda S, T: [T[0], S[4], T[1], S[5], T[2], S[6], T[3], S[7]]),
    'pcpyld': _perm(64, lambda S, T: [T[0], S[0]]),
    'pexeh': _perm(16, lambda S, T: [T[2], T[1], T[0], T[3], T[6], T[5], T[4], T[7]]),
    'prevh': _perm(16, lambda S, T: [T[3], T[2], T[1], T[0], T[7], T[6], T[5], T[4]]),
    'pexew': _perm(32, lambda S, T: [T[2], T[1], T[0], T[3]]),
    'prot3w': _perm(32, lambda S, T: [T[1], T[2], T[0], T[3]]),
    'pinteh': _perm(16, lambda S, T: [T[0], S[0], T[2], S[2], T[4], S[4], T[6], S[6]]),
    'pcpyud': _perm(64, lambda S, T: [S[1], T[1]]),
    'pexch': _perm(16, lambda S, T: [T[0], T[2], T[1], T[3], T[4], T[6], T[5], T[7]]),
    'pcpyh': _perm(16, lambda S, T: [T[0]] * 4 + [T[4]] * 4),
    'pexcw': _perm(32, lambda S, T: [T[0], T[2], T[1], T[3]]),
}


MEM_OPS = {'lb', 'lh', 'lwl', 'lw', 'lbu', 'lhu', 'lwr', 'lwu', 'sb', 'sh', 'swl', 'sw', 'sdl', 'sdr', 'swr',
           'ldl', 'ldr', 'lq', 'sq', 'ld', 'sd', 'lwc1', 'swc1', 'lqc2', 'sqc2'}


def mem_ref(name, c, b, s):
    addr = (g64(b, c.rs) + c.simm) & M32
    rt = c.rt

    def rd(a, n):
        o = a - MEM_WINDOW
        return int.from_bytes(b.mem[o:o + n], 'little')

    def wr(a, n, v):
        o = a - MEM_WINDOW
        s.mem[o:o + n] = (v & ((1 << (8 * n)) - 1)).to_bytes(n, 'little')

    sh = addr & 3
    sh8 = addr & 7
    if name in ('lb', 'lbu', 'lh', 'lhu', 'lw', 'lwu', 'ld'):
        n = {'lb': 1, 'lbu': 1, 'lh': 2, 'lhu': 2, 'lw': 4, 'lwu': 4, 'ld': 8}[name]
        v = rd(addr, n)
        if name in ('lb', 'lh', 'lw'):
            v = sx(v, 8 * n) & M64
        set_gpr64(s, rt, v)
    elif name == 'lq':
        set_gpr128(s, rt, rd(addr & ~15, 16))
    elif name in ('sb', 'sh', 'sw', 'sd'):
        n = {'sb': 1, 'sh': 2, 'sw': 4, 'sd': 8}[name]
        wr(addr, n, g64(b, rt))
    elif name == 'sq':
        wr(addr & ~15, 16, b.gpr[rt])
    elif name == 'lwl':
        mem = rd(addr & ~3, 4)
        mask = [0xffffff, 0x0000ffff, 0x000000ff, 0][sh]
        shift = [24, 16, 8, 0][sh]
        set_gpr64(s, rt, sx32_64((g32(b, rt) & mask) | ((mem << shift) & M32)))
    elif name == 'lwr':
        mem = rd(addr & ~3, 4)
        mask = [0, 0xff000000, 0xffff0000, 0xffffff00][sh]
        v = (g32(b, rt) & mask) | (mem >> (8 * sh))
        if sh == 0:
            set_gpr64(s, rt, sx32_64(v))
        else:
            set_gpr64(s, rt, (g64(b, rt) & ~M32) | v)
    elif name == 'ldl':
        mem = rd(addr & ~7, 8)
        mask = (M64 >> (8 * (sh8 + 1))) if sh8 < 7 else 0
        set_gpr64(s, rt, (g64(b, rt) & mask) | ((mem << (56 - 8 * sh8)) & M64))
    elif name == 'ldr':
        mem = rd(addr & ~7, 8)
        mask = (M64 << (64 - 8 * sh8)) & M64 if sh8 else 0
        set_gpr64(s, rt, (g64(b, rt) & mask) | (mem >> (8 * sh8)))
    elif name == 'swl':
        mem = rd(addr & ~3, 4)
        mask = [0xffffff00, 0xffff0000, 0xff000000, 0][sh]
        wr(addr & ~3, 4, (g32(b, rt) >> [24, 16, 8, 0][sh]) | (mem & mask))
    elif name == 'swr':
        mem = rd(addr & ~3, 4)
        mask = [0, 0xff, 0xffff, 0xffffff][sh]
        wr(addr & ~3, 4, ((g32(b, rt) << (8 * sh)) & M32) | (mem & mask))
    elif name == 'sdl':
        mem = rd(addr & ~7, 8)
        mask = (M64 << (8 * (sh8 + 1))) & M64 if sh8 < 7 else 0
        wr(addr & ~7, 8, (g64(b, rt) >> (56 - 8 * sh8)) | (mem & mask))
    elif name == 'sdr':
        mem = rd(addr & ~7, 8)
        mask = (M64 >> (64 - 8 * sh8)) if sh8 else 0
        wr(addr & ~7, 8, ((g64(b, rt) << (8 * sh8)) & M64) | (mem & mask))
    elif name == 'lwc1':
        s.f[rt] = bitsf(rd(addr, 4))
    elif name == 'swc1':
        wr(addr, 4, fbits(b.f[rt]))
    elif name == 'lqc2':
        v = rd(addr & ~15, 16)
        if rt:
            s.vf[rt] = [bitsf((v >> (32 * k)) & M32) for k in range(4)]
    elif name == 'sqc2':
        v = 0
        for k in range(4):
            v |= fbits(b.vf[rt][k]) << (32 * k)
        wr(addr & ~15, 16, v)


def vu_ref(name, c, b, s, ignore):
    ft, fs, fd = c.rt, c.rd, c.sa
    lanes = c.lanes()
    vf = b.vf
    acc = b.acc
    if name in ('viadd', 'visub', 'viand', 'vior', 'viaddi'):
        it, is_, id_ = c.rt & 15, c.rd & 15, c.sa & 15
        a, bb = b.vi[is_], b.vi[it]
        if name == 'viaddi':
            if it:
                s.vi[it] = (a + sx(c.sa, 5)) & 0xFFFF
            return
        r = {'viadd': a + bb, 'visub': a - bb, 'viand': a & bb, 'vior': a | bb}[name]
        if id_:
            s.vi[id_] = r & 0xFFFF
        return

    def write(dst_is_acc, reg, fn):
        for k in lanes:
            val = fn(k)
            if dst_is_acc:
                s.acc[k] = val
            elif reg:
                s.vf[reg][k] = val

    bc = c.bc
    two_op = {
        'vadd': lambda k: add(vf[fs][k], vf[ft][k]), 'vsub': lambda k: sub(vf[fs][k], vf[ft][k]),
        'vmul': lambda k: mul(vf[fs][k], vf[ft][k]), 'vmadd': lambda k: madd(acc[k], vf[fs][k], vf[ft][k]),
        'vmsub': lambda k: msub(acc[k], vf[fs][k], vf[ft][k]), 'vmax': lambda k: max(vf[fs][k], vf[ft][k]),
        'vmini': lambda k: min(vf[fs][k], vf[ft][k]),
        'vaddbc': lambda k: add(vf[fs][k], vf[ft][bc]), 'vsubbc': lambda k: sub(vf[fs][k], vf[ft][bc]),
        'vmulbc': lambda k: mul(vf[fs][k], vf[ft][bc]), 'vmaddbc': lambda k: madd(acc[k], vf[fs][k], vf[ft][bc]),
        'vmsubbc': lambda k: msub(acc[k], vf[fs][k], vf[ft][bc]), 'vmaxbc': lambda k: max(vf[fs][k], vf[ft][bc]),
        'vminibc': lambda k: min(vf[fs][k], vf[ft][bc]),
        'vmulq': lambda k: mul(vf[fs][k], b.q), 'vmuli': lambda k: mul(vf[fs][k], b.i),
        'vmaxi': lambda k: max(vf[fs][k], b.i), 'vminii': lambda k: min(vf[fs][k], b.i),
        'vaddq': lambda k: add(vf[fs][k], b.q), 'vaddi': lambda k: add(vf[fs][k], b.i),
        'vsubq': lambda k: sub(vf[fs][k], b.q), 'vsubi': lambda k: sub(vf[fs][k], b.i),
        'vmaddq': lambda k: madd(acc[k], vf[fs][k], b.q), 'vmaddi': lambda k: madd(acc[k], vf[fs][k], b.i),
        'vmsubq': lambda k: msub(acc[k], vf[fs][k], b.q), 'vmsubi': lambda k: msub(acc[k], vf[fs][k], b.i),
    }
    to_acc = {
        'vadda': lambda k: add(vf[fs][k], vf[ft][k]), 'vsuba': lambda k: sub(vf[fs][k], vf[ft][k]),
        'vmula': lambda k: mul(vf[fs][k], vf[ft][k]), 'vmadda': lambda k: madd(acc[k], vf[fs][k], vf[ft][k]),
        'vmsuba': lambda k: msub(acc[k], vf[fs][k], vf[ft][k]),
        'vaddabc': lambda k: add(vf[fs][k], vf[ft][bc]), 'vsubabc': lambda k: sub(vf[fs][k], vf[ft][bc]),
        'vmulabc': lambda k: mul(vf[fs][k], vf[ft][bc]),
        'vmaddabc': lambda k: madd(acc[k], vf[fs][k], vf[ft][bc]),
        'vmsubabc': lambda k: msub(acc[k], vf[fs][k], vf[ft][bc]),
        'vmulaq': lambda k: mul(vf[fs][k], b.q), 'vmulai': lambda k: mul(vf[fs][k], b.i),
        'vaddaq': lambda k: add(vf[fs][k], b.q), 'vaddai': lambda k: add(vf[fs][k], b.i),
        'vsubaq': lambda k: sub(vf[fs][k], b.q), 'vsubai': lambda k: sub(vf[fs][k], b.i),
        'vmaddaq': lambda k: madd(acc[k], vf[fs][k], b.q), 'vmaddai': lambda k: madd(acc[k], vf[fs][k], b.i),
        'vmsubaq': lambda k: msub(acc[k], vf[fs][k], b.q), 'vmsubai': lambda k: msub(acc[k], vf[fs][k], b.i),
    }
    yzx = [1, 2, 0]
    zxy = [2, 0, 1]
    if name in two_op:
        write(False, fd, two_op[name])
    elif name in to_acc:
        write(True, 0, to_acc[name])
    elif name == 'vopmsub':
        for k in range(3):
            if k in lanes and fd:
                s.vf[fd][k] = msub(acc[k], vf[fs][yzx[k]], vf[ft][zxy[k]])
        ignore.add('vf_w')
    elif name == 'vopmula':
        for k in range(3):
            if k in lanes:
                s.acc[k] = mul(vf[fs][yzx[k]], vf[ft][zxy[k]])
        ignore.add('acc_w')
    elif name.startswith('vitof'):
        n = int(name[5:])
        write(False, ft, lambda k: f32(sx(fbits(vf[fs][k]), 32) / float(1 << n)))
    elif name.startswith('vftoi'):
        n = int(name[5:])

        def conv(k):
            x = float(vf[fs][k]) * (1 << n)
            v = int(x) if abs(x) < 2147483648.0 else (0x7FFFFFFF if x > 0 else -0x80000000)
            return bitsf(v & M32)
        write(False, ft, conv)
        ignore.add('vf_bits')
    elif name == 'vabs':
        write(False, ft, lambda k: f32(abs(vf[fs][k])))
    elif name == 'vmove':
        write(False, ft, lambda k: vf[fs][k])
    elif name == 'vmr32':
        write(False, ft, lambda k: vf[fs][(k + 1) % 4])
    elif name == 'vdiv':
        s.q = Exp(fdiv(vf[fs][c.fsf], vf[ft][c.ftf]))
    elif name == 'vsqrt':
        s.q = Exp(ps2(np.sqrt(abs(float(vf[ft][c.ftf])))))
    elif name == 'vrsqrt':
        s.q = Exp(fdiv(vf[fs][c.fsf], f32(np.sqrt(abs(float(vf[ft][c.ftf]))))))
    elif name == 'vmtir':
        it = c.rt & 15
        if it:
            s.vi[it] = fbits(vf[fs][c.fsf]) & 0xFFFF
    elif name == 'vmfir':
        is_ = c.rd & 15
        write(False, ft, lambda k: bitsf(sx(b.vi[is_], 16) & M32))
    else:
        raise KeyError(name)


# ---------------------------------------------------------------- comparison
def fval(x):
    return x.v if isinstance(x, Exp) else x


def compare(exp, got, ignore):
    diffs = []
    for r in range(32):
        if exp.gpr[r] != got.gpr[r]:
            diffs.append(('r%d' % r, hex(exp.gpr[r]), hex(got.gpr[r])))
    for nm in ('hi', 'lo', 'hi1', 'lo1'):
        e, g = getattr(exp, nm), getattr(got, nm)
        if 'hilo_odd_words' in ignore:
            e &= M32
            g &= M32
        if e != g:
            diffs.append((nm, hex(e), hex(g)))
    if exp.sa != got.sa:
        diffs.append(('sa', exp.sa, got.sa))
    for r in range(32):
        e, g = exp.f[r], got.f[r]
        if isinstance(e, Exp):
            if not close(e, g):
                diffs.append(('f%d' % r, float(e.v), float(g)))
        elif fbits(e) != fbits(g) and not (e == 0 and g == 0):
            diffs.append(('f%d' % r, float(e), float(g)))
    if isinstance(exp.facc, Exp) and not close(exp.facc, got.facc) or (
            not isinstance(exp.facc, Exp) and fbits(exp.facc) != fbits(got.facc)):
        diffs.append(('facc', float(fval(exp.facc)), float(got.facc)))
    if (exp.fcr31 ^ got.fcr31) & (1 << 23):
        diffs.append(('fcr31.C', (exp.fcr31 >> 23) & 1, (got.fcr31 >> 23) & 1))
    for r in range(32):
        for k in range(4):
            if 'vf_w' in ignore and k == 3:
                continue
            e, g = exp.vf[r][k], got.vf[r][k]
            if isinstance(e, Exp):
                ok = close(e, g)
            else:
                ok = fbits(e) == fbits(g) or (e == 0 and g == 0 and 'vf_bits' not in ignore)
            if not ok:
                diffs.append(('vf%d.%s' % (r, 'xyzw'[k]), float(fval(e)), float(g)))
    if exp.vi != got.vi:
        for k in range(16):
            if exp.vi[k] != got.vi[k]:
                diffs.append(('vi%d' % k, exp.vi[k], got.vi[k]))
    for nm in ('q',):
        e, g = getattr(exp, nm), getattr(got, nm)
        if not close(e, g) if isinstance(e, Exp) else fbits(e) != fbits(g):
            diffs.append((nm, float(fval(e)), float(g)))
    if exp.mem != got.mem:
        for o in range(len(exp.mem)):
            if exp.mem[o] != got.mem[o]:
                diffs.append(('mem[%06x]' % (MEM_WINDOW + o), hex(exp.mem[o]), hex(got.mem[o])))
                break
    for k in range(4):
        if 'acc_w' in ignore and k == 3:
            continue
        e, g = exp.acc[k], got.acc[k]
        ok = close(e, g) if isinstance(e, Exp) else (fbits(e) == fbits(g) or (e == 0 and g == 0))
        if not ok:
            diffs.append(('acc.%s' % 'xyzw'[k], float(fval(e)), float(g)))
    return diffs


def main():
    results, manifest = sys.argv[1], sys.argv[2]
    verbose = '-v' in sys.argv
    names = {}
    for line in open(manifest):
        idx, raw, name = line.split()
        names[int(idx)] = name
    data = open(results, 'rb').read()
    rec = 8 + 2 * SNAP_SIZE
    stats = defaultdict(lambda: [0, 0, None])
    unknown = set()
    for off in range(0, len(data), rec):
        idx, raw = struct.unpack_from('<II', data, off)
        before = State(struct.unpack_from(SNAP_FMT, data, off + 8))
        after = State(struct.unpack_from(SNAP_FMT, data, off + 8 + SNAP_SIZE))
        name = names[idx]
        exp, ignore = ref(name, Ctx(raw), before)
        if exp is None:
            unknown.add(name)
            continue
        st = stats[name]
        st[0] += 1
        diffs = compare(exp, after, ignore)
        if diffs:
            st[1] += 1
            if st[2] is None:
                st[2] = (raw, diffs[:6])
    bad = {k: v for k, v in stats.items() if v[1]}
    print('checked %d instructions, %d trials; %d instructions disagree' %
          (len(stats), sum(v[0] for v in stats.values()), len(bad)))
    for name in sorted(bad, key=lambda k: -bad[k][1]):
        total, nbad, (raw, diffs) = bad[name]
        print('  %-10s %4d/%-4d raw=%08x  %s' % (name, nbad, total, raw,
                                                  '; '.join('%s exp %s got %s' % d for d in diffs)))
    if unknown:
        print('no reference for:', ' '.join(sorted(unknown)))


if __name__ == '__main__':
    main()
