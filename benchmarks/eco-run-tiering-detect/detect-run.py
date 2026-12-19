#!/usr/bin/env python3
"""detect-run.py: the row runner of the detector comparison
(plans/eco-run-tiering-06x5-counting-detector.md, Design 8).

    detect-run.py [--root DIR] pass <workload> <pass> [--rows a,b,...] [--cpus N]
    detect-run.py [--root DIR] row <workload> <row> <label> [--cpus N] [--theta-ms N] [--hot-calls N]
                                   [--scan-ms N] [--binary PATH]

`pass` runs every row of the workload once, serially, in the workload's row order rotated by two
positions per pass (so no row always follows the same neighbour); `row` runs one row under a label
(calibration, sweeps, controls). Every run starts only when the 1-minute load is below 1.5 (the
load gate; no other wait) and is recorded with that load. Every run is `--no-cache --verbose` on
`eco-run-tiertest` with `ECO_RUN_UNIT_LOG` set, the `off` rows included, so the log's cost is in
every arm. Output is checked in every row; a mismatch stops the session with exit status 3.

Workloads:
  W1   optimized self-compile (the pinned compiler.mlir)        wall
  W2   dev-mode self-compile (compiler-dev.mlir)                wall
  W3   the compiler building Hello                              wall
  W4   Bench jit-core, 26 workloads x 3 processes (run.mjs)     geomean of the medians, ms
  W5   Bench json=25000 --warmup 262 --runs 10                  median timed run, ms
  W6a  LongCalls (synthetic)                                    wall
  W6b  ShortCalls (synthetic)                                   wall
  W6c, W6d  one Bench workload each, picked by rule (workloads.json in the root)   median ms
  B:<name>  any jit-core workload, one process of W4's shape (calibration)

Rows (base level -O0 except off-O2):
  off-O0  off-O2  sample  count  sample-only  count-only  count-eq  count-loops  count-loops-only
  both  both-loops  both-only  both-loops-only     (the either detector: sampler and counters together,
                                                    phase 6.5's follow-up; --theta-ms and --hot-calls
                                                    set either threshold)

A row's record goes to <root>/rows.jsonl and <root>/<workload>/<label>/rec.json; its unit log's
events.csv, hot.csv and objects.csv are kept there (W4: per process, under ulog/). Nothing is
written outside <root> except the compiler's own build directories, which are removed.
"""
import argparse, hashlib, importlib.util, json, math, os, shutil, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
WORK = os.path.dirname(os.path.dirname(HERE))
spec = importlib.util.spec_from_file_location("r14", os.path.join(WORK, "benchmarks", "eco-run-r14.py"))
r14 = importlib.util.module_from_spec(spec); spec.loader.exec_module(r14)

DEFAULT_ROOT = "/tmp/ecorun/tier-build/step06x5/meas"
TIERTEST = os.path.join(WORK, "build/runtime/src/codegen/eco-run-tiertest")
KEEP00 = "/tmp/ecorun/tier-build/keep/tier00"
PRED = "/home/dev/ecorun-keep/predloop-inputs"
BENCH_MLIR = os.path.join(PRED, "bench-opt.mlir")
ECO_HOME = "/tmp/eco-home-work"
NEVER_CALLS = 1 << 62
NEVER_MS = 3600000
GATE = 1.5

ROWS = ["off-O0", "off-O2", "sample", "count", "sample-only", "count-only"]
EXTRA_ROWS = {"W1": ["count-eq"]}
PLAN_HASH = {"W1": "9d342357ad7f58ca", "W2": "c95fe05563edc055"}


