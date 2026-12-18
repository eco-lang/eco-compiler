#!/usr/bin/env python3
"""costfit.py: lowering time per job = base + perOp * ops, fitted by least squares on log time over every job
(speculative and demand) of 05b's D2 unit logs (development set)."""
import glob, csv, math
pts = []
for ev in glob.glob('/tmp/ecorun/predloop/05b-depth-near-wrappers-narrow/probe/*.ulog.events.csv'):
    ops = {}
    for l in open(ev.replace('.events.csv', '.plan.csv')):
        if l[0].isdigit():
            p = l.split(','); ops[int(p[0])] = int(p[1])
    for r in csv.DictReader(l for l in open(ev) if not l.startswith('#')):
        if r['start_s'] and r['lowered_s'] and int(r['unit']) in ops:
            pts.append((ops[int(r['unit'])], (float(r['lowered_s']) - float(r['start_s'])) * 1000))
best = None
for a10 in range(1, 60):
    a = a10 / 10
    for b1000 in range(5, 200):
        b = b1000 / 1000
        e = sum((math.log(a + b * o) - math.log(max(t, 1e-3))) ** 2 for o, t in pts)
        if best is None or e < best[0]:
            best = (e, a, b)
print('jobs', len(pts), 'fit base %.1f ms + %.3f ms/op, mean sq log err %.3f' % (best[1], best[2], best[0] / len(pts)))
