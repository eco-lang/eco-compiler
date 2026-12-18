#!/usr/bin/env python3
"""finalkey.py: the rule as eco-run computes it (target score s - ln cost(ops), quantised to a uint8 rank),
evaluated on the development rows against 05b's order and the unquantised model key."""
import json, math, pickle, os
os.environ.setdefault('VARIANT', 'target')
import fit
M = json.load(open(fit.FIT + '/model-target.json'))
W = M['w']
BASE_MS, PER_OP_MS = 1.5, 0.049
SCALE, OFFSET = 16.0, 8.0   # rank = round(16 * (priority + 8)), clamped to 0..255


def target_score(r):
    f = dict(zip(fit.FEATS, fit.feats(r)))
    return sum(W[k] * f[k] for k in fit.FEATS if k not in ('d2', 'd3'))


def priority(r):
    return target_score(r) - math.log(BASE_MS + PER_OP_MS * r['ops'])


def rank(r):
    return max(0, min(255, round(SCALE * (priority(r) + OFFSET))))


R = pickle.load(open(fit.FIT + '/rows.pkl', 'rb'))
ps = [priority(r) for r in R]
print('priority range %.2f .. %.2f; ranks clamped low %d high %d of %d' % (
    min(ps), max(ps), sum(1 for p in ps if SCALE * (p + OFFSET) < 0), sum(1 for p in ps if SCALE * (p + OFFSET) > 255), len(ps)))
print('distinct ranks', len(set(rank(r) for r in R)))
cost = lambda r: (BASE_MS + PER_OP_MS * r['ops']) / 1000
for name, rs in [('bench D2', [r for r in R if r['run'].startswith('d2-')]),
                 ('bench D3', [r for r in R if r['run'] in ('d3-list', 'd3-ep1')]),
                 ('hello D3', [r for r in R if r['run'] == 'd3-hello'])]:
    print(f'\n{name} (cost = linear model):')
    for kn, kf in [('05b (depth, rank, id)', lambda r: (r['depth'], -fit.rank05b(r), r['unit'])),
                   ('07 (depth, rank, id)', lambda r: (r['depth'], -rank(r), r['unit']))]:
        first, lead, urg, nurg = fit.order_metrics(rs, kf, cost)
        print(f'  {kn:24} hits in first 1/3/10 {first[1]:4}/{first[3]:4}/{first[10]:4}  '
              f'lead cost before a hit {lead:7.1f} ms  before an urgent hit (<50 ms, n {nurg}) {urg:7.1f} ms')