def row_setting(row, a):
    """(level, flags, environment) of a row."""
    env = {}
    if row == "off-O0":
        return 0, ["--tier=off"], env
    if row == "off-O2":
        return 2, ["--tier=off"], env
    flags = ["--tier=on"]
    if row.startswith("sample"):
        if row == "sample-only":
            env["ECO_RUN_TIER_HOT_MS"] = str(NEVER_MS)
        elif a.theta_ms is not None:
            env["ECO_RUN_TIER_HOT_MS"] = str(a.theta_ms)
    elif row.startswith("both"):
        env["ECO_RUN_TIER_TEST_DETECT"] = "both-loops" if row.startswith("both-loops") else "both"
        if row.endswith("-only"):
            env["ECO_RUN_TIER_HOT_MS"] = str(NEVER_MS)
            env["ECO_RUN_TIER_TEST_HOT_CALLS"] = str(NEVER_CALLS)
        else:
            if a.theta_ms is not None:
                env["ECO_RUN_TIER_HOT_MS"] = str(a.theta_ms)
            if a.hot_calls is not None:
                env["ECO_RUN_TIER_TEST_HOT_CALLS"] = str(a.hot_calls)
        if a.scan_ms is not None:
            env["ECO_RUN_TIER_TEST_COUNT_SCAN_MS"] = str(a.scan_ms)
    elif row.startswith("count"):
        env["ECO_RUN_TIER_TEST_DETECT"] = "count-loops" if row.startswith("count-loops") else "count"
        if row.endswith("-only"):
            env["ECO_RUN_TIER_TEST_HOT_CALLS"] = str(NEVER_CALLS)
        elif a.hot_calls is not None:
            env["ECO_RUN_TIER_TEST_HOT_CALLS"] = str(a.hot_calls)
        elif row == "count-eq":
            env["ECO_RUN_TIER_TEST_HOT_CALLS"] = str(json.load(open(os.path.join(a.root, "workloads.json")))["N_eq"])
        if a.scan_ms is not None:
            env["ECO_RUN_TIER_TEST_COUNT_SCAN_MS"] = str(a.scan_ms)
    else:
        sys.exit(f"unknown row {row}")
    return 0, flags, env


def num(x):
    return float(x) if x not in ("", None) else None


def quant(v, p):
    return round(v[min(len(v) - 1, int(p * len(v)))], 6) if v else None


