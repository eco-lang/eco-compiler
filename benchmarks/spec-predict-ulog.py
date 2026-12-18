#!/usr/bin/env python3
"""spec-predict-ulog.py <unit-log prefix> [--json]: speculation accounting from an eco-run unit log
(ECO_RUN_UNIT_LOG=<prefix> writes <prefix>.{events,plan,functions,code,objects}.csv; format in
plans/eco-run-jit-05-lazy-engine.md Design 18). Used by the D2 and E3 legs of the spec-predict loop.

Prints one line of key=value (or a JSON object with --json):
  plan_units      units in the plan
  first_called    units with a first call (trigger call:*), the start-up units not counted
  run_s           process start to the exit event (or the last event)
  main_s          process start to guest main
  last_call_s     last first call, seconds after main
  spec_jobs       speculative jobs started (trigger spec), any outcome
  spec_held       ... of which finished and held (lowered)
  spec_cancelled  ... of which cancelled (at exit)
  spec_used       first calls served by a speculative job (spec column held or joined)
  spec_unused     speculative jobs lowered whose unit was never first-called
  spec_cpu_s      sum of lowered_s - start_s over lowered speculative jobs (compile-thread wall)
  spec_waste_s    the same over the unused ones
  lazy_calls      first calls lowered on demand (spec column none): each is a lazy pause
  spec_end_s      last speculative job lowered, seconds after main
  spec_end_warm_s last speculative job lowered that STARTED before the largest gap between first
                  calls after main (for a Bench process: the end of the warm-up's speculation,
                  before the exit report re-arms it), seconds after main
The report's own counters (`--report-lowering`) are the figures of record for units / CPU-s;
these are the log's view, which also gives the timing.
"""
import csv, json, sys


def rows(path):
    return list(csv.DictReader(l for l in open(path) if not l.startswith("#")))


def analyse(prefix):
    ev = rows(prefix + ".events.csv")
    plan = rows(prefix + ".plan.csv")
    main = next(float(e["request_s"]) for e in ev if e["trigger"] == "main")
    calls = sorted((e for e in ev if e["trigger"].startswith("call")), key=lambda e: float(e["request_s"]))
    called = {int(e["unit"]) for e in calls}
    spec = [e for e in ev if e["trigger"] == "spec"]
    lowered = [e for e in spec if e["lowered_s"]]
    unused = [e for e in lowered if int(e["unit"]) not in called]
    cpu = lambda es: sum(float(e["lowered_s"]) - float(e["start_s"]) for e in es)
    ex = [e for e in ev if e["trigger"] == "exit"]
    end = float(ex[0]["request_s"]) if ex else max(float(e["released_s"] or e["lowered_s"] or e["request_s"] or 0) for e in ev)
    ts = [float(e["request_s"]) for e in calls if float(e["request_s"]) >= main]
    gap_at = None
    if len(ts) >= 2:
        gaps = [(b - a, a) for a, b in zip(ts, ts[1:])]
        g, a = max(gaps)
        if g > 1.0:          # a real quiet phase (Bench: warm-up done, timed runs) only
            gap_at = a
    warm = [float(e["lowered_s"]) for e in lowered if gap_at is None or float(e["start_s"]) <= gap_at + 1.0]
    r = dict(plan_units=len(plan), first_called=len(called), run_s=round(end, 3), main_s=round(main, 3),
             last_call_s=round((ts[-1] - main) if ts else 0, 3), spec_jobs=len(spec), spec_held=len(lowered),
             spec_cancelled=sum(e["spec"] == "cancelled" for e in spec),
             spec_used=sum(e["spec"] in ("held", "joined") for e in calls),
             spec_unused=len(unused), spec_cpu_s=round(cpu(lowered), 3), spec_waste_s=round(cpu(unused), 3),
             lazy_calls=sum(e["spec"] == "none" for e in calls),
             spec_end_s=round(max((float(e["lowered_s"]) for e in lowered), default=main) - main, 3),
             spec_end_warm_s=round(max(warm, default=main) - main, 3))
    return r


if __name__ == "__main__":
    r = analyse(sys.argv[1])
    print(json.dumps(r) if "--json" in sys.argv else " ".join(f"{k}={v}" for k, v in r.items()))
