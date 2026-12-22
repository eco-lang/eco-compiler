#!/usr/bin/env python3
"""eco-run-r14-selftest.py: checks eco-run-r14.py's tiering model and unit-log reader on hand-made
inputs (plans/eco-run-jit-14-tiering-and-speculation.md, step 3; cases T1-T11 are those of
plans/eco-run-tiering-00-remeasure.md, step 1). Prints ALL OK and exits 0, or names the first
failing case with its actual value and exits 1. Run: python3 -I <this file>."""
import importlib.util
import io
import json
import math
import os
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("r14", os.path.join(HERE, "eco-run-r14.py"))
r14 = importlib.util.module_from_spec(spec)
spec.loader.exec_module(r14)

TOL = 1e-3


def check(case, what, actual, expected):
    ok = abs(actual - expected) <= TOL if isinstance(expected, float) else actual == expected
    if not ok:
        print(f"FAIL {case}: {what} = {actual!r}, expected {expected!r}")
        sys.exit(1)


def model_case(L2, excluded=frozenset(), pauses=(), residual=0.0, facts_s=0.0):
    samples = [r14.Sample(i * 0.001, 0, 0.001) for i in range(10000)]
    return r14.simulate_tiering(samples, list(pauses), residual, {0: 5000}, {0: 5.0},
                                {0: L2}, {0: 0.01}, set(excluded),
                                r14.TierParams(facts_s=facts_s) if facts_s else r14.TierParams())


def model_cases():
    r = model_case(0.1)
    check("A1", "t_pred", r["t_pred"], 5.06)
    check("A1", "switched", r["switched"], 1)
    check("A1", "bg_cpu", r["bg_cpu"], 0.11)
    check("A1", "late_share", r["late_share"], 0.988)
    r = model_case(0.3)
    check("A2", "t_pred", r["t_pred"], 10.0)
    check("A2", "switched", r["switched"], 0)
    r = model_case(0.1, excluded={0}, pauses=[r14.Pause(5.0, 1.0)], residual=2.0)
    check("A3", "t_pred", r["t_pred"], 13.0)


EVENTS = """# eco-run unit events v1 epoch_monotonic_ns=1000000000 level=2 mode=lazy threads=8 plan_hash=00112233aabbccdd speculate=plan spec_threads=7 future=1
unit,trigger,requester_tid,request_s,start_s,lowered_s,published_s,released_s,thread,object_bytes,cache,spec,extra
-1,main,77,1.000000,,,,1.000000,,,,none,x
3,call:5,77,2.000000,0.500000,0.900000,2.020000,2.030000,0,4096,none,held,x
4,call:7,77,3.000000,3.000000,3.200000,3.210000,3.220000,0,2048,none,none,x
3,spec,,0.500000,0.500000,0.900000,,,1,4096,none,held,x
6,spec,,0.600000,0.600000,1.400000,,,2,0,none,cancelled,x
-4,exit,77,4.000000,,,,4.010000,1,0,none,exit,x
2,later,77,,,,,,,,,,x
"""