def log_stats(prefix, rec):
    """What a row's unit log says: the header pairs, picks, tier jobs, lags, code sizes."""
    ev = prefix + ".events.csv"
    if not os.path.exists(ev):
        return
    lines = open(ev).read().split("\n")
    head = dict(w.split("=", 1) for w in lines[0].split() if "=" in w)
    rec["plan_hash"] = head.get("plan_hash")
    rec["events_head"] = {k: head[k] for k in head if k.startswith(("tier", "threads", "spec", "level"))}
    rows = [l.split(",") for l in lines[2:] if l]
    main_s = next((num(r[3]) for r in rows if r[1] == "main"), None)
    rec["main_s"] = main_s
    tier = [r for r in rows if r[1] == "tier"]
    outcome = {}
    for r in tier:
        outcome[r[11]] = outcome.get(r[11], 0) + 1
    rec["tier_rows"] = outcome
    hot = [r for r in tier if r[11] == "hot"]
    rec["units_tiered"] = len(hot)
    rec["tier_lower_s"] = round(sum(num(r[5]) - num(r[4]) for r in tier if num(r[5]) is not None and num(r[4]) is not None), 3)
    if hot:
        # first-call time of each unit published after main: its call: row's request_s
        first = {r[0]: num(r[3]) for r in rows if r[1].startswith("call:") and num(r[3]) is not None}
        verdict, tier1, before_main = [], [], 0
        for r in hot:
            if r[0] in first:
                verdict.append(num(r[3]) - first[r[0]])
                tier1.append(num(r[6]) - first[r[0]])
            else:
                before_main += 1
        verdict.sort(); tier1.sort()
        pub = sorted(num(r[6]) - num(r[3]) for r in hot)
        rec.update(first_publish_s=round(min(num(r[6]) for r in hot) - (main_s or 0), 3),
                   first_verdict_s=round(min(num(r[3]) for r in hot) - (main_s or 0), 3),
                   last_publish_s=round(max(num(r[6]) for r in hot) - (main_s or 0), 3),
                   verdict_lag_s=dict(p50=quant(verdict, .5), p90=quant(verdict, .9), max=quant(verdict, 1)),
                   tier1_lag_s=dict(p50=quant(tier1, .5), p90=quant(tier1, .9), max=quant(tier1, 1)),
                   publish_latency_s=dict(p50=quant(pub, .5), p90=quant(pub, .9), max=quant(pub, 1)),
                   units_before_main=before_main, tier_object_bytes=sum(int(r[9] or 0) for r in hot))
    ob = prefix + ".objects.csv"
    if os.path.exists(ob):
        kinds = {}
        for l in open(ob).read().split("\n")[1:]:
            c = l.split(",")
            if len(c) >= 6:
                k = kinds.setdefault(c[0], [0, 0, 0])
                k[0] += 1; k[1] += int(c[3]); k[2] += int(c[5])
        rec["objects"] = {k: dict(n=v[0], code=v[1], data=v[2]) for k, v in kinds.items()}
    hp = prefix + ".hot.csv"
    if os.path.exists(hp):
        L = open(hp).read().split("\n")
        h = dict(w.split("=", 1) for w in L[0].split() if "=" in w)
        cols = L[1].split(",")
        rows_h = [l.split(",") for l in L[2:] if l]
        over = cols.index("over_s")
        rec.update(detect=h.get("detect", "sample"), samples=int(h.get("samples", 0)),
                   host_s=float(h.get("host_s", 0)), tier1_s=float(h.get("tier1_s", 0)),
                   scans=int(h.get("scans", 0)), counted=int(h.get("counted", 0)),
                   units_scored=len(rows_h), units_picked=sum(1 for r in rows_h if r[over]),
                   unit_cpu_s=round(sum(float(r[2]) for r in rows_h), 3))
        if "by" in cols:   # the either detector: which source gave each verdict
            by = cols.index("by")
            rec.update(picked_by_sample=sum(1 for r in rows_h if r[by] == "sample"),
                       picked_by_count=sum(1 for r in rows_h if r[by] == "count"),
                       sampling=h.get("sampling"))


def facts_s(err_path):
    """The tier split facts' seconds from the --verbose line of a tiered run."""
    if os.path.exists(err_path):
        for line in open(err_path, errors="replace"):
            if line.startswith("eco-run: tier: ") and " s facts" in line:
                try:
                    return float(line.split(" s lowering and linking, ")[1].split(" s facts")[0])
                except (IndexError, ValueError):
                    return None
    return None


def base_env(d):
    return {"HOME": os.environ["HOME"], "PATH": "/usr/bin:/bin", "LANG": "C.UTF-8",
            "ECO_RUN_UNIT_LOG": f"{d}/u"}


def gate(name):
    r14.touch_registries()
    r14.gate_wait(GATE, name)
    return r14.load_1m()


def pin(a):
    return ["taskset", "-c", f"0-{int(a.cpus) - 1}"] if a.cpus else []


def keep_logs(d):
    for ext in ("code", "functions", "plan"):
        p = f"{d}/u.{ext}.csv"
        if os.path.exists(p):
            os.remove(p)


def finish(a, rec, d):
    wall, rss = r14.time_file(f"{d}/time")
    user, sys_ = r14.time_cpu(f"{d}/time")
    rec.update(wall_s=wall, user_s=user, sys_s=sys_, cpu_s=round((user or 0) + (sys_ or 0), 2), max_rss_kb=rss,
               binary_sha256=r14.sha256(a.binary), cpus=a.cpus or os.cpu_count(), time_utc=time.strftime("%F %T", time.gmtime()))
    if os.path.exists(f"{d}/u.events.csv"):
        log_stats(f"{d}/u", rec)
    f = facts_s(f"{d}/err")
    if f is not None:
        rec["tier_facts_s"] = f
        rec["tier_work_s"] = round(rec.get("tier_lower_s", 0) + f, 3)
    keep_logs(d)
    open(f"{d}/rec.json", "w").write(json.dumps(rec, indent=1))
    with open(os.path.join(a.root, "rows.jsonl"), "a") as fh:
        fh.write(json.dumps(rec) + "\n")
    brief = {k: rec.get(k) for k in ("workload", "row", "label", "load_1m", "figure", "figure_unit", "wall_s", "cpu_s",
                                     "max_rss_kb", "units_picked", "units_tiered", "tier_lower_s", "first_publish_s", "ok")}
    print(json.dumps(brief), flush=True)
    if not rec.get("ok"):
        print(f"OUTPUT CHECK FAILED: {rec['workload']} {rec['row']} {rec['label']} (see {d})", flush=True)
        sys.exit(3)


