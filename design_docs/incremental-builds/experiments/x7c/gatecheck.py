#!/usr/bin/env python3
"""Counts, per settle, target rows the whole-program re-run writes (wrote>0) and whether the
real pass matched (sane). In spanTop mode, unmatched written rows = gated rows.
Also recomputes owner-spanning per analyze.py's definitions to check they coincide."""
import sys, json, collections
specs = {}; sr = []
for line in open(sys.argv[1]):
    if line.startswith('{"t":"s"'):
        d = json.loads(line); specs[d['id']] = d
    elif line.startswith('["sr"'):
        sr.append(json.loads(line))
own = {i: set(s['oK']) for i, s in specs.items()}
byname = collections.defaultdict(set); byglob = collections.defaultdict(set)
for i, s in specs.items():
    if s['k'] in ('ctor', 'box'):
        byname[s['n']] |= own[i]; byglob[s['m'] + '.' + s['n']] |= own[i]
for tag in ('vc', 'cr', 'vl'):
    rows = [r for r in sr if r[1] == tag]
    w = [r for r in rows if r[3] > 0]
    c = collections.Counter()
    for r in w:
        s = specs[r[2]]
        if tag == 'vc': span = len(byname[s['n']]) > 1
        elif tag == 'cr': span = len(byglob[s['m'] + '.' + s['n']]) > 1
        else: span = None
        c[(('span' if span else 'single') if span is not None else '?', 'matched' if r[4] else 'GATED')] += 1
    print(tag, 'targets', len(rows), 'written', len(w), 'positions', sum(r[3] for r in w), dict(c))
