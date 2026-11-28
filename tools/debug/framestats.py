"""Frame-time statistics from a GOW2_FRAMELOG file ("<seconds>,<frame ms>" per game frame).

usage: framestats.py frames.csv [--from S] [--to S] [--budget MS] [--worst N]

Averages hide stutters, so this reports percentiles, the worst frames (with when they happened, to match them
against the log) and how many frames missed the budget (16.7 ms for 60 fps).
"""
import argparse
import sys


def percentile(ordered, fraction):
    if not ordered:
        return 0.0
    index = min(len(ordered) - 1, int(round(fraction * (len(ordered) - 1))))
    return ordered[index]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('log')
    parser.add_argument('--from', dest='start', type=float, default=0.0, help='seconds since the first frame')
    parser.add_argument('--to', dest='end', type=float, default=float('inf'))
    parser.add_argument('--budget', type=float, default=1000.0 / 60.0, help='frame budget in ms')
    parser.add_argument('--worst', type=int, default=8)
    args = parser.parse_args()

    frames = []
    with open(args.log, encoding='ascii', errors='replace') as file:
        for line in file:
            parts = line.strip().split(',')
            if len(parts) != 2:
                continue  # a line cut off when the run was killed
            try:
                when, ms = float(parts[0]), float(parts[1])
            except ValueError:
                continue
            if args.start <= when <= args.end:
                frames.append((when, ms))
    if not frames:
        sys.exit('no frames in that range')

    ordered = sorted(ms for _, ms in frames)
    total = sum(ordered)
    over = sum(1 for ms in ordered if ms > args.budget + 0.05)
    print(f'{len(frames)} frames over {frames[-1][0] - frames[0][0]:.1f} s '
          f'({frames[0][0]:.0f}..{frames[-1][0]:.0f} s)')
    print(f'average {total / len(ordered):.1f} ms ({1000.0 * len(ordered) / total:.1f} fps)')
    print('median {:.1f}  95th {:.1f}  99th {:.1f}  worst {:.1f} ms'.format(
        percentile(ordered, 0.50), percentile(ordered, 0.95), percentile(ordered, 0.99), ordered[-1]))
    print(f'over {args.budget:.1f} ms: {over} frames ({100.0 * over / len(ordered):.1f}%)')
    print(f'over 33.3 ms: {sum(1 for ms in ordered if ms > 33.4)}   over 100 ms: {sum(1 for ms in ordered if ms > 100)}')
    print('worst frames (time s, ms):')
    for when, ms in sorted(frames, key=lambda f: -f[1])[:args.worst]:
        print(f'  {when:9.1f}  {ms:8.1f}')


if __name__ == '__main__':
    main()