def start(a, workload, row, label):
    d = os.path.join(a.root, workload.replace(":", "_") + (f"-c{a.cpus}" if a.cpus else ""), f"{label}-{row}")
    if os.path.exists(d):
        sys.exit(f"row {d} exists")
    os.makedirs(d)
    return d


def run_cmd(cmd, env, cwd, d):
    with open(f"{d}/out", "wb") as o, open(f"{d}/err", "wb") as e:
        return subprocess.run(["env", "-i"] + [f"{k}={v}" for k, v in env.items()] + cmd, cwd=cwd, stdout=o, stderr=e,
                              preexec_fn=lambda: __import__("resource").setrlimit(__import__("resource").RLIMIT_CORE, (0, 0))).returncode


def eco_cmd(a, d, level, flags):
    return pin(a) + ["/usr/bin/time", "-v", "-o", f"{d}/time", a.binary, "--no-cache", "--verbose"] + flags + [f"-O{level}"]


def selfc(a, workload, row, label):
    d = start(a, workload, row, label)
    level, flags, env = row_setting(row, a)
    mlir = os.path.join(KEEP00, "compiler.mlir" if workload == "W1" else "compiler-dev.mlir")
    tag = f"d65-{workload}-{label}-{row}" + (f"-c{a.cpus}" if a.cpus else "")
    out = f"{d}/self.mlir"
    r14.clean_builddirs("r14-" + tag)
    cmd = eco_cmd(a, d, level, flags) + ["--program-name=eco", mlir, "--"] + r14.long_args(tag, out)
    load = gate(f"{workload} {row} {label}")
    rc = run_cmd(cmd, {**base_env(d), **env}, r14.BK, d)
    r14.clean_builddirs("r14-" + tag)
    # Both compilers compile the same sources with --optimize: the output is the optimized MLIR.
    good = rc == 0 and os.path.exists(out) and r14.sha256(out) == r14.sha256(os.path.join(KEEP00, "compiler.mlir"))
    if os.path.exists(out):
        os.remove(out)
    rec = dict(workload=workload, row=row, label=label, rc=rc, load_1m=load, ok=good, env=env, cmd=" ".join(cmd))
    wall, _ = r14.time_file(f"{d}/time")
    rec.update(figure=wall, figure_unit="s wall")
    finish(a, rec, d)


def hello(a, workload, row, label):
    d = start(a, workload, row, label)
    level, flags, env = row_setting(row, a)
    cwd = f"{d}/probe"; os.makedirs(cwd)
    shutil.copy(os.path.join(WORK, "examples", "system", "elm.json"), cwd)
    shutil.copytree(os.path.join(WORK, "examples", "system", "src"), os.path.join(cwd, "src"))
    out = f"{d}/hello.mlir"
    cmd = eco_cmd(a, d, level, flags) + ["--program-name=eco", os.path.join(KEEP00, "compiler.mlir"), "--"] + \
        r14.SHORT_ARGS + ["--output=" + out]
    load = gate(f"{workload} {row} {label}")
    rc = run_cmd(cmd, {**base_env(d), **env}, cwd, d)
    sha = r14.sha256(out) if os.path.exists(out) else ""
    ref = os.path.join(a.root, "W3.ref")
    if rc == 0 and sha and not os.path.exists(ref):
        open(ref, "w").write(sha)   # the first run of the session (an off row) is the reference
    good = rc == 0 and sha != "" and sha == open(ref).read()
    shutil.rmtree(cwd, ignore_errors=True)
    if os.path.exists(out):
        os.remove(out)
    rec = dict(workload=workload, row=row, label=label, rc=rc, load_1m=load, ok=good, out_sha256=sha, env=env, cmd=" ".join(cmd))
    wall, _ = r14.time_file(f"{d}/time")
    rec.update(figure=wall, figure_unit="s wall")
    finish(a, rec, d)