def reader_cases():
    with tempfile.TemporaryDirectory() as d:
        p = os.path.join(d, "t")
        open(p + ".events.csv", "w").write(EVENTS)
        open(p + ".functions.csv", "w").write(
            "index,name,unit,ops\n5,f5,3,10\n7,f7,4,12\n0,__eco_init_globals,0,3\n")
        open(p + ".plan.csv", "w").write(
            "# eco-run unit plan v1 plan_hash=00112233aabbccdd units=7 functions=8 max_ops=1024 more=2\n"
            "unit,ops,members,refs\n0,3,0,3 4\n3,10,5,\n4,12,7,3\n")
        open(p + ".code.csv", "w").write("function,start,size,tier\n-2,1000,100,0\n5,2000,10,0\n7,2010,6,0\n")
        open(p + ".objects.csv", "w").write("object,unit\nthis line, is, malformed,\"\n")
        open(p + ".other.csv", "w").write("not,read\n")
        log = r14.read_unit_log(p)
        check("R1", "kept events", [e["trigger"] for e in log.events], ["main", "call:5", "call:7"])
        check("R1", "header speculate", log.header.get("speculate"), "plan")
        check("R1", "header future", log.header.get("future"), "1")
        check("R1", "skipped", log.skipped, {"spec": 2, "exit": 1, "later": 1})
        check("R1", "last spec lowering", log.spec_last_lowered, 1.4)
        check("R1", "plan unit 0 refs", log.plan[0][2], [3, 4])
        table = r14.code_table(p, log.functions)
        check("R1", "stub address", table.attribute(0x1050), r14.ENGINE)
        check("R1", "body address", table.attribute(0x2012), 4)
        check("R1", "host address", table.attribute(0x2016), r14.HOST)
        L, K = r14.unit_costs(log.events)
        check("R2", "L held", L[3], 0.4)
        check("R2", "L demand", L[4], 0.2)
        check("R2", "K held", K[3], 0.02)
        check("R2", "K demand", K[4], 0.01)
        # R3 (plans/eco-run-tiering-05-hot-sampler.md, step 7): a log of a run with hot detection
        # on. events.csv's first line carries `tier=on tier_hot_ms=10` and the prefix has a
        # hot.csv: the reader keeps the pairs, never opens the new file, and reads everything
        # else as before.
        q = os.path.join(d, "tiered")
        first, rest = EVENTS.split("\n", 1)
        # Step 06 (plans/eco-run-tiering-06-tier-scheduler.md): three more first-line pairs, a
        # `tier` row per tier job and a `tier-check` row (both skipped and counted), and in
        # code.csv a tier-1 row that repeats function 5: its address belongs to the same unit.
        open(q + ".events.csv", "w").write(
            first + " tier=on tier_hot_ms=10 tier_level=2 tier_threads=2 tier_eligible=2\n" + rest
            + "3,tier,,2.500000,2.510000,2.700000,2.710000,,4,5120,none,hot\n"
            + "4,tier,,3.500000,3.510000,,,,5,0,none,cancelled\n"
            + "-5,tier-check,,4.020000,,,,,,,none,entries=1 first_calls_tier0=0 published=1\n")
        for ext in ("functions", "plan", "objects"):
            open(f"{q}.{ext}.csv", "w").write(open(f"{p}.{ext}.csv").read())
        open(q + ".code.csv", "w").write(open(p + ".code.csv").read() + "5,3000,8,1\n")
        open(q + ".hot.csv", "w").write(
            "# eco-run hot samples v1 period_ns=1000000 samples=3 weight=12 dropped=0 stray=0 "
            "overlaps=0 log_full=0 host_s=0.000000 engine_s=0.000000 theta_ms=10 tier1_s=0.000000\n"
            "unit,samples,cpu_s,state,over_s\n3,3,0.012000,over,1.500000\nthis, is, \"malformed\n")
        tiered = r14.read_unit_log(q)
        check("R3", "header tier", tiered.header.get("tier"), "on")
        check("R3", "header tier_hot_ms", tiered.header.get("tier_hot_ms"), "10")
        check("R3", "header without the new pairs",
              {k: v for k, v in tiered.header.items() if not k.startswith("tier")}, log.header)
        check("R3", "events", tiered.events, log.events)
        check("R3", "header tier_level", tiered.header.get("tier_level"), "2")
        check("R3", "header tier_eligible", tiered.header.get("tier_eligible"), "2")
        check("R3", "skipped", tiered.skipped, dict(log.skipped, **{"tier": 2, "tier-check": 1}))
        check("R3", "tier-1 body address", r14.code_table(q, tiered.functions).attribute(0x3004), 3)
        check("R3", "functions", tiered.functions, log.functions)
        check("R3", "plan", tiered.plan, log.plan)
        check("R3", "costs", r14.unit_costs(tiered.events), r14.unit_costs(log.events))
        check("R3", "body address", r14.code_table(q, tiered.functions).attribute(0x2012), 4)
        # R4 (plans/eco-run-tiering-06x5-counting-detector.md, C6): a log of a run under the
        # counting detector. events.csv's first line has two more pairs, appended;
        # objects.csv has a `counters` row for the counter page; hot.csv has a `calls` column
        # after `over_s`. The reader keeps the pairs and reads everything else as before.
        c = os.path.join(d, "counted")
        open(c + ".events.csv", "w").write(
            first + " tier=on tier_hot_ms=10 tier_level=2 tier_threads=2 tier_eligible=2"
            " tier_detect=count tier_hot_calls=1000\n" + rest)
        for ext in ("functions", "plan", "code"):
            open(f"{c}.{ext}.csv", "w").write(open(f"{p}.{ext}.csv").read())
        open(c + ".objects.csv", "w").write(
            open(p + ".objects.csv").read() + "counters,-4,7f0000001000,0,7f0000001000,4096,0.001000,\n")
        open(c + ".hot.csv", "w").write(
            "# eco-run hot samples v1 period_ns=1000000 samples=0 weight=0 dropped=0 stray=0 "
            "overlaps=0 log_full=0 host_s=0.000000 engine_s=0.000000 theta_ms=10 tier1_s=0.000000 "
            "detect=count hot_calls=1000 counted=2 scans=7\n"
            "unit,samples,cpu_s,state,over_s,calls\n3,0,0.000000,over,1.500000,1203\n")
        counted = r14.read_unit_log(c)
        check("R4", "header tier_detect", counted.header.get("tier_detect"), "count")
        check("R4", "header tier_hot_calls", counted.header.get("tier_hot_calls"), "1000")
        check("R4", "header without the new pairs",
              {k: v for k, v in counted.header.items() if not k.startswith("tier")}, log.header)
        check("R4", "events", counted.events, log.events)
        check("R4", "functions", counted.functions, log.functions)
        check("R4", "plan", counted.plan, log.plan)
        check("R4", "costs", r14.unit_costs(counted.events), r14.unit_costs(log.events))
        check("R4", "body address", r14.code_table(c, counted.functions).attribute(0x2012), 4)
        # R5 (plans/eco-run-tiering-11-lazy-loop-entries.md, E8): a log of a run with lazy loop
        # entries. The `tier-swap` row carries the loop pairs, there is a `tier-loop` row per
        # entry request and objects.csv has a `loop` row: the reader skips and counts the rows and
        # reads everything else as before.
        z = os.path.join(d, "lazy")
        open(z + ".events.csv", "w").write(
            first + " tier=on tier_hot_ms=10 tier_level=2 tier_threads=2 tier_eligible=2\n" + rest
            + "3,tier,,2.500000,2.510000,2.700000,2.710000,,4,5120,none,hot\n"
            + "3,tier-loop,1,2.800000,2.801000,2.900000,2.901000,,4,1536,none,armed\n"
            + "3,tier-loop,0,2.950000,,,,,,0,none,cancelled\n"
            + "-6,tier-swap,,4.030000,,,,,,,none,mode=lazy swap_sites=3 swap_units=2 armed=0 refused=0"
            " swaps=1 wanted=3 requested=2 queued=2 lowered=1 loop_armed=1 loop_refused=0 loop_failed=0"
            " loop_cancelled=1 loop_abandoned=0 loop_ns=1000000 latency_ns_sum=101000000"
            " latency_ns_max=101000000 loop_text=1200\n")
        for ext in ("functions", "plan", "code"):
            open(f"{z}.{ext}.csv", "w").write(open(f"{p}.{ext}.csv").read())
        open(z + ".objects.csv", "w").write(
            open(p + ".objects.csv").read() + "loop,3,7f0000002000,1200,0,0,2.901000,\n")
        lazy = r14.read_unit_log(z)
        check("R5", "events", lazy.events, log.events)
        check("R5", "skipped", lazy.skipped, dict(log.skipped, **{"tier": 1, "tier-loop": 2, "tier-swap": 1}))
        check("R5", "costs", r14.unit_costs(lazy.events), r14.unit_costs(log.events))
        check("R5", "body address", r14.code_table(z, lazy.functions).attribute(0x2012), 4)
        # R6 (plans/jit-runtime-opt-01-branch-hints-and-guarded-inlining.md, P2.5/P4, CGEN_112): a
        # log of a profiled run (every default tiered run since user ruling U20). events.csv's
        # first line appends `tier_profile=targets`; objects.csv
        # has a `profile` row for the arena; profile.csv is a file of its own. The reader keeps
        # the pair and reads everything else as before.
        pr = os.path.join(d, "profiled")
        open(pr + ".events.csv", "w").write(
            first + " tier=on tier_hot_ms=10 tier_level=2 tier_threads=2 tier_eligible=2"
            " tier_detect=count-loops tier_hot_calls=102400 tier_profile=targets\n" + rest)
        for ext in ("functions", "plan", "code"):
            open(f"{pr}.{ext}.csv", "w").write(open(f"{p}.{ext}.csv").read())
        open(pr + ".objects.csv", "w").write(
            open(p + ".objects.csv").read() + "profile,-7,7f0000003000,0,7f0000003000,65536,0.001000,\n")
        open(pr + ".profile.csv", "w").write(
            "unit,functions,matched,mismatch,sites,armed,arms,emitted,inlined,fallback,void,read\n"
            "3,1,1,0,1,1,2,2,1,none,0,tier\n")
        profiled = r14.read_unit_log(pr)
        check("R6", "header tier_profile", profiled.header.get("tier_profile"), "targets")
        check("R6", "header without the tier pairs",
              {k: v for k, v in profiled.header.items() if not k.startswith("tier")}, log.header)
        check("R6", "events", profiled.events, log.events)
        check("R6", "functions", profiled.functions, log.functions)
        check("R6", "plan", profiled.plan, log.plan)
        check("R6", "costs", r14.unit_costs(profiled.events), r14.unit_costs(log.events))
        check("R6", "body address", r14.code_table(pr, profiled.functions).attribute(0x2012), 4)
        bad = os.path.join(d, "bad")
        open(bad + ".functions.csv", "w").write("index,name,unit,ops\n")
        open(bad + ".plan.csv", "w").write("# eco-run unit plan v2 plan_hash=0\nunit,ops,members,refs\n")
        try:
            r14.read_unit_log(bad)
        except ValueError:
            pass
        else:
            print("FAIL R1: a v2 plan file was accepted")
            sys.exit(1)


