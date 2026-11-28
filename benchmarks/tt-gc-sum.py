#!/usr/bin/env python3
"""tt-gc-sum.py RUNS_DIR — benchmarks/typetable-hash-loop.md (TH7g): the GC statistics of each timed run
(the `=== GC Statistics ===` block a self-compile prints to stdout), one row per run and the median per arm."""
import re, sys, os, statistics as st, collections
pats = {
    "minors": r"Minor GC cycles:\s+(\d+)",
    "promoted_M": r"Objects promoted:\s+(\d+)",
    "minor_s": r"Minor GC \(incl\. promotion alloc\):\s+([\d.]+) (s|ms)",
    "majors": r"Major GC cycles:\s+(\d+)",
    "major_s": r"\n\s+Major GC:\s+([\d.]+) (s|ms)",
    "gc_s": r"Total GC/Alloc time:\s+([\d.]+) (s|ms)",
    "tenured_MB": r"tenured \d+ objects, ([\d.]+) MB",
}
d = sys.argv[1]
rows = collections.defaultdict(list)
print("arm\trun\t" + "\t".join(pats))
for f in sorted(os.listdir(d)):
    m = re.match(r"(.+)-r(\d)\.stdout$", f)
    if not m: continue
    s = open(os.path.join(d, f), errors="replace").read()
    vals = []
    for k, p in pats.items():
        mm = re.search(p, s)
        if not mm: vals.append(float("nan")); continue
        v = float(mm.group(1))
        if k == "promoted_M": v /= 1e6
        if mm.lastindex == 2 and mm.group(2) == "ms": v /= 1000
        vals.append(v)
    rows[m.group(1)].append(vals)
    print(m.group(1) + "\tr" + m.group(2) + "\t" + "\t".join("%.2f" % v for v in vals))
for arm, rs in rows.items():
    print("median %-6s " % arm + "  ".join("%s %.2f" % (k, st.median(r[i] for r in rs)) for i, k in enumerate(pats)))