def bench_sizes():
    return {w["name"]: w["size"] for w in json.load(open(os.path.join(PRED, "baseline", "peak-o2.json")))["workloads"]}


def bench_one(a, workload, row, label, name, args):
    """One Bench process: `--json <args> <name>=<size>`; the figure is its median timed run."""
    d = start(a, workload, row, label)
    level, flags, env = row_setting(row, a)
    size = bench_sizes()[name]
    cmd = eco_cmd(a, d, level, flags) + [BENCH_MLIR, "--", "--json"] + args + [f"{name}={size}"]
    load = gate(f"{workload} {row} {label}")
    rc = run_cmd(cmd, {**base_env(d), "ECO_HOME": ECO_HOME, **env}, d, d)
    rec = dict(workload=workload, row=row, label=label, rc=rc, load_1m=load, env=env, cmd=" ".join(cmd), bench=name)
    good = rc == 0
    if good:
        try:
            w = r14.json_workload(f"{d}/out")
            rec.update(figure=w["medianMs"], figure_unit="ms median", times_ms=w.get("timesMs"),
                       fastest_ms=w.get("fastestMs"), size=w.get("size"), checksum=w.get("checksum", w.get("result")))
            good = bool(w["ok"]) and w["size"] == size
        except (ValueError, KeyError) as e:
            rec["error"] = str(e); good = False
    rec["ok"] = good
    finish(a, rec, d)


def synthetic(a, workload, row, label):
    d = start(a, workload, row, label)
    level, flags, env = row_setting(row, a)
    wl = json.load(open(os.path.join(a.root, "workloads.json")))[workload]
    cmd = eco_cmd(a, d, level, flags) + [wl["mlir"], "--"] + wl.get("args", [])
    load = gate(f"{workload} {row} {label}")
    rc = run_cmd(cmd, {**base_env(d), "ECO_HOME": ECO_HOME, **env}, d, d)
    text = open(f"{d}/out", errors="replace").read().split("\n=== GC Statistics")[0].strip()
    good = rc == 0 and text == wl["expect"]
    rec = dict(workload=workload, row=row, label=label, rc=rc, load_1m=load, ok=good, stdout=text[:200], env=env, cmd=" ".join(cmd))
    wall, _ = r14.time_file(f"{d}/time")
    rec.update(figure=wall, figure_unit="s wall")
    finish(a, rec, d)


def geomean(v):
    return math.exp(sum(math.log(x) for x in v) / len(v))


