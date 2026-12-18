#!/usr/bin/env python3
"""Diagnosis (information only): units above T ops in a unit log: how many the plan has; lowered
speculatively (held: count, CPU-s = start->lowered), of them first-called / never called (CPU-s);
first calls of large units served from a held object, joined to a running speculative job (pause
s), lowered on demand (pause s); and the same totals for all units.
usage: largediag.py <T> <label>=<ulog prefix> ..."""
import csv, sys
def rows(p): return list(csv.DictReader(l for l in open(p) if not l.startswith("#")))
T = int(sys.argv[1])
print(f"{'label':28s} {'plan>T':>6s} | {'spec':>5s} {'cpu':>7s} {'used':>5s} {'unused':>6s} {'w.cpu':>7s} | "
      f"{'held':>5s} {'joined':>6s} {'j.pause':>7s} {'demand':>6s} {'d.pause':>7s} | all: spec cpu / wasted / pauses")
for arg in sys.argv[2:]:
    label, pre = arg.split("=", 1)
    ops = {int(r["unit"]): int(r["ops"]) for r in rows(pre + ".plan.csv")}
    ev = rows(pre + ".events.csv")
    called = {int(e["unit"]): e for e in ev if e["trigger"].startswith("call")}
    spec = [e for e in ev if e["trigger"] == "spec" and e["spec"] == "held"]
    cpu = lambda e: float(e["lowered_s"]) - float(e["start_s"]) if e["lowered_s"] else 0.0
    pause = lambda e: float(e["released_s"]) - float(e["request_s"])
    big = lambda u: ops.get(u, 0) > T
    s = [e for e in spec if big(int(e["unit"]))]
    used = [e for e in s if int(e["unit"]) in called]
    un = [e for e in s if int(e["unit"]) not in called]
    calls = [e for u, e in called.items() if big(u)]
    held = [e for e in calls if e["spec"] == "held"]
    joined = [e for e in calls if e["spec"] == "joined"]
    dem = [e for e in calls if e["spec"] == "none"]
    a_un = [e for e in spec if int(e["unit"]) not in called]
    a_p = sum(pause(e) for e in called.values() if e["spec"] in ("none", "joined"))
    print(f"{label:28s} {sum(big(u) for u in ops):6d} | {len(s):5d} {sum(map(cpu, s)):7.2f} {len(used):5d} {len(un):6d} "
          f"{sum(map(cpu, un)):7.2f} | {len(held):5d} {len(joined):6d} {sum(map(pause, joined)):7.2f} {len(dem):6d} "
          f"{sum(map(pause, dem)):7.2f} | {sum(map(cpu, spec)):.1f} / {sum(map(cpu, a_un)):.1f} / {a_p:.2f}")
