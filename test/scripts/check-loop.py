#!/usr/bin/env python3
"""Reads what check-loop.sh collected and decides (plans/incremental-front-end-05-skip-global-phase.md, R1-R3).

    check-loop.py <out-dir> [<mask>]

For every <program>.s<seed>.stats and .rows below <out-dir>: the counts of differences on the NAMES line must
be 0, and the specs marked from the root rows along the `edge` rows' edges must be exactly the rows marked live.
With 16 in the mask (test.loopCheck), every spec translated alone must have had its reads checked. With 256, the
LAYOUTS line must show that units were generated with the reads of layouts checked, and that the types they may read
were not none in every run. With 512, the READS line must show the same for the reads of other specializations.
Across the seeds of one program the live specs' filing keys, edges and roots must be the same.
Prints the totals of every `lc` count, and the first differences.
"""
import collections
import os
import re
import sys

ZERO = re.compile(r'^lc(EdgeMissing|EdgeDead|MarkMissing|MarkExtra|AloneDiffer|AloneNode|AloneRefs|AloneDemands|AloneDiscarded'
                  r'|AloneStored|AloneWrites|AloneImport|AloneFailed|PartialKeys|Table\w+Bad|Removed\w*Bad)$')


def keys(field):
    return [k for k in field.split(',') if k]


def main():
    out = sys.argv[1]
    mask = int(sys.argv[2]) if len(sys.argv) > 2 else 0
    traced = mask & 16
    totals = collections.Counter()
    bad = []
    programs = collections.defaultdict(dict)
    runs = 0
    for d, _, files in sorted(os.walk(out)):
        if '/builddir.' in d:
            continue
        for f in sorted(files):
            if not f.endswith('.stats'):
                continue
            runs += 1
            base = os.path.join(d, f[:-len('.stats')])
            name = os.path.relpath(base, out)
            counts = {k: int(v) for k, v in re.findall(r'(\w+)=(-?\d+)', open(base + '.stats').read())}
            lc = {k: v for k, v in counts.items() if k.startswith('lc')}
            if not lc:
                bad.append(f'{name}: no lc counts')
            totals.update(lc)
            if traced and (not lc.get('lcTraced') or lc['lcTraced'] != lc['lcAlone']):
                bad.append(f'{name}: {lc.get("lcTraced", 0)} of {lc.get("lcAlone", 0)} specs had their reads checked')
            totals.update({k: counts[k] for k in ('lgUnits', 'lgTypes', 'rgUnits', 'rgAsked') if k in counts})
            if mask & 256 and not counts.get('lgUnits'):
                bad.append(f'{name}: no unit was generated with the reads of layouts checked')
            if mask & 512 and (not counts.get('rgUnits') or not counts.get('rgAsked')):
                bad.append(f'{name}: no unit was generated with the reads of other specializations checked')
            for k, v in lc.items():
                if ZERO.match(k) and v:
                    bad.append(f'{name}: {k}={v}')
            edges, live, roots = {}, set(), set()
            if os.path.exists(base + '.rows'):
                for ln in open(base + '.rows'):
                    r = ln.rstrip('\n').split('\t')
                    if r[0] == 'edge':
                        edges[r[1]] = keys(r[5])
                        if r[3] == '1':
                            live.add(r[1])
                        if r[4] == '1':
                            roots.add(r[1])
                    elif r[0] == 'alone':
                        bad.append(f'{name}: alone {r[2]} {r[1]}: {r[3]}')
            if edges:
                seen, stack = set(), list(roots)
                while stack:
                    k = stack.pop()
                    if k not in seen:
                        seen.add(k)
                        stack += edges.get(k, [])
                totals['marked by this script'] += len(seen)
                if seen != live:
                    bad.append(f'{name}: marked {len(seen)} live {len(live)}: {len(live - seen)} missing, {len(seen - live)} extra')
                m = re.match(r'(.*)\.s(\d+)$', name)
                programs[m.group(1)][m.group(2)] = hash(
                    (frozenset(roots), frozenset((k, tuple(sorted(edges[k]))) for k in live)))
    for prog, seeds in programs.items():
        if len(set(seeds.values())) > 1:
            bad.append(f'{prog}: live specs or their edges differ between seeds {sorted(seeds)}')
    if mask & 256 and not totals['lgTypes']:
        bad.append('the layouts that may be read were none in every run')
    print(f'{runs} runs of {len(programs) or "?"} programs')
    for k in sorted(totals):
        print(f'  {k:28} {totals[k]}')
    for b in bad[:60]:
        print('DIFF', b)
    print(f'{len(bad)} differences')
    return 1 if bad or not runs else 0


sys.exit(main())