def jit_core(a, workload, row, label):
    """W4: run.mjs over the jit-core list, 3 processes per workload, as spec-predict-peak.sh's
    variant o0 (o2 for off-O2), with the row's wrapper as the eco-run binary."""
    d = start(a, workload, row, label)
    level, flags, env = row_setting(row, a)
    os.makedirs(f"{d}/ulog")
    wrap = f"{d}/erun.sh"
    exports = "".join(f"export {k}={v}\n" for k, v in env.items())
    # The unit log of each process: <workload>-<pid>.
    open(wrap, "w").write("#!/bin/bash\n" + exports +
                          'for last; do :; done\nexport ECO_RUN_UNIT_LOG=%s/ulog/${last%%%%=*}-$$\nexec %s %s "$@"\n'
                          % (d, a.binary, " ".join(flags)))
    os.chmod(wrap, 0o755)
    wk = f"{d}/work"; os.makedirs(wk)
    for n in ("elm.json", "run.mjs"):
        shutil.copy(os.path.join(PRED, "benchmarks", n), wk)
    shutil.copytree(os.path.join(PRED, "benchmarks", "src"), os.path.join(wk, "src"))
    mjs = open(f"{wk}/run.mjs").read()
    patched = mjs.replace("    ecoNativePeakMiB: mib(n.peakKiB),\n",
                          "    ecoNativePeakMiB: mib(n.peakKiB), ecoNativeProcs: n.processes, ecoNativeMinMs: n.minMedianMs, ecoNativeMaxMs: n.maxMedianMs,\n", 1)
    if patched == mjs:
        sys.exit("run.mjs patch failed")
    open(f"{wk}/run.mjs", "w").write(patched)
    names = a.only.split(",") if a.only else [l.split()[0] for l in open(os.path.join(PRED, "jit-core.txt")) if l.strip() and not l.startswith("#")]
    wrapper = os.path.join(HERE, "detect-wrap.sh")
    envd = {"HOME": os.environ["HOME"], "PATH": os.environ["PATH"], "LANG": "C.UTF-8", "ECO_HOME": ECO_HOME,
            "ECO": wrapper, "WRAP_FLAGS": f"--no-cache --verbose -O{level}", "WRAP_ERUN": wrap, "WRAP_MLIR": BENCH_MLIR}
    cmd = pin(a) + ["/usr/bin/time", "-v", "-o", f"{d}/time", "timeout", "--kill-after=10", "2400", "node", "run.mjs",
                    "--skip-elm", "--skip-js", "--warmup", "1", "--runs", "5", "--processes", "3"] + names
    load = gate(f"{workload} {row} {label}")
    t0 = time.time()
    rc = run_cmd(cmd, envd, wk, d)
    rec = dict(workload=workload, row=row, label=label, rc=rc, load_1m=load, env=env, cmd=" ".join(cmd), load_end=r14.load_1m(),
               seconds=round(time.time() - t0, 1))
    good = rc == 0 and os.path.exists(f"{wk}/build/results.json")
    if good:
        shutil.copy(f"{wk}/build/results.json", f"{d}/results.json")
        res = {w["name"]: w for w in json.load(open(f"{d}/results.json"))["workloads"]}
        sizes = bench_sizes()
        bad = [n for n in names if n not in res or not res[n]["ok"] or res[n]["size"] != sizes[n]]
        good = not bad
        rec["bad"] = bad
        if good:
            T, H = split_lists()
            med = {n: res[n]["ecoNative"] for n in names}
            rec.update(figure=round(geomean([med[n] for n in names if n in H] or list(med.values())), 3),
                       figure_unit="ms geomean (held-out half)",
                       geomean_all=round(geomean(list(med.values())), 3),
                       geomean_T=round(geomean([med[n] for n in names if n in T]), 3) if any(n in T for n in names) else None,
                       geomean_H=round(geomean([med[n] for n in names if n in H]), 3) if any(n in H for n in names) else None,
                       peak_mib_geomean=round(geomean([res[n]["ecoNativePeakMiB"] for n in names]), 1),
                       medians=med)
    shutil.rmtree(wk, ignore_errors=True)
    # The unit logs of the 78 processes: per process the picks and the tier work; the row's
    # figures are the sums over the workloads of the per-workload medians.
    per = {}
    for f in sorted(os.listdir(f"{d}/ulog")):
        if not f.endswith(".events.csv"):
            continue
        base = f[:-len(".events.csv")]
        r = {}
        log_stats(f"{d}/ulog/{base}", r)
        per.setdefault(base.rsplit("-", 1)[0], []).append(r)
        for ext in ("code", "functions", "plan"):
            p = f"{d}/ulog/{base}.{ext}.csv"
            if os.path.exists(p):
                os.remove(p)
    med = lambda v: sorted(v)[len(v) // 2] if v else 0
    rec["units_tiered"] = sum(med([r.get("units_tiered", 0) for r in rs]) for rs in per.values())
    rec["units_picked"] = sum(med([r.get("units_picked", 0) for r in rs]) for rs in per.values())
    rec["tier_lower_s"] = round(sum(med([r.get("tier_lower_s", 0) for r in rs]) for rs in per.values()), 3)
    if any("picked_by_sample" in r for rs in per.values() for r in rs):
        rec["picked_by_sample"] = sum(med([r.get("picked_by_sample", 0) for r in rs]) for rs in per.values())
        rec["picked_by_count"] = sum(med([r.get("picked_by_count", 0) for r in rs]) for rs in per.values())
    rec["first_publish_s"] = round(med([med([r.get("first_publish_s") or 0 for r in rs]) for rs in per.values()
                                        if any(r.get("first_publish_s") for r in rs)]), 3) if any(
        r.get("first_publish_s") for rs in per.values() for r in rs) else None
    rec["per_workload"] = {n: dict(units_tiered=med([r.get("units_tiered", 0) for r in rs]),
                                   units_picked=med([r.get("units_picked", 0) for r in rs]),
                                   tier_lower_s=med([r.get("tier_lower_s", 0) for r in rs]),
                                   first_publish_s=med([r.get("first_publish_s") or 0 for r in rs]))
                           for n, rs in per.items()}
    rec["ok"] = good
    rec["processes"] = sum(len(v) for v in per.values())
    finish(a, rec, d)


def split_lists():
    """09 Design 1's split: per category in file order, the 1st, 3rd, ... are tuning (T), the
    others held out (H)."""
    T, H, seen = [], [], {}
    for l in open(os.path.join(PRED, "jit-core.txt")):
        if not l.strip() or l.startswith("#"):
            continue
        name, cat = l.split()[:2]
        k = seen.get(cat, 0)
        (T if k % 2 == 0 else H).append(name)
        seen[cat] = k + 1
    return T, H


def run_row(a, workload, row, label):
    if workload in ("W1", "W2"):
        selfc(a, workload, row, label)
    elif workload == "W3":
        hello(a, workload, row, label)
    elif workload == "W4":
        jit_core(a, workload, row, label)
    elif workload == "W5":
        bench_one(a, workload, row, label, "json", ["--warmup", "262", "--runs", "10"])
    elif workload in ("W6a", "W6b"):
        synthetic(a, workload, row, label)
    elif workload in ("W6c", "W6d"):
        name = json.load(open(os.path.join(a.root, "workloads.json")))[workload]["bench"]
        bench_one(a, workload, row, label, name, ["--warmup", "1", "--runs", "5"])
    elif workload.startswith("B:"):
        bench_one(a, workload, row, label, workload[2:], ["--warmup", "1", "--runs", "5"])
    else:
        sys.exit(f"unknown workload {workload}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=DEFAULT_ROOT)
    sub = ap.add_subparsers(dest="what", required=True)
    p = sub.add_parser("pass")
    p.add_argument("workload"); p.add_argument("number", type=int)
    p.add_argument("--rows")
    r = sub.add_parser("row")
    r.add_argument("workload"); r.add_argument("row"); r.add_argument("label")
    sub.add_parser("split")
    for q in (p, r):
        q.add_argument("--cpus"); q.add_argument("--theta-ms", type=int); q.add_argument("--hot-calls", type=int)
        q.add_argument("--scan-ms", type=int); q.add_argument("--binary", default=TIERTEST); q.add_argument("--only")
    a = ap.parse_args()
    os.makedirs(a.root, exist_ok=True)
    if a.what == "split":
        T, H = split_lists()
        print(json.dumps(dict(T=T, H=H)))
        return
    if a.what == "row":
        run_row(a, a.workload, a.row, a.label)
        return
    rows = a.rows.split(",") if a.rows else ROWS + EXTRA_ROWS.get(a.workload, [])
    k = (2 * (a.number - 1)) % len(rows)
    for row in rows[k:] + rows[:k]:
        run_row(a, a.workload, row, f"p{a.number}")


if __name__ == "__main__":
    main()
