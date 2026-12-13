#!/usr/bin/env python3
"""Attributes JFR execution samples (text from `jfr print --events jdk.ExecutionSample`) whose stack
contains a frame matching TARGET to the first program frame (eco.program.*) below the runtime frames.
Usage: jfr_callers.py <esfull.txt> <target-regex> [topN]"""
import re, sys, collections
path, target = sys.argv[1], re.compile(sys.argv[2])
top = int(sys.argv[3]) if len(sys.argv) > 3 else 25
total = hits = leaf_hits = 0
callers = collections.Counter(); callees = collections.Counter(); leaves = collections.Counter(); tmeth = collections.Counter()
def flush(frames):
    global total, hits, leaf_hits
    if not frames: return
    total += 1
    idx = next((i for i, f in enumerate(frames) if target.search(f)), None)
    if idx is None: return
    hits += 1
    if idx == 0: leaf_hits += 1
    tmeth[frames[idx]] += 1
    leaves[frames[0]] += 1
    prog = next((f for f in frames[idx + 1:] if f.startswith('eco.program.')), '(none)')
    callers[prog] += 1
    if idx >= 1: callees[' <- '.join(frames[max(0,idx-2):idx][::-1])] += 1
frames = None
with open(path, errors='replace') as fh:
    for line in fh:
        s = line.strip()
        if s.startswith('jdk.ExecutionSample'):
            flush(frames); frames = []
        elif frames is not None and s.startswith(('eco.', 'java.', 'jdk.', 'sun.')) and '(' in s:
            frames.append(re.sub(r'\(.*', '', s))
flush(frames)
print(f'samples {total}, with target on stack {hits} ({100*hits/max(total,1):.2f}%), target is leaf {leaf_hits}')
print('-- outermost-matching target method:'); [print(f'{n:7d} {m}') for m, n in tmeth.most_common(10)]
print('-- leaf frames:'); [print(f'{n:7d} {m}') for m, n in leaves.most_common(10)]
print('-- first program caller:'); [print(f'{n:7d} {100*n/max(hits,1):5.1f}% {m}') for m, n in callers.most_common(top)]
print('-- frames the target calls into (callee chain, outer first):'); [print(f'{n:7d} {m}') for m, n in callees.most_common(top)]
