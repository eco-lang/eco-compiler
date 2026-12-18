#!/usr/bin/env python3
"""explore.py: hit rates of offer features on the development set (baseline Bench D2 + D3 unit logs)."""
import math, pickle, sys, os
from collections import defaultdict
sys.path.insert(0, os.path.dirname(__file__))
import llgraph, dataset

FIT = '/tmp/ecorun/predloop/07-best-score-rank/fit'
P = '/tmp/ecorun/predloop/00-setup'
K = '/home/dev/ecorun-keep/predloop-inputs/baseline'
BENCH_RUNS = ['json', 'json-long', 'mandelbrot', 'bytes-dynamic', 'list-prepend-append', 'expr-parser',
              'binary-trees', 'dict', 'word-freq', 'string-search-split-rope', 'hashed-spine']


def runs():
    """-> list of (program, run name, events path)."""
    out = []
    for w in BENCH_RUNS:
        p = f'{K}/probe/{w}.ulog.events.csv'
        if not os.path.exists(p):
            p = f'{P}/probe/{w}.ulog.events.csv'
        out.append(('bench', 'd2-' + w, p))
    out.append(('bench', 'd3-list', f'{P}/d3log/bench___list.ulog.events.csv'))
    out.append(('bench', 'd3-ep1', f'{P}/d3log/bench_expr_parser___warmup_0__.ulog.events.csv'))
    out.append(('hello', 'd3-hello', f'{P}/d3log/hello__.ulog.events.csv'))
    return out


def load_all():
    G = {'bench': dataset.prepare(llgraph.load(f'{FIT}/bench.llvm.mlir', f'{P}/probe/json.ulog', f'{FIT}/bench.pkl')),
         'hello': dataset.prepare(llgraph.load(f'{FIT}/hello.llvm.mlir', f'{P}/d3log/hello__.ulog', f'{FIT}/hello.pkl'))}
    R = []
    for prog, name, ev in runs():
        R += [dict(r, prog=prog) for r in dataset.rows(G[prog], ev, name)]
    return G, R


def table(R, key, title):
    agg = defaultdict(lambda: [0, 0])
    for r in R:
        k = key(r)
        agg[k][0] += 1
        agg[k][1] += r['label']
    print(f'\n{title}')
    for k in sorted(agg, key=str):
        n, h = agg[k]
        print(f'  {str(k):28} n {n:6}  hits {h:5}  rate {100.0 * h / n:5.1f} %')


if __name__ == '__main__':
    G, R = load_all()
    pickle.dump(R, open(f'{FIT}/rows.pkl', 'wb'))
    print('rows', len(R), 'positives', sum(r['label'] for r in R))
    for prog in ('bench', 'hello'):
        Rp = [r for r in R if r['prog'] == prog]
        print(f'\n===== {prog}: rows {len(Rp)} positives {sum(r["label"] for r in Rp)}')
        table(Rp, lambda r: r['depth'], 'depth')
        table(Rp, lambda r: r['how'], 'how (edge from the offering unit)')
        table(Rp, lambda r: r['cat'], 'target category')
        table(Rp, lambda r: (r['depth'], r['how']), 'depth x how')
        table(Rp, lambda r: min(int(math.log2(max(r['ops'], 1))), 12), 'log2 ops')
        table(Rp, lambda r: min(r['fanin'], 8), 'static fan-in')
        table(Rp, lambda r: min(r['pubfan'], 4), 'published fan-in at offer')
        table(Rp, lambda r: min(r['fanout'], 8), 'fan-out')
