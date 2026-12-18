#!/usr/bin/env python3
"""fit.py: logistic offer model on development-set rows (rows.pkl from explore.py), and ordering metrics.

Features (all known to eco-run when a unit is offered; see NOTES.md):
  d2, d3            depth 2 / 3 (depth 1 is the reference level)
  near              the target is a wrapper-only unit the offering unit refers to itself (05b's near wrapper)
  wrap              the target was reached through a wrapper-only unit (a closure the offering unit creates)
  addr              a direct reference that is not a call (address taken, global initialiser)
  sat               the target is a wrapper-only unit of saturated-call entries only
  caf, lambda, helper, ctor   target category by head (eco.caf_memo, `_lambda_`, `_tail_`/`__eco_`, `<Ctor>_$_N`)
  lops              log2(ops) / 10
  lfanin            log2(1 + units referring to the target) / 4
  lfanout           log2(1 + units the target refers to) / 4
Label: the target is first-called after the offer.
"""
import json, math, pickle, sys, os, csv, statistics
from collections import defaultdict

FIT = '/tmp/ecorun/predloop/07-best-score-rank/fit'
VARIANT = os.environ.get('VARIANT', 'target')
FEATS = (['d2', 'd3', 'wgen', 'wsat', 'cloonly', 'caf'] if VARIANT == 'target' else
         ['d2', 'd3', 'near', 'wrap', 'addr', 'sat', 'caf'])
FEATS += ['lambda', 'helper', 'ctor', 'lops', 'lfanin', 'lfanout']


def feats(r):
    f = dict.fromkeys(FEATS, 0.0)
    if r['depth'] == 2: f['d2'] = 1.0
    if r['depth'] >= 3: f['d3'] = 1.0
    h = r['how']
    if r['cat'] == 'wgen': f['wgen'] = 1.0
    if r['cat'] == 'wsat': f['wsat'] = 1.0
    if r['cat'] not in ('wgen', 'wsat') and r['inkind'] == 1: f['cloonly'] = 1.0
    if h == 'near': f['near'] = 1.0
    if h == 'wrap': f['wrap'] = 1.0
    if h == 'addr': f['addr'] = 1.0
    c = r['cat']
    if c == 'wsat': f['sat'] = 1.0
    if c in ('caf', 'cafhoist'): f['caf'] = 1.0
    if c == 'lambda': f['lambda'] = 1.0
    if c == 'helper': f['helper'] = 1.0
    if c == 'ctor': f['ctor'] = 1.0
    f['lops'] = math.log2(max(r['ops'], 1)) / 10.0
    f['lfanin'] = math.log2(1 + r['fanin']) / 4.0
    f['lfanout'] = math.log2(1 + r['fanout']) / 4.0
    return [f[k] for k in FEATS]


def solve(A, v):
    n = len(v)
    M = [row[:] + [v[i]] for i, row in enumerate(A)]
    for c in range(n):
        p = max(range(c, n), key=lambda r: abs(M[r][c]))
        M[c], M[p] = M[p], M[c]
        for r in range(n):
            if r != c and M[r][c] != 0:
                f = M[r][c] / M[c][c]
                for j in range(c, n + 1):
                    M[r][j] -= f * M[c][j]
    return [M[i][n] / M[i][i] for i in range(n)]


def train(R, l2=1e-4, iters=25):
    """Newton (IRLS) on the mean log-loss plus l2/2 |w|^2 (bias not penalised)."""
    X = [[1.0] + feats(r) for r in R]
    y = [r['label'] for r in R]
    n, k = len(X), len(FEATS) + 1
    th = [0.0] * k
    for it in range(iters):
        g = [0.0] * k
        H = [[0.0] * k for _ in range(k)]
        for xi, yi in zip(X, y):
            z = sum(a * c for a, c in zip(th, xi))
            p = 1.0 / (1.0 + math.exp(-max(-30, min(30, z))))
            e = p - yi
            s = p * (1 - p)
            for a in range(k):
                if xi[a] == 0.0:
                    continue
                g[a] += e * xi[a]
                sa = s * xi[a]
                Ha = H[a]
                for c in range(k):
                    if xi[c] != 0.0:
                        Ha[c] += sa * xi[c]
        for a in range(k):
            g[a] /= n
            for c in range(k):
                H[a][c] /= n
            if a:
                g[a] += l2 * th[a]
                H[a][a] += l2
        step = solve(H, g)
        th = [t - s for t, s in zip(th, step)]
    b, w = th[0], th[1:]
    ll = 0.0
    for xi, yi in zip(X, y):
        z = b + sum(a * c for a, c in zip(w, xi[1:]))
        p = min(1 - 1e-9, max(1e-9, 1.0 / (1.0 + math.exp(-z))))
        ll -= yi * math.log(p) + (1 - yi) * math.log(1 - p)
    return b, dict(zip(FEATS, w)), ll / n


def score(model, r):
    b, w = model[0], model[1]
    return b + sum(w[k] * v for k, v in zip(FEATS, feats(r)))


def auc(scores, labels):
    pos = [s for s, l in zip(scores, labels) if l]
    neg = [s for s, l in zip(scores, labels) if not l]
    if not pos or not neg:
        return float('nan')
    allv = sorted([(s, 1) for s in pos] + [(s, 0) for s in neg])
    # rank-sum with ties
    ranks = {}
    i = 0
    rsum = 0.0
    while i < len(allv):
        j = i
        while j < len(allv) and allv[j][0] == allv[i][0]:
            j += 1
        avg = (i + j + 1) / 2.0
        for t in range(i, j):
            if allv[t][1]:
                rsum += avg
        i = j
    return (rsum - len(pos) * (len(pos) + 1) / 2.0) / (len(pos) * len(neg))


