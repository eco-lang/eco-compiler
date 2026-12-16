#!/usr/bin/env python3
"""jvm-box-census-report.py: sums run-time box census files (the agent's per-site TSVs,
test/jvm/tools/boxcensus/README.md) and prints totals, the causes and the top sites.

Usage: jvm-box-census-report.py [--label L] [--top N] [--tsv OUT] FILE|DIR...
  FILE   a census TSV (census=FILE); DIR: every *.tsv under it that is a census (e.g. a runner's
         <run dir>/box-census/)
  --tsv  also write the per-cause table (cause boxes allocating bytes sites share)
Causes are the agent's (README.md "Causes"): A1 apply-arg, E1 entry-result, P1 pap-capture, K1
kernel-arg, D1 dbg, W1 wide, S1 shape-get, KJ kernel, KI Java-internal, RC closure runtime, RJ runtime...
"""
import collections
import os
import sys

HEADER = 'site\tkind\tcause\tclass\tmethod\tline\ttarget\tcount\tallocating\tbytes\tallowed'


def files(args):
    for a in args:
        if os.path.isdir(a):
            for root, _, names in os.walk(a):
                for n in sorted(names):
                    if n.endswith('.tsv') and not n.endswith('.stacks.tsv'):
                        yield os.path.join(root, n)
        else:
            yield a


def main(argv):
    label, top, tsv, paths = 'census', 20, None, []
    it = iter(argv)
    for a in it:
        if a == '--label':
            label = next(it)
        elif a == '--top':
            top = int(next(it))
        elif a == '--tsv':
            tsv = next(it)
        elif a in ('-h', '--help'):
            print(__doc__)
            return 0
        else:
            paths.append(a)
    kinds = collections.Counter()
    causes = collections.defaultdict(lambda: [0, 0, 0, 0])
    sites = collections.defaultdict(lambda: [0, 0])
    events = collections.Counter()
    total = alloc = nbytes = 0
    programs = 0
    for f in files(paths):
        with open(f, encoding='utf-8') as fh:
            first = fh.readline().rstrip('\n')
            if first != HEADER:
                continue
            programs += 1
            for line in fh:
                c = line.rstrip('\n').split('\t')
                if len(c) < 10:
                    continue
                n, a, b = int(c[7]), int(c[8]), int(c[9])
                if c[1] == 'event':
                    events[c[2]] += n
                    continue
                kinds[c[1]] += n
                total += n
                alloc += a
                nbytes += b
                cs = causes[c[2]]
                cs[0] += n
                cs[1] += a
                cs[2] += b
                cs[3] += 1
                s = sites['%s @ %s.%s%s (%s)' % (c[2], c[3], c[4], ':' + c[5] if c[5] not in ('', '0') else '', c[6])]
                s[0] += n
                s[1] += a
    print('%s: %d census files, %d boxes (Int %d, Float %d, Char %d), %d allocating (%d bytes)' % (
        label, programs, total, kinds['Int'], kinds['Float'], kinds['Char'], alloc, nbytes))
    rows = sorted(causes.items(), key=lambda kv: -kv[1][0])
    for cause, (n, a, b, s) in rows[:top]:
        print('  %12d %6.1f%% %12d alloc  %s' % (n, 100.0 * n / total if total else 0, a, cause))
    if sites:
        print('  top sites:')
        for name, (n, a) in sorted(sites.items(), key=lambda kv: -kv[1][0])[:top]:
            print('  %12d  %s' % (n, name))
    if events:
        print('  events:')
        for e, n in events.most_common(top):
            print('  %12d  %s' % (n, e))
    if tsv:
        with open(tsv, 'w') as f:
            f.write('cause\tboxes\tallocating\tbytes\tsites\tshare\n')
            for cause, (n, a, b, s) in rows:
                f.write('%s\t%d\t%d\t%d\t%d\t%.2f\n' % (cause, n, a, b, s, 100.0 * n / total if total else 0))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
