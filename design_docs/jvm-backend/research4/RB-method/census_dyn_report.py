#!/usr/bin/env python3
"""Summarise box-census agent output (PREFIX.sites.tsv, PREFIX.stacks.tsv).

Usage: census_dyn_report.py [--top N] [--by cause|site|group] [--tsv OUT] [--stacks] PREFIX...
  A PREFIX may be a directory: every *.sites.tsv under it (recursively) is summed.

Cause groups (the first token of the agent's cause):
  E1 entry-result, A1 apply-arg, P1 pap-capture, K1 kernel-arg, D1 dbg, R1 return, J1 join/local,
  L1 listops-arg, C1 direct-call-arg, W1 wide, S1 shape-get (generated shape class get(i)),
  KJ <Kernel.method> (a box made inside a Java kernel), RJ <Class.method> (inside the runtime),
  RT Rt.* (inside Rt, e.g. Rt.debugToString), X1 unclassified.
Counts are box operations (every Long.valueOf / Double.valueOf / ElmChar.of / Rt.box*), `alloc` the
ones that allocate (outside Long's [-128,127] cache and ElmChar's [0,256) table), bytes = 16 per alloc.
"""
import collections
import os
import sys


def files(prefixes):
    for p in prefixes:
        if os.path.isdir(p):
            for root, _, fs in os.walk(p):
                for f in fs:
                    if f.endswith('.sites.tsv'):
                        yield os.path.join(root, f[:-len('.sites.tsv')])
        else:
            yield p


def main(argv):
    top = 25
    by = 'cause'
    out = None
    stacks = False
    prefixes = []
    it = iter(argv)
    for a in it:
        if a == '--top':
            top = int(next(it))
        elif a == '--by':
            by = next(it)
        elif a == '--tsv':
            out = next(it)
        elif a == '--stacks':
            stacks = True
        else:
            prefixes.append(a)
    box = collections.Counter()
    alloc = collections.Counter()
    events = collections.Counter()
    kinds = collections.Counter()
    st = collections.Counter()
    nprog = 0
    for pre in files(prefixes):
        nprog += 1
        site_cause = {}
        try:
            with open(pre + '.sites.tsv') as f:
                next(f)
                for line in f:
                    s, kind, cause, cls, meth, target, n, a, _ = line.rstrip('\n').split('\t')
                    n = int(n)
                    a = int(a)
                    if kind == 'event':
                        events[(cause, cls.split('/')[-1] + '.' + meth)] += n
                        continue
                    if by == 'cause':
                        key = cause
                    elif by == 'group':
                        key = cause.split(' ')[0]
                    else:
                        key = cause + ' @ ' + cls.split('/')[-1] + '.' + meth
                    box[key] += n
                    alloc[key] += a
                    kinds[kind] += n
                    site_cause[s] = cause
        except FileNotFoundError:
            continue
        if stacks and os.path.exists(pre + '.stacks.tsv'):
            with open(pre + '.stacks.tsv') as f:
                next(f)
                for line in f:
                    s, frames, w = line.rstrip('\n').split('\t')
                    if s in site_cause:
                        st[(site_cause[s], frames)] += int(w)
    tb = sum(box.values())
    ta = sum(alloc.values())
    print(f'# programs={nprog} boxes={tb} allocating={ta} bytes={ta * 16} '
          f'Int={kinds["Int"]} Float={kinds["Float"]} Char={kinds["Char"]}')
    for k, n in box.most_common(top):
        print(f'{n}\t{alloc[k]}\t{100.0 * n / tb if tb else 0:.1f}%\t{k}')
    if out:
        with open(out, 'w') as f:
            f.write('key\tboxes\tallocating\tbytes\n')
            for k, n in box.most_common():
                f.write(f'{k}\t{n}\t{alloc[k]}\t{alloc[k] * 16}\n')
    print('# events (calls of boxed-path entry points)')
    agg = collections.Counter()
    for (ev, where), n in events.items():
        agg[ev] += n
    for k, n in agg.most_common(12):
        print(f'{n}\t{k}')
    if stacks:
        print('# sampled stacks (weight 64 each)')
        for (c, fr), n in st.most_common(top):
            print(f'{n}\t{c}\t{fr}')


if __name__ == '__main__':
    main(sys.argv[1:])
