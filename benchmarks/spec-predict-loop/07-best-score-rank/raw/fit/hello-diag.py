#!/usr/bin/env python3
"""Diagnosis only (not part of the verdict): one hello/run:opt process per binary with a unit log,
the same command as D3's row (--report-lowering --no-cache --program-name=hello hello-opt.mlir),
plus ECO_RUN_UNIT_LOG as D2/E3 rows get one. Lists the units demand-lowered (spec column none)
before the first stdout byte, with kind (wrapper-only unit or not) and pause (released - request).
usage: hello-diag.py run <label> <eco-run>   |   hello-diag.py report <label>...
"""
import csv, json, os, subprocess, sys, time

KEEP = "/home/dev/ecorun-keep/predloop-inputs"
D = "/tmp/ecorun/predloop/07-best-score-rank/hello-diag"


def load1():
    return float(open("/proc/loadavg").read().split()[0])


def rows(path):
    return list(csv.DictReader(l for l in open(path) if not l.startswith("#")))


def run(label, erun):
    os.makedirs(D, exist_ok=True)
    while load1() >= 1.5:
        print(f"waiting for load < 1.5 (now {load1()})", flush=True)
        time.sleep(20)
    l0 = load1()
    prefix = f"{D}/{label}.ulog"
    for f in os.listdir(D):
        if f.startswith(f"{label}.ulog."):
            os.remove(f"{D}/{f}")
    env = {"HOME": os.environ["HOME"], "PATH": "/usr/bin:/bin", "LANG": "C.UTF-8",
           "ECO_HOME": "/tmp/eco-home-work", "ECO_RUN_UNIT_LOG": prefix}
    cmd = [erun, "--report-lowering", "--no-cache", "--program-name=hello", f"{KEEP}/hello-opt.mlir", "--"]
    t0 = time.monotonic()
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=open(f"{D}/{label}.err", "wb"), env=env,
                         cwd=D, preexec_fn=lambda: __import__("resource").setrlimit(
                             __import__("resource").RLIMIT_CORE, (0, 0)))
    first = p.stdout.read(1)
    t1 = time.monotonic()
    rest = p.stdout.read()
    rc = p.wait()
    t2 = time.monotonic()
    open(f"{D}/{label}.out", "wb").write(first + rest)
    meta = dict(label=label, erun=erun, rc=rc, first_output_s=round(t1 - t0, 4), exit_s=round(t2 - t0, 4),
                load_start=l0, load_end=load1(), out=(first + rest).decode(errors="replace").strip()[:40])
    json.dump(meta, open(f"{D}/{label}.meta.json", "w"))
    print(meta)


def report(label):
    meta = json.load(open(f"{D}/{label}.meta.json"))
    prefix = f"{D}/{label}.ulog"
    ev = rows(prefix + ".events.csv")
    fns = {int(r["index"]): r["name"] for r in rows(prefix + ".functions.csv")}
    plan = {int(r["unit"]): [fns[int(m)] for m in r["members"].split()] for r in rows(prefix + ".plan.csv")}
    main = next(float(e["request_s"]) for e in ev if e["trigger"] == "main")
    # The log's clock starts near process start; the first byte is measured from Popen, so it is
    # an upper bound on the log-clock time of the first output.
    first = meta["first_output_s"]
    calls = sorted((e for e in ev if e["trigger"].startswith("call")), key=lambda e: float(e["request_s"]))
    wrapper = lambda u: all(n.startswith(("__closure_wrapper_", "__closure_sat_")) for n in plan[u])
    pause = lambda e: float(e["released_s"]) - float(e["request_s"])
    print(f"## {label}: rc {meta['rc']}, first output {first:.3f} s, exit {meta['exit_s']:.3f} s, "
          f"main at {main:.3f} s (log clock), load {meta['load_start']} -> {meta['load_end']}")
    before = [e for e in calls if float(e["request_s"]) <= first]
    for what, sel in (("before first output", before), ("whole run", calls)):
        dem = [e for e in sel if e["spec"] == "none"]
        held = [e for e in sel if e["spec"] in ("held", "joined")]
        dw = [e for e in dem if wrapper(int(e["unit"]))]
        dn = [e for e in dem if not wrapper(int(e["unit"]))]
        print(f"- {what}: first calls {len(sel)}; served by speculation {len(held)} "
              f"(pauses {sum(map(pause, held)):.3f} s); demand-lowered {len(dem)}: "
              f"{len(dw)} wrapper-only units (pauses {sum(map(pause, dw)):.3f} s), "
              f"{len(dn)} other (pauses {sum(map(pause, dn)):.3f} s); all pauses {sum(map(pause, sel)):.3f} s")
    spec = [e for e in ev if e["trigger"] == "spec"]
    called = {int(e["unit"]) for e in calls}
    print(f"- speculative jobs {len(spec)}, of them wrapper-only {sum(wrapper(int(e['unit'])) for e in spec)}, "
          f"never called {sum(int(e['unit']) not in called for e in spec)}")
    print("- demand-lowered before first output (unit, kind, pause ms, head):")
    for e in before:
        if e["spec"] == "none":
            u = int(e["unit"])
            print(f"    {u:3d} {'wrapper' if wrapper(u) else 'code   '} {1000 * pause(e):6.1f}  {plan[u][0]}"
                  f"{' (+%d)' % (len(plan[u]) - 1) if len(plan[u]) > 1 else ''}")


if __name__ == "__main__":
    if sys.argv[1] == "run":
        run(sys.argv[2], sys.argv[3])
    else:
        for l in sys.argv[2:]:
            report(l)
