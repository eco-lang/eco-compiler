#!/usr/bin/env python3
"""tt-perf-under.py ROOT_RE < `perf script -F sym` output — benchmarks/typetable-hash-loop.md: of the samples whose
call stack contains a frame matching ROOT_RE, the leaf symbols (self time under the root), grouped, with the
total. Reads perf script's blank-line-separated samples (first frame = leaf)."""
import re, sys, collections
root = re.compile(sys.argv[1])
leaf = collections.Counter(); total = 0; under = 0
frames = []
def flush():
    global total, under
    if not frames: return
    total += 1
    if any(root.search(f) for f in frames):
        under += 1; leaf[frames[0]] += 1
for line in sys.stdin:
    line = line.rstrip("\n")
    if not line.strip():
        flush(); frames = []; continue
    if line.startswith("\t") or line.startswith(" "):
        parts = line.strip().split(None, 1)
        if len(parts) == 2:
            frames.append(re.sub(r"\+0x[0-9a-f]+$", "", parts[1].split(" (")[0]))
flush()
print("samples %d, under %s: %d (%.2f %%)" % (total, sys.argv[1], under, 100.0 * under / max(total, 1)))
for s, n in leaf.most_common(40):
    print("%7d %6.2f %%  %s" % (n, 100.0 * n / max(under, 1), s))
