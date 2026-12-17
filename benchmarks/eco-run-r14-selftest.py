#!/usr/bin/env python3
"""eco-run-r14-selftest.py: checks eco-run-r14.py's tiering model and unit-log reader on hand-made
inputs (plans/eco-run-jit-14-tiering-and-speculation.md, step 3). Prints ALL OK and exits 0, or
names the first failing case with its actual value and exits 1. Run: python3 -I <this file>."""
import importlib.util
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


def model_case(L2, excluded=frozenset(), pauses=(), residual=0.0):
    samples = [r14.Sample(i * 0.001, 0, 0.001) for i in range(10000)]
    return r14.simulate_tiering(samples, list(pauses), residual, {0: 5000}, {0: 5.0},
                                {0: L2}, {0: 0.01}, set(excluded), r14.TierParams())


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
        open(p + ".code.csv", "w").write("function,start,size\n-2,1000,100\n5,2000,10\n7,2010,6\n")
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


def main():
    model_cases()
    reader_cases()
    verdict_cases()
    print("ALL OK")


if __name__ == "__main__":
    main()
