"""Find function starts the analyzer folded into the preceding function.

ps2recomp's analyzer only splits functions at addresses it sees called. A function that is reached only
through a function pointer gets merged into the function before it, so the first indirect call to it fails
with "[guest-branch:missing-target]" and the calling thread dies. This scans the generated code for a
stack-frame prologue ("addiu $sp, $sp, -N") right after a "jr $ra" and its delay slot (nop padding
allowed) that is not already a function start, and prints config lines for `entry_points`.

usage: find_folded_functions.py <generated_dir> [config.toml]
With a config, addresses it already lists are skipped.
"""
import glob
import os
import re
import sys

INSN = re.compile(r'^    // (0x[0-9a-f]+): (0x[0-9a-f]+)  +(.*)$', re.M)


def main():
    gen_dir = sys.argv[1]
    known = set()
    if len(sys.argv) > 2:
        known = {int(x, 16) for x in re.findall(r'@0x([0-9A-Fa-f]+)"', open(sys.argv[2], encoding='utf-8').read())}
    files = glob.glob(os.path.join(gen_dir, 'sub_*.cpp'))
    starts = {int(re.search(r'sub_([0-9A-F]+)_', os.path.basename(f)).group(1), 16) for f in files}
    found = set()
    for path in files:
        ins = [(int(a, 16), d.strip()) for a, _, d in INSN.findall(open(path, encoding='utf-8', errors='replace').read())]
        for i in range(1, len(ins)):
            addr, text = ins[i]
            if addr in starts or not re.match(r'addiu +\$sp, \$sp, -0x', text):
                continue
            j = i - 1
            while j >= 0 and ins[j][1] == 'nop':
                j -= 1
            if any(ins[k][1].startswith('jr ') and '$ra' in ins[k][1] for k in range(max(0, j - 1), j + 1)):
                found.add(addr)
    new = sorted(a for a in found if a not in known)
    print('# %d folded function starts, %d not yet in the config' % (len(found), len(new)))
    for a in new:
        print('  "ptr_target_%06X@0x%08X",' % (a, a))


if __name__ == '__main__':
    main()
