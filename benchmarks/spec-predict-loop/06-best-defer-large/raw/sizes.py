#!/usr/bin/env python3
"""Dev-set analysis for 06: unit size distribution of the plan, lowering cost per op by size
bucket (speculative and demand jobs), and per large unit (> T ops): speculated / called /
wasted, lowering cost, and pause when first-called on demand.
usage: sizes.py <T> <ulog prefix> ..."""
import csv, sys, statistics as st
def rows(p): return list(csv.DictReader(l for l in open(p) if not l.startswith("#")))
T = int(sys.argv[1])
buckets = [0, 64, 128, 256, 512, 1024, 2048, 4096, 1 << 30]
cost = {b: [] for b in buckets[:-1]}   # (ops, seconds)
large = {}
plans_done = set()
for pre in sys.argv[2:]:
    plan = rows(pre + ".plan.csv")
    ops = {int(r["unit"]): int(r["ops"]) for r in plan}
    h = open(pre + ".plan.csv").readline().strip()
    if h not in plans_done:
        plans_done.add(h)
        v = sorted(ops.values())
        print(f"plan {h.split()[4]} units={len(v)}: >1024 {sum(x>1024 for x in v)}, >2048 {sum(x>2048 for x in v)}, "
              f">4096 {sum(x>4096 for x in v)}; max {v[-5:]}; ops total {sum(v)}, in >1024 {sum(x for x in v if x>1024)}")
    ev = rows(pre + ".events.csv")
    called = {int(e["unit"]): e for e in ev if e["trigger"].startswith("call")}
    for e in ev:
        if not e["lowered_s"] or e["trigger"] in ("start",):
            continue
        u = int(e["unit"])
        if u not in ops:
            continue
        held = e["trigger"] == "spec" and e["spec"] == "held"
        dem = e["trigger"].startswith("call") and e["spec"] == "none"
        if not (held or dem):
            continue
        s = float(e["lowered_s"]) - float(e["start_s"])
        for i in range(len(buckets) - 1):
            if buckets[i] < ops[u] <= buckets[i + 1]:
                cost[buckets[i]].append((ops[u], s, held))
        if ops[u] > T:
            name = pre.split("/")[-1]
            d = large.setdefault((name, u), dict(ops=ops[u], spec=None, call=None))
            if held:
                d["spec"] = (float(e["start_s"]), s)
            if e["trigger"].startswith("call"):
                d["call"] = (float(e["request_s"]), e["spec"], float(e["released_s"]) - float(e["request_s"]), s if dem else None)
    for u, e in called.items():
        if ops.get(u, 0) > T and e["spec"] != "none":
            name = pre.split("/")[-1]
            d = large.setdefault((name, u), dict(ops=ops[u], spec=None, call=None))
            d["call"] = (float(e["request_s"]), e["spec"], float(e["released_s"]) - float(e["request_s"]), None)
print("\nlowering seconds per job by unit size (ops bucket): n, median ms, median us/op, mean ms")
for b in buckets[:-1]:
    c = cost[b]
    if c:
        print(f"  ({b:5d},{buckets[buckets.index(b)+1]:>10d}] n={len(c):5d} med {1000*st.median(x[1] for x in c):7.2f} ms "
              f"med {1e6*st.median(x[1]/x[0] for x in c):6.2f} us/op mean {1000*st.mean(x[1] for x in c):7.2f} ms")
print(f"\nunits > {T} ops: run unit ops | spec start s, spec ms | first call s, how, pause ms, demand ms")
for (n, u), d in sorted(large.items()):
    print(f"  {n:40s} {u:6d} {d['ops']:6d} | {d['spec']} | {d['call']}")