def verdict_cases():
    dev = {"a1": 2.0, "s_dev0": 10.0, "s_dev2": 15.0, "predicted": 80.0, "p_dev0": 100.0,
           "mpred": 8 * r14.GIB}
    check("V1", "dev GO", r14.verdict_a_dev(dev), "GO")
    check("V1", "dev a2", r14.verdict_a_dev(dict(dev, s_dev2=11.0)).startswith("NO-GO (dev mode"), True)
    check("V1", "dev a3", r14.verdict_a_dev(dict(dev, predicted=90.0)), "NO-GO")
    check("V1", "dev a4", r14.verdict_a_dev(dict(dev, mpred=13 * r14.GIB)), "NO-GO")
    opt = {"s_opt0": 6.0, "s_opt2": 10.0, "predicted": 90.0, "p_opt2": 95.0, "mpred": 8 * r14.GIB}
    check("V2", "opt GO", r14.verdict_a_opt(opt), "GO")
    check("V2", "opt o1", r14.verdict_a_opt(dict(opt, s_opt0=7.5)), "NO-GO")
    check("V2", "opt o2", r14.verdict_a_opt(dict(opt, predicted=96.0)), "NO-GO")


def tier00_cases():
    # T1: tags of the tier00 set.
    check("T1", "O2nf perf", r14.parse_tag("dev-O2nf-long-perf"), ("dev", 2, "O2nf", "long", True, 1))
    check("T1", "O1 perf", r14.parse_tag("opt-O1-long-perf"), ("opt", 1, "O1", "long", True, 1))
    check("T1", "facts probe", r14.parse_tag("dev-facts-probe"), ("dev", 0, "facts", "probe", False, 1))
    check("T1", "facts main", r14.parse_tag("opt-facts-main"), ("opt", 0, "facts", "main", False, 1))
    check("T1", "repeat", r14.parse_tag("opt-O2-long-r2"), ("opt", 2, "O2", "long", False, 2))
    check("T1", "r14 tag", r14.parse_tag("dev-O0-short"), ("dev", 0, "O0", "short", False, 1))
    check("T1", "r14 set", len(r14.run_tags()), 12)
    check("T1", "r14 set order", r14.run_tags()[:5],
          ["dev-O0-short", "dev-O2-short", "opt-O0-short", "opt-O2-short", "dev-O0-long"])
    t = r14.run_tags("tier00")
    check("T1", "tier00 set", len(t), 26)
    check("T1", "tier00 set unique", len(set(t)), 26)
    check("T1", "tier00 dev order", t[4:15],
          ["dev-O0-long", "dev-O0-long-perf", "dev-O2-long", "dev-O2-long-perf", "dev-O2nf-long",
           "dev-O2nf-long-perf", "dev-O1-long-perf", "dev-facts-probe", "dev-facts-main",
           "dev-O2nf-long-r2", "dev-O2-long-r2"])
    check("T1", "fallback set", [x for x in r14.run_tags("tier00", fallback_env=True) if "O2env" in x],
          ["dev-O2env-long-perf", "opt-O2env-long-perf"])

    # T2, T3, T8c: the ops cap, the queue and publication clocks, the tier facts build.
    samples = [r14.Sample(i * 0.001, 0, 0.001) for i in range(10000)]

    def sim(p):
        return r14.simulate_tiering(samples, [], 0.0, {0: 5000}, {0: 5.0}, {0: 0.1}, {0: 0.01}, set(),
                                    p, ops={0: 2000})

    r = sim(r14.TierParams(max_ops=1024, lmax=math.inf))
    check("T2", "switched", r["switched"], 0)
    check("T2", "t_pred", r["t_pred"], 10.0)
    r = sim(r14.TierParams(max_ops=4096, lmax=math.inf))
    check("T3", "t_pred", r["t_pred"], 5.06)
    check("T3", "queued_at", r["queued_at"][0], 0.010)
    check("T3", "published_at", r["published_at"][0], 0.120)
    r = model_case(0.1, facts_s=0.5)
    check("T8c", "published_at", r["published_at"][0], 0.61)
    check("T8c", "bg_cpu", r["bg_cpu"], 0.61)

    with tempfile.TemporaryDirectory() as d:
        # T4, T5: start rows, pinned units, start-row costs.
        p = os.path.join(d, "t")
        open(p + ".events.csv", "w").write(
            "# eco-run unit events v1 epoch_monotonic_ns=1 level=2 mode=lazy threads=8 plan_hash=aa speculate=refs spec_threads=3\n"
            "unit,trigger,requester_tid,request_s,start_s,lowered_s,published_s,released_s,thread,object_bytes,cache,spec\n"
            "-3,start,7,1.000000,1.000000,1.000000,1.010000,1.010000,0,100,none,none\n"
            "0,start,7,1.000000,1.000000,1.100000,1.150000,1.150000,0,100,none,none\n"
            "1,start,7,1.000000,1.100000,1.300000,1.320000,1.320000,0,100,none,none\n"
            "2,start,7,1.000000,1.000000,1.400000,1.430000,1.430000,1,100,none,none\n"
            "5,start,7,1.000000,1.000000,1.500000,1.540000,1.540000,2,100,none,none\n"
            "-1,main,7,2.000000,,,,2.000000,,,,none\n"
            "3,call:9,7,3.000000,3.000000,3.600000,3.650000,3.650000,0,200,none,none\n"
            "6,spec,,2.500000,2.500000,20.500000,,,1,300,none,held\n"
            "8,spec,,2.500000,2.500000,2.600000,,,1,0,none,cancelled\n")
        open(p + ".functions.csv", "w").write(
            "index,name,unit,ops\n0,__eco_init_globals,0,3\n1,eco_main,1,4\n2,pinned_a,2,5\n"
            "5,pinned_b,5,6\n9,f9,3,7\n6,big,6,35000\n8,f8,8,9\n")
        open(p + ".plan.csv", "w").write(
            "# eco-run unit plan v1 plan_hash=aa units=7 functions=7 max_ops=1024\nunit,ops,members,refs\n"
            "0,3,0,\n1,4,1,\n2,5,2,\n5,6,5,\n3,7,9,\n6,35000,6,\n8,9,8,\n")
        log = r14.read_unit_log(p)
        check("T4", "start rows", sorted(e["unit"] for e in r14.start_rows(log)), [-3, 0, 1, 2, 5])
        check("T4", "pinned units", r14.pinned_units(log), {2, 5})
        check("T4", "init and main units", r14.startup_units(log), {"__eco_init_globals": 0, "eco_main": 1})
        L, K = r14.unit_costs(log.events, include_start=True)
        check("T5", "units with costs", sorted(L), [-3, 0, 1, 2, 3, 5])
        check("T5", "L init", L[0], 0.1)
        check("T5", "K init", K[0], 0.05)
        check("T5", "L main", L[1], 0.2)
        check("T5", "L pinned", L[5], 0.5)
        check("T5", "K pinned", K[5], 0.04)
        check("T5", "L call", L[3], 0.6)
        L, K = r14.unit_costs(log.events)
        check("T5", "call rows only by default", sorted(L), [3])
        rows = r14.all_lowerings(p)
        check("T5", "all lowering rows", sorted((u, k) for u, (_, k) in rows.items()),
              [(0, "start"), (1, "start"), (2, "start"), (3, "demand"), (5, "start"), (6, "spec")])
        check("T5", "spec lowering", rows[6][0], 18.0)

        # T7: objects and slab bytes.
        open(p + ".objects.csv", "w").write(
            "object,unit,code_start,code_size,data_start,data_size,link_s,sha256\n"
            "stub,-2,7f0000000000,4096,7f0000010000,512,0.5,\n"
            "unit,7,1000,5000,f000,100,0.1,ab\n")
        objs = r14.read_objects(p)
        check("T7", "unit objects", objs["unit"], {7: (5000, 100)})
        check("T7", "all bytes", objs["all_bytes"], 4096 + 512 + 5100)
        sb = r14.slab_bytes({7}, objs["unit"])
        check("T7", "packed", sb["packed"], 5100)
        check("T7", "fresh pages (upper bound)", sb["fresh"], 9195)

        # T8: jit-core ratio of two peak-o2.json files.
        def peak(path, vals):
            json.dump({"workloads": [{"name": n, "ok": ok, "ecoNative": v} for n, ok, v in vals]},
                      open(path, "w"))
        a, b, c = (os.path.join(d, x) for x in ("a.json", "b.json", "c.json"))
        peak(a, [("w1", True, 100), ("w2", True, 200), ("w3", True, 50)])
        peak(b, [("w1", True, 110), ("w2", True, 180), ("w3", False, 50)])
        g, n = r14.peak_ratio(a, b)
        check("T8", "geomean", g, math.sqrt(1.1 * 0.9))
        check("T8", "workloads", n, 2)
        json.dump({"workloads": [{"name": "w1", "ok": True, "medianMs": 5}]}, open(c, "w"))
        try:
            r14.peak_ratio(a, c)
        except (KeyError, ValueError):
            pass
        else:
            print("FAIL T8: a peak file with only medianMs was accepted")
            sys.exit(1)

        # T8b: json-long's median and pooling.
        def jl(path, times, median):
            doc = {"warmup": 262, "runs": len(times), "workloads": [
                {"name": "json", "size": 25000, "ok": True, "medianMs": median, "timesMs": times}]}
            open(path, "w").write(json.dumps(doc, indent=2) + "\n\n=== GC Statistics ===\n\n"
                                  "Allocation:\n  Objects allocated: 5\n{ not json }\n")
        j1, j2 = os.path.join(d, "j1.out"), os.path.join(d, "j2.out")
        jl(j1, [50, 60, 70], 60)
        jl(j2, [80, 90, 100], 90)
        check("T8b", "median", r14.json_median(j1), 60)
        pool = r14.json_pool([j1, j2])
        check("T8b", "pooled median", pool["median"], 75.0)
        check("T8b", "pooled n", pool["n"], 6)
        check("T8b", "spread", pool["spread"], 0.2)

    # T6, T6b-T6d: ops buckets and the cap proposal (D7's maximum rule).
    def rows_of(spec):
        out = []
        for lo, hi, n, l in spec:
            out += [(hi - i, l, "demand") for i in range(n)]
        return out
    upto = [(0, 64), (64, 128), (128, 256), (256, 512), (512, 1024), (1024, 2048)]
    base = rows_of([(lo, hi, 30, 0.05) for lo, hi in upto])
    t6 = base + rows_of([(2048, 4096, 29, 0.05)]) + [(3000, 0.4, "demand")]
    check("T6", "bucket of 3000 ops", r14.ops_bucket(3000), (2048, 4096))
    check("T6", "bucket of 64 ops", r14.ops_bucket(64), (0, 64))
    check("T6", "proposal", r14.propose_max_ops(t6)[0], 2048)
    sparse = rows_of([(lo, hi, 30, 0.05) for lo, hi in upto[:-1]]) + [(1500, 0.05, "demand"),
                                                                     (1600, 0.05, "demand"),
                                                                     (1700, 0.30, "demand")]
    check("T6b", "proposal", r14.propose_max_ops(sparse)[0], 1024)
    check("T6c", "proposal with the spec row", r14.propose_max_ops(t6 + [(35000, 18.0, "spec")])[0], 2048)
    check("T6c", "proposal, empty buckets below the spec row",
          r14.propose_max_ops(base + [(35000, 18.0, "spec")])[0], 2048)
    check("T6c", "proposal, nothing above Lmax", r14.propose_max_ops(base)[0], 2048)
    t6d = [(1000, 0.05, "demand")] * 99 + [(1000, 0.30, "demand")]
    x, accepted = r14.propose_max_ops(t6d)
    check("T6d", "proposal", x, 1024)
    check("T6d", "accepted exit waits", accepted, [(1000, 0.30, "demand")])
    b = r14.ops_buckets(t6d)
    check("T6d", "bucket rows", b[(512, 1024)]["rows"], 100)
    check("T6d", "bucket p95", b[(512, 1024)]["p95"], 0.05)
    check("T6d", "bucket max", b[(512, 1024)]["max"], 0.30)

    # T9: the scratch binary's facts lines.
    check("T9", "facts line",
          r14.parse_facts_line("eco-run-scratch: facts level=2 ms=812.5 rss_kb=301234 hwm_kb=9123456"),
          (2, 812.5, 301234, 9123456))
    fl = r14.parse_facts_lines(
        "x\neco-run-scratch: facts level=0 ms=1.5 rss_kb=2 hwm_kb=3\n"
        "eco-run-scratch: facts level=2 ms=4.5 rss_kb=5 hwm_kb=6 max_fn_ms=0.25 where=main\n")
    check("T9", "facts lines", len(fl), 2)
    check("T9", "max_fn_ms", fl[1]["max_fn_ms"], 0.25)
    check("T9", "where", fl[1]["where"], "main")

    # T10: the bars.
    bars = r14.fill_bars(P2=100.0, Tpred_opt=80.0, P0=150.0, Tpred_dev=120.0, S0={"dev": 30.0, "opt": 33.0})
    check("T10", "bar 1", bars["bar1"], 90.0)
    check("T10", "bar 2", bars["bar2"], 135.0)
    check("T10", "bar 3 dev", bars["bar3"]["dev"], 31.5)
    check("T10", "bar 3 opt", bars["bar3"]["opt"], 34.65)
    check("T10", "bar 1 with a small predicted gain",
          r14.fill_bars(P2=100.0, Tpred_opt=98.0, P0=150.0, Tpred_dev=149.0, S0={})["bar1"], 95.0)

    # T11: the per-run gate.
    loads = iter([2.0, 1.4])
    clock = [0.0]
    out = io.StringIO()
    waited = r14.gate_wait(1.5, "t", load=lambda: next(loads), sleep=lambda s: clock.__setitem__(0, clock[0] + s),
                           now=lambda: clock[0], out=out)
    check("T11", "waits", waited, 1)
    check("T11", "load lines", out.getvalue().count("\n"), 1)
    try:
        r14.gate_wait(1.5, "t", load=lambda: 3.0, sleep=lambda s: clock.__setitem__(0, clock[0] + s),
                      now=lambda: clock[0], out=io.StringIO())
    except r14.GateTimeout:
        pass
    else:
        print("FAIL T11: a load that never falls did not fail the gate")
        sys.exit(1)


def main():
    model_cases()
    reader_cases()
    verdict_cases()
    tier00_cases()
    print("ALL OK")


if __name__ == "__main__":
    main()
