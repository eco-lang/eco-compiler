#!/usr/bin/env python3
"""Sum of the 10 D2 workloads (json-long excluded) from a probe leg's stdout:
spec jobs / used / unused / waste CPU-s (ulog) / demand-lowered first calls / lazy pauses s (report).
Plus the json-long row. usage: d2sum.py <label>=<d2 log>..."""
import re, sys
for arg in sys.argv[1:]:
    label, path = arg.split("=", 1)
    cur = None; rows = {}
    for line in open(path):
        m = re.search(r" probe (\S+) rc=", line)
        if m: cur = m.group(1); rows[cur] = {}; continue
        if cur is None: continue
        m = re.match(r"\s+eco-run: lazy pauses\s+([0-9.]+) (s|ms|µs)", line)
        if m: rows[cur]["pause"] = float(m.group(1)) * {"s": 1, "ms": 1e-3, "µs": 1e-6}[m.group(2)]
        if line.strip().startswith("ulog "):
            for kv in line.split()[1:]:
                k, v = kv.split("="); rows[cur][k] = float(v)
    tot = {k: 0.0 for k in ("spec_jobs", "spec_used", "spec_unused", "spec_waste_s", "lazy_calls", "pause")}
    for n, r in rows.items():
        if n == "json-long": continue
        for k in tot: tot[k] += r.get(k, 0)
    jl = rows.get("json-long", {})
    print(f"{label:12s} sum10: jobs {tot['spec_jobs']:.0f} used {tot['spec_used']:.0f} unused {tot['spec_unused']:.0f} "
          f"waste {tot['spec_waste_s']:.2f} s demand {tot['lazy_calls']:.0f} pauses {tot['pause']:.2f} s ({len(rows)-1} wl) | "
          f"json-long jobs {jl.get('spec_jobs',0):.0f} used {jl.get('spec_used',0):.0f} waste {jl.get('spec_waste_s',0):.2f}")
