#!/usr/bin/env python3
"""tt-census-sum.py LOG — sums the [ttcensus] lines of a typetable-hash-loop census run (benchmarks/typetable-hash-loop.md)."""
import re, sys, collections
tot = collections.Counter(); hs = collections.Counter(); hd = collections.Counter(); n = 0; bmax = 0
for line in open(sys.argv[1], errors="replace"):
    if "[ttcensus]" not in line: continue
    n += 1
    for k, v in re.findall(r"(\w+)=([0-9]+)(?=[ \"])", line):
        if k == "bucketMax": bmax = max(bmax, int(v))
        else: tot[k] += int(v)
    for name, d in (("sizeHist", hs), ("distinctHist", hd)):
        m = re.search(name + r"=([0-9:,]*)", line)
        if m and m.group(1):
            for kv in m.group(1).split(","):
                k, v = kv.split(":"); d[int(k)] += int(v)
t = tot
print("tables (modules encoded): %d" % n)
for k in sorted(t): print("%-14s %12d" % (k, t[k]))
print("bucketMax      %12d" % bmax)
calls = t["top"] + t["child"]; hits = t["topHit"] + t["childHit"]
if calls:
    print("\nderived:")
    print("  lookups (top + child) %d, hits %d (%.1f %%), misses %d" % (calls, hits, 100.0 * hits / calls, calls - hits))
    print("  nodes hashed: top %d + child %d = %d (%.1f per lookup)" % (t["topNodes"], t["childNodes"], t["topNodes"] + t["childNodes"], (t["topNodes"] + t["childNodes"]) / calls))
    print("  == on hits: up to %d nodes" % (t["topHitNodes"] + t["childHitNodes"]))
    print("  false compares (hash collisions): %d, comparing up to %d nodes; mean bucket length seen %.3f" % (t["falseCmp"], t["falseCmpNodes"], t["bucketLenSum"] / calls))
    print("  distinct rows %d, %d nodes (%.1f each)" % (t["rows"], t["missNodes"], t["missNodes"] / max(t["rows"], 1)))
print("\ntop filings by node count (log2 bucket: count)  ", sorted(hs.items()))
print("distinct rows by node count (log2 bucket: count)", sorted(hd.items()))
