"""Summarize a PS2X_GS_TRACE log (gs_trace.txt) into draw passes.

usage: gstrace.py gs_trace.txt [max_passes]
Consecutive primitives with the same type, target, texture, blend and test
state are merged; each pass prints its primitive count and the bounding box of
its positions and texture coordinates.
"""
import re, sys

def parse(path):
    cmds = []
    cur = None
    for line in open(path):
        if line.startswith('PRIM'):
            cur = {'kind': 'PRIM', 'hdr': line.strip(), 'v': []}
            cmds.append(cur)
        elif line.startswith('  v') and cur is not None:
            m = re.search(r'xy=([-\d.]+),([-\d.]+) z=(\S+) rgba=(\d+),(\d+),(\d+),(\d+) stq=(\S+),(\S+),(\S+) uv=(\d+),(\d+)', line)
            cur['v'].append(tuple(float(x) for x in m.groups()))
        else:
            cur = None
            cmds.append({'kind': line.split()[0], 'hdr': line.strip()})
    return cmds

def key(h):
    # everything except vertices
    return h

def main():
    cmds = parse(sys.argv[1])
    limit = int(sys.argv[2]) if len(sys.argv) > 2 else 400
    passes = []
    for c in cmds:
        if c['kind'] != 'PRIM':
            passes.append([c['hdr'], 1, None, None])
            continue
        if passes and passes[-1][0] == c['hdr']:
            p = passes[-1]
            p[1] += 1
        else:
            p = [c['hdr'], 1, [1e9, 1e9, -1e9, -1e9], [1e9, 1e9, -1e9, -1e9]]
            passes.append(p)
        for v in c['v']:
            x, y, z, r, g, b, a, s, t, q, u, vv = v
            bb = p[2]; bb[0] = min(bb[0], x); bb[1] = min(bb[1], y); bb[2] = max(bb[2], x); bb[3] = max(bb[3], y)
            tb = p[3]
            if 'fst=1' in c['hdr']:
                tu, tv = u / 16.0, vv / 16.0
            else:
                tu, tv = (s / q if q else 0), (t / q if q else 0)
            tb[0] = min(tb[0], tu); tb[1] = min(tb[1], tv); tb[2] = max(tb[2], tu); tb[3] = max(tb[3], tv)
    for i, (h, n, bb, tb) in enumerate(passes[:limit]):
        if bb is None:
            print('%4d  %s' % (i, h))
        else:
            print('%4d  x%-4d %s' % (i, n, h))
            print('        pos %.0f,%.0f-%.0f,%.0f  tex %.3g,%.3g-%.3g,%.3g' % (bb[0], bb[1], bb[2], bb[3], tb[0], tb[1], tb[2], tb[3]))

main()
