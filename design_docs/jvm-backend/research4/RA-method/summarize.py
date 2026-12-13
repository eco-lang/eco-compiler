#!/usr/bin/env python3
"""Summarise run_bench.sh output: per configuration, median over forks of the per-fork median ns/call,
min over forks of the min, median bytes/call. usage: summarize.py RESULTS"""
import sys, re, statistics, collections
d = collections.defaultdict(list)
for l in open(sys.argv[1]):
    m = re.match(r'RESULT (\S+) (\S+) (\d+) ns_med=([\d.]+) ns_min=([\d.]+) bytes=([\d.]+) check=(-?\d+)', l)
    if m: d[(m[1], m[3], m[2])].append((float(m[4]), float(m[5]), float(m[6]), m[7]))
print('| pattern | poll/sub | lowering | ns/call (median of forks) | ns/call (best) | bytes/call | forks | check |')
print('|---|---|---|---|---|---|---|---|')
for (p, poll, v), rs in sorted(d.items(), key=lambda x: (x[0][0], int(x[0][1]), x[0][2])):
    print(f'| {p} | {poll} | {v} | {statistics.median(r[0] for r in rs):.2f} | {min(r[1] for r in rs):.2f} | {statistics.median(r[2] for r in rs):.1f} | {len(rs)} | {rs[0][3][-6:]} |')