def rank05b(r):
    c = r['cat']
    if r['how'] == 'near':
        return 2 if c == 'wgen' else 0
    return 1


def order_metrics(R, key, cost):
    """Per anchor, offers in `key` order (ascending). Returns: hits among the first 1/3/10 offers of each anchor,
    and the mean cost (s, `cost(r)`) lowered before each later-called offer within its anchor (lead cost), and the
    same restricted to offers first-called within 50 ms (urgent)."""
    groups = defaultdict(list)
    for r in R:
        groups[(r['run'], r['anchor'])].append(r)
    first = {1: 0, 3: 0, 10: 0}
    before = []
    urgent = []
    for g in groups.values():
        g.sort(key=key)
        acc = 0.0
        for i, r in enumerate(g):
            if r['label']:
                for n in first:
                    if i < n:
                        first[n] += 1
                before.append(acc)
                if r['dt'] is not None and r['dt'] < 0.05:
                    urgent.append(acc)
            acc += cost(r)
    return first, statistics.mean(before) * 1000, statistics.mean(urgent) * 1000 if urgent else float('nan'), len(urgent)


def cost_model():
    """Lowering time per job (s) by ops: median of the 05b D2 logs' jobs per log2(ops) bucket."""
    import glob
    buckets = defaultdict(list)
    for ev in glob.glob('/tmp/ecorun/predloop/05b-depth-near-wrappers-narrow/probe/*.ulog.events.csv'):
        plan = ev.replace('.events.csv', '.plan.csv')
        ops = {}
        for l in open(plan):
            if l[0].isdigit():
                p = l.split(',')
                ops[int(p[0])] = int(p[1])
        lines = [l for l in open(ev) if not l.startswith('#')]
        for r in csv.DictReader(lines):
            if r['start_s'] and r['lowered_s'] and int(r['unit']) in ops:
                b = int(math.log2(max(ops[int(r['unit'])], 1)))
                buckets[b].append(float(r['lowered_s']) - float(r['start_s']))
    med = {b: statistics.median(v) for b, v in buckets.items()}
    def cost(r):
        b = int(math.log2(max(r['ops'], 1)))
        while b not in med and b > 0:
            b -= 1
        return med.get(b, 0.002)
    return cost, med


def keys(model):
    return {
        '05b (depth, rank, id)': lambda r: (r['depth'], -rank05b(r), r['unit']),
        'depth, score': lambda r: (r['depth'], -score(model, r), r['unit']),
        'score': lambda r: (-score(model, r), r['unit']),
        'depth, score/cost': lambda r: (r['depth'], -(1 / (1 + math.exp(-score(model, r)))) / COST(r), r['unit']),
        'score/cost': lambda r: (-(1 / (1 + math.exp(-score(model, r)))) / COST(r), r['unit']),
    }


COST = None

if __name__ == '__main__':
    R = pickle.load(open(f'{FIT}/rows.pkl', 'rb'))
    COST, med = cost_model()
    print('job cost by log2(ops) bucket (ms):', {b: round(v * 1000, 1) for b, v in sorted(med.items())})
    train_rows = [r for r in R if r['run'].startswith('d2-')]
    test_rows = [r for r in R if not r['run'].startswith('d2-')]
    m = train(train_rows)
    print('\nfit on D2 runs only:', len(train_rows), 'rows; log-loss %.4f' % m[2])
    print('  bias %.3f' % m[0], {k: round(v, 3) for k, v in m[1].items()})
    for name, rs in [('D2 (in-sample)', train_rows), ('D3 bench list', [r for r in test_rows if r['run'] == 'd3-list']),
                     ('D3 bench ep1', [r for r in test_rows if r['run'] == 'd3-ep1']),
                     ('D3 hello', [r for r in test_rows if r['run'] == 'd3-hello'])]:
        print(f'  AUC {name}: model %.3f  depth-only %.3f  05b-key %.3f' % (
            auc([score(m, r) for r in rs], [r['label'] for r in rs]),
            auc([-r['depth'] for r in rs], [r['label'] for r in rs]),
            auc([-(r['depth'] * 3 - rank05b(r)) for r in rs], [r['label'] for r in rs])))
    full = train(R)
    print('\nfit on every dev row:', len(R), 'rows; log-loss %.4f' % full[2])
    print('  bias %.3f' % full[0], {k: round(v, 3) for k, v in full[1].items()})
    json.dump({'bias': full[0], 'w': full[1], 'feats': FEATS, 'rows': len(R),
               'positives': sum(r['label'] for r in R)}, open(f'{FIT}/model.json', 'w'), indent=1)
    for name, rs in [('bench D2', [r for r in R if r['run'].startswith('d2-')]),
                     ('bench D3', [r for r in R if r['run'] in ('d3-list', 'd3-ep1')]),
                     ('hello D3', [r for r in R if r['run'] == 'd3-hello'])]:
        print(f'\nordering within anchors, {name} (model fitted on every dev row):')
        for kn, kf in keys(full).items():
            first, lead, urg, nurg = order_metrics(rs, kf, COST)
            print(f'  {kn:24} hits in first 1/3/10 {first[1]:4}/{first[3]:4}/{first[10]:4}  '
                  f'lead cost before a hit {lead:7.1f} ms  before an urgent hit (<50 ms, n {nurg}) {urg:7.1f} ms')
