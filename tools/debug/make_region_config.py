"""Turn ps2_analyzer output for a new region into a config/<name>.toml.in template.

Applies the same hand edits the PAL template carries (see the comments in config/gow2_sces54206.toml.in):
  * input/output paths become the @ELF_PATH@ / @OUTPUT_DIR@ placeholders gow2-setup fills in;
  * newlib's double sin/pow/sqrt/fabs/floor are recompiled (entry points), not stubbed;
  * none of the analyzer's "self-modifying code" NOP patches are applied;
  * with a generated directory from a first recompile: bogus functions inside .data are skipped and
    functions the analyzer folded into their predecessor become entry points.

usage: make_region_config.py <analyzer.toml> <out.toml.in> <title> <data_start_hex> [generated_dir]

Run it once without generated_dir, recompile with the result, then run it again with the generated directory.
With --compare <other.toml.in> as the last two arguments it also prints stub/entry names that differ.
"""
import glob
import os
import re
import sys

MATH = ('sin', 'pow', 'sqrt', 'fabs', 'floor')
MATH_NOTE = '''# newlib double-precision math. Do NOT stub these: they take doubles in integer registers ($a0) and return them in
# $v0, while the runtime's sin/sqrt/pow/floor/fabs stubs are the float versions ($f12 -> $f0). The game's own code
# (soft-double helpers) is recompiled instead.
'''
INSN = re.compile(r'^    // (0x[0-9a-f]+): (0x[0-9a-f]+)  +(.*)$', re.M)


def section(lines, key):
    """Returns (first, last) line indexes of `key = [ ... ]`."""
    first = next(i for i, l in enumerate(lines) if re.match(r'%s\s*=\s*\[' % key, l))
    last = first if lines[first].rstrip().endswith(']') else next(
        i for i in range(first + 1, len(lines)) if lines[i].strip() == ']')
    return first, last


def names(lines, key):
    first, last = section(lines, key)
    return [m.group(1) for l in lines[first:last + 1] for m in [re.search(r'"([^"@]+)(@0x[0-9A-Fa-f]+)?"', l)] if m]


def scan_generated(gen_dir, data_start):
    files = glob.glob(os.path.join(gen_dir, '*.cpp'))
    starts, data_subs, folded = set(), [], set()
    parsed = []
    for path in files:
        m = re.search(r'_0x([0-9a-f]+)\.cpp$', os.path.basename(path))
        if not m:
            continue
        addr = int(m.group(1), 16)
        starts.add(addr)
        base = os.path.basename(path)
        if addr >= data_start and base.startswith('sub_'):
            data_subs.append('sub_%08X' % addr)
        parsed.append(path)
    for path in parsed:
        ins = [(int(a, 16), d.strip()) for a, _, d in INSN.findall(open(path, encoding='utf-8', errors='replace').read())]
        for i in range(1, len(ins)):
            addr, text = ins[i]
            if addr in starts or addr >= data_start or not re.match(r'addiu +\$sp, \$sp, -0x', text):
                continue
            j = i - 1
            while j >= 0 and ins[j][1] == 'nop':
                j -= 1
            if any(ins[k][1].startswith('jr ') and '$ra' in ins[k][1] for k in range(max(0, j - 1), j + 1)):
                folded.add(addr)
    return sorted(data_subs), sorted(folded)


def main():
    args = sys.argv[1:]
    compare = None
    if '--compare' in args:
        i = args.index('--compare')
        compare = args[i + 1]
        del args[i:i + 2]
    src, dst, title, data_start = args[0], args[1], args[2], int(args[3], 16)
    gen_dir = args[4] if len(args) > 4 else None
    lines = open(src, encoding='utf-8').read().split('\n')

    for i, l in enumerate(lines):
        if re.match(r'input\s*=', l):
            lines[i] = 'input = "@ELF_PATH@"'
        elif re.match(r'output\s*=', l):
            lines[i] = 'output = "@OUTPUT_DIR@/"'

    first, last = section(lines, 'stubs')
    moved = []
    for i in range(last, first, -1):
        m = re.search(r'"(%s)@0x[0-9A-Fa-f]+"' % '|'.join(MATH), lines[i])
        if m:
            moved.insert(0, lines.pop(i).rstrip())
    if len(moved) != len(MATH):
        sys.exit('expected %d math stubs, found %d' % (len(MATH), len(moved)))

    # The PAL template lists sceCdReadDvdDualInfo under both stubs and entry_points; keep the two alike.
    dual = [l.rstrip() for l in lines[first:last] if '"sceCdReadDvdDualInfo@' in l]

    data_subs, folded = scan_generated(gen_dir, data_start) if gen_dir else ([], [])

    first, last = section(lines, 'entry_points')
    known = {int(x, 16) for l in lines for x in re.findall(r'@0x([0-9A-Fa-f]+)"', l)}
    extra = ['  "ptr_target_%06X@0x%08X",' % (a, a) for a in folded if a not in known]
    if extra:
        extra.insert(0, '# Function starts the analyzer folded into the previous function (reached only through pointers).\n'
                        '# Found with tools/debug/make_region_config.py.')
    lines[last:last] = dual + extra
    lines[first + 1:first + 1] = MATH_NOTE.rstrip('\n').split('\n') + moved

    first, last = section(lines, 'skip')
    skip = ['# Heuristic "functions" inside .data (from 0x%X): float tables and VU microcode, never called from EE code.' % data_start,
            'skip = ['] + ['  "%s",' % s for s in data_subs] + [']']
    lines[first:last + 1] = skip

    first, last = section(lines, 'instructions')
    dropped = last - first - 1
    lines[first:last + 1] = [
        '# The analyzer proposed NOP-ing %d "potential self-modifying code" stores. They are ordinary stores to' % max(dropped, 0),
        '# globals in .data, which this ELF maps as executable, so none are applied (see the PAL template).',
        'instructions = []']

    header = ['# God of War II (%s) - ps2recomp configuration template.' % title,
              "# gow2-setup fills in the ELF and output paths for the user's own install.",
              '# Made from ps2_analyzer output with tools/debug/make_region_config.py.', '']
    open(dst, 'w', encoding='utf-8', newline='\n').write('\n'.join(header + lines))
    print('wrote %s: %d math entries moved, %d .data skips, %d folded entry points, %d patches dropped'
          % (dst, len(moved), len(data_subs), max(len(extra) - 1, 0), dropped))

    if compare:
        other = open(compare, encoding='utf-8').read().split('\n')
        mine = open(dst, encoding='utf-8').read().split('\n')
        for key in ('stubs', 'entry_points'):
            a = {n for n in names(mine, key) if not n.startswith('ptr_target_')}
            b = {n for n in names(other, key) if not n.startswith('ptr_target_')}
            print('%s only here: %s' % (key, sorted(a - b)))
            print('%s only in %s: %s' % (key, os.path.basename(compare), sorted(b - a)))


if __name__ == '__main__':
    main()
