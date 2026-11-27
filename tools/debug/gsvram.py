"""Decode buffers from a GS memory dump (PS2X_GS_VRAMDUMP -> gs_vram_<k>.bin) to PNG.

usage: gsvram.py <dump> <out.png> <bp_blocks> <bw_64px> <psm_hex> <width> <height> [channel]
  channel: rgb (default), a (alpha as grey), z (depth, normalized)
Swizzle tables follow the GS manual / PCSX2 GSTables.
"""
import struct, sys, zlib

BT32 = [[0, 1, 4, 5, 16, 17, 20, 21], [2, 3, 6, 7, 18, 19, 22, 23],
        [8, 9, 12, 13, 24, 25, 28, 29], [10, 11, 14, 15, 26, 27, 30, 31]]
BT32Z = [[24, 25, 28, 29, 8, 9, 12, 13], [26, 27, 30, 31, 10, 11, 14, 15],
         [16, 17, 20, 21, 0, 1, 4, 5], [18, 19, 22, 23, 2, 3, 6, 7]]
CT32 = [[0, 1, 4, 5, 8, 9, 12, 13], [2, 3, 6, 7, 10, 11, 14, 15],
        [16, 17, 20, 21, 24, 25, 28, 29], [18, 19, 22, 23, 26, 27, 30, 31],
        [32, 33, 36, 37, 40, 41, 44, 45], [34, 35, 38, 39, 42, 43, 46, 47],
        [48, 49, 52, 53, 56, 57, 60, 61], [50, 51, 54, 55, 58, 59, 62, 63]]
BT16 = [[0, 2, 8, 10], [1, 3, 9, 11], [4, 6, 12, 14], [5, 7, 13, 15],
        [16, 18, 24, 26], [17, 19, 25, 27], [20, 22, 28, 30], [21, 23, 29, 31]]
BT16S = [[0, 2, 16, 18], [1, 3, 17, 19], [8, 10, 24, 26], [9, 11, 25, 27],
         [4, 6, 20, 22], [5, 7, 21, 23], [12, 14, 28, 30], [13, 15, 29, 31]]
BT16Z = [[24, 26, 16, 18], [25, 27, 17, 19], [28, 30, 20, 22], [29, 31, 21, 23],
         [8, 10, 0, 2], [9, 11, 1, 3], [12, 14, 4, 6], [13, 15, 5, 7]]
BT16SZ = [[24, 26, 8, 10], [25, 27, 9, 11], [16, 18, 0, 2], [17, 19, 1, 3],
          [28, 30, 12, 14], [29, 31, 13, 15], [20, 22, 4, 6], [21, 23, 5, 7]]
CT16 = [[0, 2, 8, 10, 16, 18, 24, 26, 1, 3, 9, 11, 17, 19, 25, 27],
        [4, 6, 12, 14, 20, 22, 28, 30, 5, 7, 13, 15, 21, 23, 29, 31]]
VRAM = 4 * 1024 * 1024


def addr32(bp, bw, x, y, bt):
    page = (bp >> 5) + (y >> 5) * bw + (x >> 6)
    block = (bp & 31) + bt[(y >> 3) & 3][(x >> 3) & 7]
    return ((page * 8192) + block * 256 + CT32[y & 7][x & 7] * 4) % VRAM


def addr16(bp, bw, x, y, bt):
    page = (bp >> 5) + (y >> 6) * bw + (x >> 6)
    block = (bp & 31) + bt[(y >> 3) & 7][(x >> 4) & 3]
    return ((page * 8192) + block * 256 + ((y >> 1) & 3) * 64 + CT16[y & 1][x & 15] * 2) % VRAM


def read(v, bp, bw, psm, x, y):
    if psm in (0x00, 0x01):
        return struct.unpack_from('<I', v, addr32(bp, bw, x, y, BT32))[0]
    if psm in (0x30, 0x31):
        return struct.unpack_from('<I', v, addr32(bp, bw, x, y, BT32Z))[0]
    table = {0x02: BT16, 0x0A: BT16S, 0x32: BT16Z, 0x3A: BT16SZ}[psm]
    return struct.unpack_from('<H', v, addr16(bp, bw, x, y, table))[0]


def to_rgba(psm, p):
    if psm in (0x02, 0x0A):
        return ((p & 31) << 3, ((p >> 5) & 31) << 3, ((p >> 10) & 31) << 3, 0x80 if p & 0x8000 else 0)
    return (p & 255, (p >> 8) & 255, (p >> 16) & 255, (p >> 24) & 255)


def write_png(path, w, h, rows):
    raw = b''.join(b'\x00' + bytes(r) for r in rows)
    def chunk(t, d):
        return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b'')
    open(path, 'wb').write(png)


def main():
    dump, out = sys.argv[1], sys.argv[2]
    bp, bw, psm, w, h = int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5], 16), int(sys.argv[6]), int(sys.argv[7])
    channel = sys.argv[8] if len(sys.argv) > 8 else 'rgb'
    v = open(dump, 'rb').read()
    vals = [[read(v, bp, bw, psm, x, y) for x in range(w)] for y in range(h)]
    rows = []
    if channel == 'z':
        mask = 0xFFFFFF if psm == 0x31 else (0xFFFF if psm in (0x32, 0x3A) else 0xFFFFFFFF)
        flat = [p & mask for r in vals for p in r]
        lo, hi = min(flat), max(flat)
        span = max(1, hi - lo)
        for r in vals:
            row = []
            for p in r:
                g = ((p & mask) - lo) * 255 // span
                row += [g, g, g]
            rows.append(row)
        print('z range', hex(lo), hex(hi))
    else:
        for r in vals:
            row = []
            for p in r:
                c = to_rgba(psm, p)
                if channel == 'a':
                    a = min(255, c[3] * 2)
                    row += [a, a, a]
                else:
                    row += [min(255, c[0]), min(255, c[1]), min(255, c[2])]
            rows.append(row)
    write_png(out, w, h, rows)


main()
