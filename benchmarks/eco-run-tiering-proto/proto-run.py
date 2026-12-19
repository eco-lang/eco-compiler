#!/usr/bin/env python3
"""proto-run.py: the row runner and summary of the eco-run tiering prototype
(plans/eco-run-tiering-01-prototype.md). Standard library only.

    proto-run.py row --arm=<id> --mode=dev|opt --probe=long|short [--rep=N] [--cpus=0-3]
                     [--walk-check] [--untimed]
    proto-run.py json --arm=P7packed|P7fresh|P7lazy --rep=N        # Bench json-long, one process
    proto-run.py bench --arm=<id> [--tiny-nursery] [--walk-check] [--linker=rtdyld]   # P1 rows
    proto-run.py decide-b | decide-d2     # the written decision rules (Design 9) -> chosen.json
    proto-run.py summary                  # results.md from rows.csv, json.csv, bench.csv, raw/

Every timed row waits for a 1-minute load below 1.5 and records the load at its start. A row that
exits non-zero, writes another output than the fixed point, or tiers nothing (`list` / `all`
rows) is recorded with ok=false and the command exits 1, which stops the session script.

Locations (environment overrides in brackets):
    the prototype binary   [PROTO_BIN]     /tmp/ecorun/tier-build/keep/tier01/eco-run-proto
    step 00's kept inputs  [PROTO_KEEP00]  /tmp/ecorun/tier-build/keep/tier00
    scratch and raw rows   [PROTO_ROOT]    /tmp/ecorun/tier-build/step01
    fixed Bench inputs     [PROTO_PRED]    /home/dev/ecorun-keep/predloop-inputs
The plan named /home/dev/ecorun-keep/tier0{0,1} and /tmp/ecorun/tier/01; the series' brief moved
them (see NOTES.md).
"""

import csv
import gzip
import hashlib
import importlib.util
import json
import math
import os
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
WORK = os.path.dirname(os.path.dirname(HERE))
ROOT = os.environ.get("PROTO_ROOT", "/tmp/ecorun/tier-build/step01")
BIN = os.environ.get("PROTO_BIN", "/tmp/ecorun/tier-build/keep/tier01/eco-run-proto")
KEEP00 = os.environ.get("PROTO_KEEP00", "/tmp/ecorun/tier-build/keep/tier00")
PRED = os.environ.get("PROTO_PRED", "/home/dev/ecorun-keep/predloop-inputs")
GATE = 1.5

_spec = importlib.util.spec_from_file_location("r14", os.path.join(WORK, "benchmarks", "eco-run-r14.py"))
r14 = importlib.util.module_from_spec(_spec)
sys.modules["r14"] = r14
_spec.loader.exec_module(r14)

ROWS_CSV = os.path.join(ROOT, "rows.csv")
JSON_CSV = os.path.join(ROOT, "json.csv")
BENCH_CSV = os.path.join(ROOT, "bench.csv")
CHOSEN = os.path.join(ROOT, "chosen.json")
BARS = os.path.join(ROOT, "bars.json")

ROW_FIELDS = ["row", "arm", "mode", "probe", "cpus", "rep", "level", "timed", "ok", "check", "rc",
              "wall_s", "user_s", "sys_s", "max_rss_kb", "out_sha256", "load_1m", "affinity",
              "threads", "spec_threads", "main_s", "units_called", "pauses", "pause_s",
              "pause_p99_ms", "pause_max_ms", "queued", "lowered", "published", "abandoned",
              "abandoned_abi", "cancelled", "packed", "fresh", "tier_cpu_s", "link_cpu_s",
              "facts_ms", "exit_wait_ms", "pauses_behind_link", "behind_link_ms", "slab_bytes",
              "samples", "overruns", "lower_wait_p50_ms", "link_wait_p50_ms", "link_wait_p99_ms",
              "last_published_s", "binary_sha256", "started", "env", "proto_end"]
JSON_FIELDS = ["row", "arm", "rep", "ok", "rc", "median_ms", "min_ms", "max_ms", "times_ms",
               "wall_s", "user_s", "sys_s", "max_rss_kb", "load_1m", "published", "startup_tiered",
               "slab_bytes", "env", "started"]
BENCH_FIELDS = ["arm", "workload", "size", "ok", "check", "rc", "wall_s", "max_rss_kb", "queued",
                "published", "abandoned", "abandoned_abi", "cancelled", "median_ms", "env"]


# -------------------------------------------------------------------------------------------
# Arms (Design 8)

def chosen():
    if not os.path.exists(CHOSEN):
        sys.exit("proto-run: no chosen.json yet (run decide-b first)")
    return json.load(open(CHOSEN))


def tier_env(mode, threads, k, place, facts="tier", ab="a", list_path=None):
    env = ["ECO_PROTO_TIER=list",
           "ECO_PROTO_TIER_LIST=" + (list_path or os.path.join(KEEP00, f"hotlist-{mode}-{ab}.csv")),
           f"ECO_PROTO_TIER_THREADS={threads}", f"ECO_PROTO_TIER_K={k}", f"ECO_PROTO_TIER_PLACE={place}"]
    if facts == "base":
        env.append("ECO_PROTO_TIER_FACTS=base")
    return env


def arm_config(arm, mode, cpus):
    """(eco-run level, extra environment) of an arm."""
    if arm in ("off-O0", "small-O0", "P8off"):
        return 0, []
    if arm in ("off-O2", "small-O2"):
        return 2, []
    if arm == "P8s1":
        return 0, ["ECO_PROTO_SAMPLER=1000"]
    fixed = {"P2k2": ("idle", 2, "fresh"), "P2k4": ("idle", 4, "fresh"), "P3": ("quiet", 2, "fresh"),
             "P4": ("ahead", 2, "fresh"), "P5self": ("idle", 2, "fresh-self")}
    if arm in fixed:
        return 0, tier_env(mode, *fixed[arm])
    c = chosen()
    if arm == "P5":      # the chosen thread rule with fresh pages (block C's control row)
        return 0, tier_env(mode, c["threads"], c["k"], "fresh")
    if arm == "P5selfc":  # the same, the tier thread linking its own object (R-A's control)
        return 0, tier_env(mode, c["threads"], c["k"], "fresh-self")
    if arm == "P6":
        return 0, tier_env(mode, c["threads"], c["k"], "pause:100")
    if arm == "Pb":
        return 0, tier_env(mode, c["threads"], c["k"], c["place"], facts="base", ab="b")
    if arm in ("best", "P1walk"):
        return 0, tier_env(mode, c["threads"], c["k"], c["place"])
    if arm == "small-best":   # effective k on 4 CPUs: min(k, T-1-S = 2, max(1, 4-2-1)) = 1
        return 0, tier_env(mode, c["threads"], 1, c["place"])
    if arm.startswith("theta1"):   # information: step 00's model list at theta = 1 ms
        return 0, tier_env(mode, c["threads"], c["k"], c["place"],
                           list_path=os.path.join(ROOT, "theta1", f"hotlist-{mode}-a.csv"))
    sys.exit(f"proto-run: unknown arm {arm}")


def sha256_full(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def append_csv(path, fields, rec):
    new = not os.path.exists(path)
    with open(path, "a", newline="") as f:
        w = csv.DictWriter(f, fieldnames=fields, lineterminator="\n", extrasaction="ignore")
        if new:
            w.writeheader()
        w.writerow(rec)


def read_csv(path):
    if not os.path.exists(path):
        return []
    with open(path, newline="") as f:
        return list(csv.DictReader(f))


def proto_end(path):
    """The key=value pairs of a proto log's `# end` line, and its unit rows."""
    end, rows = {}, []
    if not os.path.exists(path):
        return end, rows
    with open(path, newline="") as f:
        lines = f.read().split("\n")
    body = [l for l in lines if l and not l.startswith("#")]
    rows = list(csv.DictReader(body))
    for l in lines:
        if l.startswith("# end "):
            for kv in l[6:].split():
                k, _, v = kv.partition("=")
                end[k] = v
    return end, rows


def quantile(xs, q):
    xs = sorted(xs)
    if not xs:
        return None
    return xs[min(len(xs) - 1, int(q * len(xs)))]


def parse_args(argv):
    out = {}
    for a in argv:
        if not a.startswith("--"):
            sys.exit(f"proto-run: unexpected argument {a}")
        k, eq, v = a[2:].partition("=")
        out[k] = v if eq else True
    return out


def base_env():
    return ["HOME=" + os.environ["HOME"], "PATH=/usr/bin:/bin", "LANG=C.UTF-8"]


# -------------------------------------------------------------------------------------------
# row: one P_long or P_short run of the compiler

def expected_short():
    """The Hello MLIR's hash: step 00's (every one of its four P_short runs wrote it)."""
    for d, _, files in os.walk(os.path.join(os.path.dirname(KEEP00.rstrip("/")), "..", "step00", "hist")):
        if "runs.csv" in files and "tier00" in d and "peak" not in d:
            for r in read_csv(os.path.join(d, "runs.csv")):
                if r.get("probe") == "short" and r.get("ok") == "true":
                    return r["out_sha256"]
    return ""


def row(args):
    arm, mode, probe = args["arm"], args["mode"], args.get("probe", "long")
    cpus = args.get("cpus", "")
    if arm.startswith("small-") and not cpus:
        cpus = "0-3"
    rep = int(args.get("rep", 1))
    timed = not args.get("untimed")
    level, extra = arm_config(arm, mode, cpus)
    if args.get("walk-check") or arm == "P1walk":
        extra = extra + ["ECO_GC_WALK_CHECK=1"]
    name = f"{arm}-{mode}-{probe}" + (f"-r{rep}" if rep > 1 else "")
    d = os.path.join(ROOT, "rows", name)
    if os.path.exists(d):
        sys.exit(f"proto-run: row {name} exists ({d}); a repeat needs another --rep")
    os.makedirs(d)
    tiering = any(e.startswith("ECO_PROTO_TIER=") for e in extra)
    env = base_env() + [f"ECO_RUN_UNIT_LOG={d}/u", f"ECO_PROTO_TIER_LOG={d}/proto.log"] + extra
    mlir = os.path.join(KEEP00, "compiler-dev.mlir") if mode == "dev" else r14.OPT_MLIR
    tmp = os.path.join(ROOT, "tmp", name)
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(tmp)
    if probe == "short":
        cwd = os.path.join(tmp, "probe")
        os.makedirs(cwd)
        shutil.copy(os.path.join(WORK, "examples", "system", "elm.json"), cwd)
        shutil.copytree(os.path.join(WORK, "examples", "system", "src"), os.path.join(cwd, "src"))
        out = os.path.join(tmp, "hello.mlir")
        argv = r14.SHORT_ARGS + ["--output=" + out]
        want = expected_short()
    else:
        cwd = r14.BK
        out = os.path.join(tmp, "self.mlir")
        tag = "p01-" + name
        r14.clean_builddirs("r14-" + tag)
        argv = r14.long_args(tag, out)
        want = r14.sha256(r14.OPT_MLIR)
    r14.touch_registries()
    cmd = ["env", "-i"] + env + ["/usr/bin/time", "-v", "-o", f"{d}/time", BIN, "--no-cache",
                                 f"-O{level}", "--program-name=eco", mlir, "--"] + argv
    if cpus:
        cmd = ["taskset", "-c", cpus] + cmd
    if timed:
        r14.gate_wait(GATE, name)
    load = r14.load_1m()
    started = time.strftime("%Y-%m-%dT%H:%M:%S")
    print(f"-- {name} (load {load})", flush=True)
    with open(f"{d}/out", "wb") as o, open(f"{d}/err", "wb") as e:
        rc = subprocess.run(cmd, cwd=cwd, stdout=o, stderr=e).returncode
    if probe != "short":
        r14.clean_builddirs("r14-" + tag)
    wall, rss = r14.time_file(f"{d}/time")
    user, sys_ = r14.time_cpu(f"{d}/time")
    rec = {"row": name, "arm": arm, "mode": mode, "probe": probe, "cpus": cpus or "all", "rep": rep,
           "level": level, "timed": int(timed), "rc": rc, "wall_s": wall, "user_s": user,
           "sys_s": sys_, "max_rss_kb": rss, "load_1m": load, "started": started,
           "env": " ".join(extra), "binary_sha256": sha256_full(BIN)[:16],
           "affinity": cpus or ",".join(str(c) for c in sorted(os.sched_getaffinity(0)))}
    good = rc == 0 and os.path.exists(out) and os.path.getsize(out) > 0
    rec["check"] = "ok" if good else (f"status {rc}" if rc else "no output")
    rec["out_sha256"] = r14.sha256(out) if good else ""
    if good and want and rec["out_sha256"] != want:
        good, rec["check"] = False, f"output {rec['out_sha256']} is not {want}"
    try:
        log = r14.read_unit_log(f"{d}/u")
        r14.log_summary(rec, log)
        pauses = [e["released_s"] - e["request_s"] for e in r14.call_rows(log)
                  if e["released_s"] is not None and e["request_s"] is not None]
        rec.update(pauses=len(pauses), pause_s=round(sum(pauses), 3),
                   pause_p99_ms=round(1000 * (quantile(pauses, 0.99) or 0), 3),
                   pause_max_ms=round(1000 * max(pauses, default=0), 1))
    except (OSError, ValueError, KeyError, TypeError) as err:
        good, rec["check"] = False, f"unit log unusable: {err}"
    end, units = proto_end(f"{d}/proto.log")
    rec["proto_end"] = " ".join(f"{k}={v}" for k, v in end.items())
    for k in ("queued", "lowered", "published", "abandoned", "abandoned_abi", "cancelled", "packed",
              "fresh", "tier_cpu_s", "link_cpu_s", "facts_ms", "exit_wait_ms", "pauses_behind_link",
              "behind_link_ms", "slab_bytes", "samples", "overruns"):
        rec[k] = end.get(k, "")

    def f(u, k):
        return float(u[k]) if u.get(k) else None
    hot = [u for u in units if u["outcome"] == "hot"]
    lw = [1000 * (f(u, "start_s") - f(u, "queued_s")) for u in hot if f(u, "start_s") is not None]
    kw = [1000 * (f(u, "linked_s") - f(u, "lowered_s")) for u in hot if f(u, "linked_s") is not None]
    rec["lower_wait_p50_ms"] = round(quantile(lw, 0.5), 2) if lw else ""
    rec["link_wait_p50_ms"] = round(quantile(kw, 0.5), 3) if kw else ""
    rec["link_wait_p99_ms"] = round(quantile(kw, 0.99), 3) if kw else ""
    rec["last_published_s"] = max((f(u, "published_s") for u in hot), default="")
    if good and tiering and int(end.get("published", 0) or 0) == 0:
        good, rec["check"] = False, "Hot = 0 (no tier-1 unit was published)"
    if good and cpus == "0-3" and not (rec.get("threads") == "4" and rec.get("spec_threads") == "1"):
        good, rec["check"] = False, (f"taskset did not reach the thread counts: threads="
                                     f"{rec.get('threads')} spec_threads={rec.get('spec_threads')}")
    rec["ok"] = "true" if good else "false"
    append_csv(ROWS_CSV, ROW_FIELDS, rec)
    # Keep the events and the proto log; drop the large tables and the output.
    for k in ("functions", "plan", "code", "objects"):
        p = f"{d}/u.{k}.csv"
        if os.path.exists(p):
            os.remove(p)
    p = f"{d}/u.events.csv"
    if os.path.exists(p):
        with open(p, "rb") as src, gzip.open(p + ".gz", "wb") as dst:
            shutil.copyfileobj(src, dst)
        os.remove(p)
    shutil.rmtree(tmp, ignore_errors=True)
    print(f"   {name}: {rec['check']}, wall {wall} s, cpu {None if user is None else round(user + sys_, 1)} s, "
          f"rss {rss} kB, main {rec.get('main_s')} s, pauses {rec.get('pauses')} / {rec.get('pause_s')} s, "
          f"published {rec.get('published')}", flush=True)
    if not good:
        sys.exit(1)


# -------------------------------------------------------------------------------------------
# json: Bench json-long, one process (block E)

def p7_env(arm):
    if arm == "P7packed":
        return 0, ["ECO_PROTO_TIER=all", "ECO_PROTO_TIER_PLACE=sync-packed", "ECO_RUN_SPECULATE=off"]
    if arm == "P7fresh":
        return 0, ["ECO_PROTO_TIER=all", "ECO_PROTO_TIER_PLACE=sync-fresh", "ECO_RUN_SPECULATE=off"]
    if arm == "P7lazy":
        return 2, []
    sys.exit(f"proto-run: json arm {arm}?")


def json_run(args):
    arm, rep = args["arm"], int(args.get("rep", 1))
    level, extra = p7_env(arm)
    name = f"json-{arm}-{rep}"
    d = os.path.join(ROOT, "json")
    os.makedirs(d, exist_ok=True)
    if os.path.exists(f"{d}/{name}.out"):
        sys.exit(f"proto-run: {name} exists")
    env = base_env() + [f"ECO_PROTO_TIER_LOG={d}/{name}.proto.log"] + extra
    cmd = ["env", "-i"] + env + ["/usr/bin/time", "-v", "-o", f"{d}/{name}.time", BIN, f"-O{level}",
                                 "--no-cache", "--report-lowering", os.path.join(PRED, "bench-opt.mlir"),
                                 "--", "--json", "--warmup", "262", "--runs", "10", "json=25000"]
    r14.gate_wait(GATE, name)
    load = r14.load_1m()
    started = time.strftime("%Y-%m-%dT%H:%M:%S")
    with open(f"{d}/{name}.out", "wb") as o, open(f"{d}/{name}.err", "wb") as e:
        rc = subprocess.run(cmd, stdout=o, stderr=e).returncode
    wall, rss = r14.time_file(f"{d}/{name}.time")
    user, sys_ = r14.time_cpu(f"{d}/{name}.time")
    rec = {"row": name, "arm": arm, "rep": rep, "rc": rc, "wall_s": wall, "user_s": user,
           "sys_s": sys_, "max_rss_kb": rss, "load_1m": load, "env": " ".join(extra), "started": started}
    good = rc == 0
    try:
        w = r14.json_workload(f"{d}/{name}.out")
        rec.update(median_ms=w["medianMs"], min_ms=min(w["timesMs"]), max_ms=max(w["timesMs"]),
                   times_ms=" ".join(str(t) for t in w["timesMs"]))
    except (ValueError, KeyError, OSError) as err:
        good = False
        print(f"   {name}: {err}", flush=True)
    end, _ = proto_end(f"{d}/{name}.proto.log")
    rec.update(published=end.get("published", ""), startup_tiered=end.get("startup_tiered", ""),
               slab_bytes=end.get("slab_bytes", ""))
    if good and level == 0 and int(end.get("published", 0) or 0) == 0:
        good = False
    rec["ok"] = "true" if good else "false"
    append_csv(JSON_CSV, JSON_FIELDS, rec)
    print(f"-- {name}: ok={rec['ok']} median {rec.get('median_ms')} ms wall {wall} s rss {rss} kB "
          f"published {rec.get('published')} load {load}", flush=True)
    if not good:
        sys.exit(1)


# -------------------------------------------------------------------------------------------
# bench: the P1 correctness rows on Bench (block H), one process per workload, untimed

def bench(args):
    arm = args["arm"]
    extra = ["ECO_PROTO_TIER=all", "ECO_PROTO_TIER_PLACE=fresh", "ECO_PROTO_TIER_THREADS=idle",
             "ECO_PROTO_TIER_K=2", "ECO_PROTO_TIER_DRAIN=1"]
    if args.get("place"):
        extra[1] = "ECO_PROTO_TIER_PLACE=" + args["place"]
    if args.get("tiny-nursery"):
        extra.append("ECO_HEAP_CONFIG=" + os.path.join(WORK, "test", "support", "heap-tiny-nursery.json"))
    if args.get("walk-check"):
        extra.append("ECO_GC_WALK_CHECK=1")
    if args.get("linker"):
        extra.append("ECO_JIT_LINKER=" + args["linker"])
    base = {w["name"]: w["size"] for w in
            json.load(open(os.path.join(PRED, "baseline", "peak-o2.json")))["workloads"]}
    names = [l.split()[0] for l in open(os.path.join(PRED, "jit-core.txt"))
             if l.strip() and not l.startswith("#")]
    jobs = [(n, base[n], ["--warmup", "1", "--runs", "5"]) for n in names]
    jobs.append(("json", 25000, ["--warmup", "262", "--runs", "10"]))
    d = os.path.join(ROOT, "bench", arm)
    if os.path.exists(d):
        sys.exit(f"proto-run: {d} exists")
    os.makedirs(d)
    bad = 0
    for i, (n, size, timing) in enumerate(jobs):
        tag = f"{i:02d}-{n}"
        env = base_env() + [f"ECO_PROTO_TIER_LOG={d}/{tag}.proto.log"] + extra
        cmd = ["env", "-i"] + env + ["/usr/bin/time", "-v", "-o", f"{d}/{tag}.time", "timeout", "1800",
                                     BIN, "--no-cache", "-O0", os.path.join(PRED, "bench-opt.mlir"),
                                     "--", "--json"] + timing + [f"{n}={size}"]
        with open(f"{d}/{tag}.out", "wb") as o, open(f"{d}/{tag}.err", "wb") as e:
            rc = subprocess.run(cmd, stdout=o, stderr=e).returncode
        wall, rss = r14.time_file(f"{d}/{tag}.time")
        end, _ = proto_end(f"{d}/{tag}.proto.log")
        rec = {"arm": arm, "workload": n + ("-long" if i == len(jobs) - 1 else ""), "size": size,
               "rc": rc, "wall_s": wall, "max_rss_kb": rss, "env": " ".join(extra)}
        for k in ("queued", "published", "abandoned", "abandoned_abi", "cancelled"):
            rec[k] = end.get(k, "")
        good, check = rc == 0, "ok" if rc == 0 else f"status {rc}"
        if good:
            try:
                w = r14.json_workload(f"{d}/{tag}.out")
                rec["median_ms"] = w["medianMs"]
                if w["size"] != size:
                    good, check = False, f"size {w['size']} is not {size}"
            except (ValueError, KeyError, OSError) as err:
                good, check = False, str(err)
        if good and int(end.get("published", 0) or 0) == 0:
            good, check = False, "Hot = 0"
        rec["ok"], rec["check"] = ("true" if good else "false"), check
        bad += not good
        append_csv(BENCH_CSV, BENCH_FIELDS, rec)
        print(f"-- {arm} {tag}: {check}, wall {wall} s, published {rec.get('published')}, "
              f"abandoned {rec.get('abandoned')}", flush=True)
    if bad:
        sys.exit(1)


# -------------------------------------------------------------------------------------------
# Readers for the decisions

def long_rows(arm, mode, probe="long", cpus="all"):
    return [r for r in read_csv(ROWS_CSV) if r["arm"] == arm and r["mode"] == mode and
            r["probe"] == probe and r["cpus"] == cpus and r["ok"] == "true" and r["timed"] == "1"]


class Stat:
    """An arm's value: the mean of its walls, and its spread (max - min) / mean (for two runs:
    |run1 - run2| / mean)."""

    def __init__(self, xs):
        self.xs = list(xs)
        self.n = len(self.xs)
        self.mean = sum(self.xs) / self.n if self.n else None
        self.spread = (max(self.xs) - min(self.xs)) / self.mean if self.n > 1 else None

    def __str__(self):
        if not self.n:
            return "missing"
        s = f"{self.mean:.2f} s"
        return s + (f" (spread {100 * self.spread:.2f} %, n={self.n})" if self.n > 1 else " (one run)")


def wall(arm, mode, probe="long", cpus="all"):
    return Stat(float(r["wall_s"]) for r in long_rows(arm, mode, probe, cpus))


def compare(x, y):
    """('beats' | 'not worse' | 'worse' | 'inconclusive', threshold n) for X against Y."""
    if not x.n or not y.n:
        return "missing", None
    n = max(0.01, 2 * max(x.spread or 0.0, y.spread or 0.0))
    if n > 0.03:
        return "inconclusive", n
    if x.mean < (1 - n) * y.mean:
        return "beats", n
    if x.mean <= (1 + n) * y.mean:
        return "not worse", n
    return "worse", n


def decide_b(args=None, write=True):
    notes, table = [], {}
    for mode in r14.MODES:
        s = {a: wall(a, mode) for a in ("P2k2", "P2k4", "P3", "P4")}
        table[mode] = s
    c23 = {m: compare(table[m]["P2k2"], table[m]["P3"]) for m in r14.MODES}
    c42 = {m: compare(table[m]["P2k4"], table[m]["P2k2"]) for m in r14.MODES}
    c4 = {m: (compare(table[m]["P4"], table[m]["P2k2"]), compare(table[m]["P4"], table[m]["P3"]))
          for m in r14.MODES}
    res23 = [c23[m][0] for m in r14.MODES]
    if "inconclusive" in res23 or "missing" in res23:
        d3, why = "a", "inconclusive (a threshold above 3 %): the index's default (a), flagged for the master"
    elif "beats" in res23 and "worse" not in res23:
        d3, why = "a", "P2k2 beats P3 in a mode and is not worse in the other"
    else:
        d3, why = "b'", "P2k2 does not beat P3 beyond the noise threshold in any mode (or is worse in one)"
    res42 = [c42[m][0] for m in r14.MODES]
    if "inconclusive" in res42 or "missing" in res42:
        k, kwhy = 2, "inconclusive: the index's default k = 2, flagged for the master"
    elif "beats" in res42 and "worse" not in res42:
        k, kwhy = 4, "P2k4 beats P2k2 in a mode and is not worse in the other"
    else:
        k, kwhy = 2, "P2k4 does not beat P2k2 beyond the noise threshold"
    p4_flag = all(c4[m][0][0] == "beats" and c4[m][1][0] == "beats" for m in r14.MODES)
    out = {"threads": "idle" if d3 == "a" else "quiet", "k": k, "place": "fresh", "D3": d3,
           "D3_why": why, "k_why": kwhy, "P4_beats_both_in_both_modes": p4_flag}
    if write:
        if os.path.exists(CHOSEN):
            old = json.load(open(CHOSEN))
            out["place"] = old.get("place", "fresh") if old.get("D2") else "fresh"
        json.dump(out, open(CHOSEN, "w"), indent=2)
        print(json.dumps(out, indent=2))
    return out, table, c23, c42, c4


def peak_file(pid, variant):
    return os.path.join(ROOT, "raw", pid, f"peak-{variant}.json")


def peak_stats(path):
    ws = json.load(open(path))["workloads"]
    med = [w["ecoNative"] for w in ws]
    rss = [w["ecoNativePeakMiB"] for w in ws]
    return {"geomean": r14.geomean(med), "sum": sum(med), "rss_geomean": r14.geomean(rss),
            "rss_max": max(rss), "ok": all(w["ok"] for w in ws), "n": len(ws)}


def layout_cost():
    """The layout cost of D2 (Design 9) with its parts, or None while rows are missing."""
    pf = [peak_file("01-p7fresh", "o0"), peak_file("01-p7fresh-r2", "o0")]
    pp = [peak_file("01-p7packed", "o0"), peak_file("01-p7packed-r2", "o0")]
    if not all(os.path.exists(p) for p in pf + pp):
        return None
    # Interleaved P F F P: the pairs are (packed 1, fresh 1) and (packed 2, fresh 2).
    r1, _ = r14.peak_ratio(pp[0], pf[0])
    r2, _ = r14.peak_ratio(pp[1], pf[1])
    jit = (r1 + r2) / 2
    jit_spread = abs(r1 - r2) / jit
    jd = os.path.join(ROOT, "json")
    jf = [f"{jd}/json-P7fresh-{i}.out" for i in range(1, 6)]
    jp = [f"{jd}/json-P7packed-{i}.out" for i in range(1, 6)]
    if not all(os.path.exists(p) for p in jf + jp):
        return None
    a, b = r14.json_pool(jf), r14.json_pool(jp)
    jsn = a["median"] / b["median"]
    jsn_spread = max(a["spread"], b["spread"])
    cost = max(jit, jsn) - 1
    spread = jit_spread if jit >= jsn else jsn_spread
    return {"jit_ratio": jit, "jit_pairs": [r1, r2], "jit_spread": jit_spread, "json_ratio": jsn,
            "json_fresh": a, "json_packed": b, "json_spread": jsn_spread, "cost": cost,
            "spread": spread, "threshold": max(0.02, 2 * spread)}


def decide_d2(args=None, write=True):
    c = chosen()
    lc = layout_cost()
    if lc is None:
        sys.exit("proto-run: block E's rows are missing")
    p6 = {m: compare(wall("P6", m), p5_stat(m, c)) for m in r14.MODES}
    if lc["cost"] <= lc["threshold"]:
        d2, why = "a", "the layout cost is within max(2 %, 2 x its spread)"
    elif all(p6[m][0] in ("beats", "not worse") for m in r14.MODES):
        d2, why = "a'", "the layout cost is above the threshold and P6 is not worse than P5 in either mode"
    else:
        d2, why = "a", ("the layout cost is above the threshold but P6 is slower than (or inconclusive "
                        "against) P5: packing at pauses buys nothing; both numbers go to the user")
    if write:
        c.update(D2=d2, D2_why=why, place="pause:100" if d2 == "a'" else "fresh",
                 layout_cost=lc["cost"], layout_threshold=lc["threshold"])
        json.dump(c, open(CHOSEN, "w"), indent=2)
        print(json.dumps(c, indent=2))
    return d2, why, lc, p6


def chosen_b_arm(c):
    if c["threads"] == "idle":
        return "P2k4" if c["k"] == 4 else "P2k2"
    return "P3"


def p5_stat(mode, c):
    """P5: every fresh-page row of the chosen thread rule (block B's two and block C's one)."""
    xs = [float(r["wall_s"]) for r in long_rows(chosen_b_arm(c), mode) + long_rows("P5", mode)]
    return Stat(xs)


# -------------------------------------------------------------------------------------------
# summary

def md_table(w, head, rows):
    w("| " + " | ".join(head) + " |")
    w("|" + "---|" * len(head))
    for r in rows:
        w("| " + " | ".join("" if x is None else str(x) for x in r) + " |")
    w()


def fx(x, nd=2):
    return "" if x in (None, "") else f"{float(x):.{nd}f}"


def summary(args):
    lines = []
    w = lambda s="": lines.append(s)
    rows = read_csv(ROWS_CSV)
    bars = json.load(open(BARS)) if os.path.exists(BARS) else {}
    c = json.load(open(CHOSEN)) if os.path.exists(CHOSEN) else None
    w("# eco-run tiering prototype (step 01): results")
    w()
    w("Written by `proto-run.py summary` from the rows under `" + ROOT + "`. Every `list` row is")
    w("**optimistic**: it tiers step 00's hot units at the times step 00's model found them hot")
    w("(perfect foresight, no detection lag, no sampler, no wrong guesses).")
    w()
    w("## Every compiler row")
    w()
    md_table(w, ["row", "arm", "mode", "probe", "CPUs", "level", "wall s", "user+sys s", "peak RSS GiB",
                 "load at start", "threads/spec", "main at s", "pauses", "pause s", "pause p99 / max ms",
                 "tier units published / queued", "abandoned (abi)", "packed / fresh", "tier lowering CPU s",
                 "tier facts ms", "exit wait ms", "pauses behind a tier link (ms)", "check"],
             [[r["row"], r["arm"], r["mode"], r["probe"], r["cpus"], "-O" + r["level"], fx(r["wall_s"]),
               fx(float(r["user_s"]) + float(r["sys_s"])) if r["user_s"] else "",
               fx(float(r["max_rss_kb"]) / 1048576) if r["max_rss_kb"] else "", r["load_1m"],
               f"{r['threads']}/{r['spec_threads']}", fx(r["main_s"]), r["pauses"], fx(r["pause_s"]),
               f"{r['pause_p99_ms']} / {r['pause_max_ms']}",
               f"{r['published']} / {r['queued']}" if r["queued"] not in ("", "0") else "-",
               f"{r['abandoned']} ({r['abandoned_abi']})" if r["queued"] not in ("", "0") else "-",
               f"{r['packed']} / {r['fresh']}" if r["queued"] not in ("", "0") else "-",
               r["tier_cpu_s"] if r["queued"] not in ("", "0") else "-",
               r["facts_ms"] if r["queued"] not in ("", "0") else "-", r["exit_wait_ms"],
               f"{r['pauses_behind_link']} ({r['behind_link_ms']})" if r["queued"] not in ("", "0") else "-",
               ("ok " + r["out_sha256"][:8]) if r["ok"] == "true" else "FAILED: " + r["check"]]
              for r in rows])

    w("## Arm values (mean of the timed runs; spread = (max - min) / mean)")
    w()
    arms = []
    for r in rows:
        key = (r["arm"], r["mode"], r["probe"], r["cpus"])
        if key not in arms and r["timed"] == "1":
            arms.append(key)
    vals = []
    for arm, mode, probe, cpus in arms:
        rs = long_rows(arm, mode, probe, cpus)
        s = Stat(float(r["wall_s"]) for r in rs)
        if not s.n:
            continue
        cpu = Stat(float(r["user_s"]) + float(r["sys_s"]) for r in rs)
        rss = max(float(r["max_rss_kb"]) for r in rs) / 1048576
        vals.append([arm, mode, probe, cpus, s.n, fx(s.mean), fx(100 * s.spread) if s.spread is not None else "-",
                     " / ".join(fx(x) for x in s.xs), fx(cpu.mean), fx(rss)])
    md_table(w, ["arm", "mode", "probe", "CPUs", "runs", "mean wall s", "spread %", "walls s",
                 "mean user+sys s", "max peak RSS GiB"], vals)

    # Drift against step 00.
    if bars:
        w("## Baselines and the drift check against step 00")
        w()
        dr = []
        for mode in r14.MODES:
            for arm, key in (("off-O0", "P0"), ("off-O2", "P2")):
                s = wall(arm, mode)
                p00 = bars["step00"][mode][key]
                if s.n:
                    d = s.mean / p00 - 1
                    dr.append([arm, mode, fx(s.mean), fx(100 * s.spread) if s.spread is not None else "-",
                               fx(p00), f"{100 * d:+.2f} %",
                               "DRIFT > 3 %" if abs(d) > 0.03 else "within 3 %",
                               "runs differ > 2 %" if (s.spread or 0) > 0.02 else "runs within 2 %"])
        md_table(w, ["arm", "mode", "01 mean wall s", "spread %", "step 00 wall s", "01 against 00",
                     "drift", "repeat"], dr)

    # D3 and k.
    if all(wall(a, m).n for a in ("P2k2", "P3") for m in r14.MODES):
        out, table, c23, c42, c4 = decide_b(write=False)
        w("## D3 (thread rule) and k: block B")
        w()
        md_table(w, ["mode", "P2k2 (idle, k=2)", "P2k4 (idle, k=4)", "P3 (quiet, k=2)", "P4 (ahead, k=2)"],
                 [[m] + [str(table[m][a]) for a in ("P2k2", "P2k4", "P3", "P4")] for m in r14.MODES])
        md_table(w, ["mode", "P2k2 against P3 (threshold n)", "P2k4 against P2k2 (n)",
                     "P4 against P2k2 (n)", "P4 against P3 (n)"],
                 [[m] + [f"{x[0]} ({100 * x[1]:.2f} %)" if x[1] is not None else x[0]
                         for x in (c23[m], c42[m], c4[m][0], c4[m][1])] for m in r14.MODES])
        w(f"**D3 = ({out['D3']})**: {out['D3_why']}. **k = {out['k']}**: {out['k_why']}. "
          f"P4 beats both in both modes: {'yes (flag for the master)' if out['P4_beats_both_in_both_modes'] else 'no'}.")
        w()
        tl = []
        for m in r14.MODES:
            for a in ("P2k2", "P2k4", "P3", "P4", "P5self", "P5", "P5selfc", "P6", "Pb", "theta1"):
                for r in long_rows(a, m):
                    tl.append([r["row"], r["published"], r["tier_cpu_s"], r["link_cpu_s"], r["facts_ms"],
                               r["lower_wait_p50_ms"], r["link_wait_p50_ms"], r["link_wait_p99_ms"],
                               fx(r["last_published_s"]), r["pauses_behind_link"], r["behind_link_ms"],
                               r["pause_p99_ms"], r["pause_max_ms"], fx(float(r["slab_bytes"]) / 1048576)])
        w("Tier work per row (`lower wait`: queued to the tier job's start; `link wait`: lowered to the "
          "link's start):")
        w()
        md_table(w, ["row", "published", "tier lowering CPU s", "tier link CPU s", "facts ms",
                     "lower wait p50 ms", "link wait p50 ms", "link wait p99 ms", "last publication at s",
                     "pauses behind a link", "their wait ms", "pause p99 ms", "pause max ms",
                     "slab MiB used by tier links"], tl)

    # P7: layout.
    lc = layout_cost()
    peaks = []
    for pid, variant, label in (("01-p7packed", "o0", "P7packed"), ("01-p7fresh", "o0", "P7fresh"),
                                ("01-p7fresh-r2", "o0", "P7fresh r2"), ("01-p7packed-r2", "o0", "P7packed r2"),
                                ("01-p7lazy", "o2", "P7lazy (-O2, untiered)"),
                                ("01-p8off", "o2", "P8off"), ("01-p8s1", "o2", "P8s1"),
                                ("01-p8s1-r2", "o2", "P8s1 r2"), ("01-p8off-r2", "o2", "P8off r2")):
        p = peak_file(pid, variant)
        if os.path.exists(p):
            s = peak_stats(p)
            log = os.path.join(ROOT, "raw", pid, "rows.log")
            load = ""
            if os.path.exists(log):
                first = open(log).readline()
                if " load " in first:
                    load = first.split(" load ")[1].split()[0]
            peaks.append([label, pid, fx(s["geomean"]), s["sum"], f"{s['rss_geomean']:.1f} / {s['rss_max']:.1f}",
                          load, "yes" if s["ok"] else "NO"])
    if peaks:
        w("## Bench jit-core peak rows (26 workloads, `--warmup 1 --runs 5 --processes 3`)")
        w()
        md_table(w, ["row", "id", "geomean of workload medians ms", "sum of medians ms",
                     "peak RSS: geomean / max MiB", "load at start", "all ok"], peaks)
    jrows = read_csv(JSON_CSV)
    if jrows:
        w("## Bench json-long (`json=25000 --warmup 262 --runs 10`, one process)")
        w()
        md_table(w, ["run", "median ms", "range ms", "wall s", "user+sys s", "peak RSS MiB", "load at start",
                     "tier units published (start-up)"],
                 [[r["row"], r["median_ms"], f"{r['min_ms']}-{r['max_ms']}", fx(r["wall_s"]),
                   fx(float(r["user_s"]) + float(r["sys_s"])), fx(float(r["max_rss_kb"]) / 1024, 0),
                   r["load_1m"], f"{r['published']} ({r['startup_tiered']})" if r["published"] else "-"]
                  for r in jrows])
        jd = os.path.join(ROOT, "json")
        pool = []
        for a in ("P7packed", "P7fresh", "P7lazy"):
            ps = [f"{jd}/json-{a}-{i}.out" for i in range(1, 6)]
            if all(os.path.exists(p) for p in ps):
                j = r14.json_pool(ps)
                pool.append([a, j["median"], j["n"], " ".join(str(x) for x in j["run_medians"]),
                             fx(100 * j["spread"])])
        md_table(w, ["arm", "pooled median ms", "iterations", "run medians ms", "spread %"], pool)
    lazy = peak_file("01-p7lazy", "o2")
    if lc:
        w("## D2: the layout cost (P7)")
        w()
        w(f"- jit-core, geomean of per-workload ratios fresh / packed: pairs {lc['jit_pairs'][0]:.4f} and "
          f"{lc['jit_pairs'][1]:.4f}, mean **{lc['jit_ratio']:.4f}** (spread {100 * lc['jit_spread']:.2f} %).")
        w(f"- json-long, pooled medians: fresh {lc['json_fresh']['median']} ms / packed "
          f"{lc['json_packed']['median']} ms = **{lc['json_ratio']:.4f}** (spread {100 * lc['json_spread']:.2f} %).")
        w(f"- layout cost = max of the two - 1 = **{100 * lc['cost']:+.2f} %**; threshold max(2 %, 2 x spread) "
          f"= {100 * lc['threshold']:.2f} %.")
        if c and all(wall("P6", m).n for m in r14.MODES):
            d2, why, _, p6 = decide_d2(write=False)
            md_table(w, ["mode", "P6 (pause:100)", "P5 (fresh)", "P6 against P5 (n)"],
                     [[m, str(wall("P6", m)), str(p5_stat(m, c)),
                       f"{p6[m][0]} ({100 * p6[m][1]:.2f} %)" if p6[m][1] is not None else p6[m][0]]
                      for m in r14.MODES])
            w(f"**D2 = ({d2})**: {why}.")
        w()
    if os.path.exists(lazy):
        w("## Bar 4 (steady state) on P7's rows")
        w()
        b4 = []
        for label, ids in (("P7packed", ("01-p7packed", "01-p7packed-r2")), ("P7fresh", ("01-p7fresh", "01-p7fresh-r2"))):
            rs = [r14.peak_ratio(lazy, peak_file(i, "o0"))[0] for i in ids if os.path.exists(peak_file(i, "o0"))]
            if rs:
                b4.append([label, " / ".join(f"{x:.4f}" for x in rs), f"{sum(rs) / len(rs):.4f}",
                           "PASS" if sum(rs) / len(rs) <= 1.10 else "FAIL"])
        md_table(w, ["arm", "jit-core ratio to lazy -O2 (per run)", "mean", "<= 1.10"], b4)

    # GO per use.
    if c and bars and c.get("D2"):
        w("## GO / NO-GO per use (recorded; no verdict stops the series, U3)")
        w()
        sampler = sampler_cost()
        arm = chosen_b_arm(c) if c["place"] == "fresh" else "P6"
        go = []
        for use, mode, base_arm, key, frac in (("A-opt", "opt", "off-O2", "P2", 0.95), ("A-dev", "dev", "off-O0", "P0", 0.90)):
            s = p5_stat(mode, c) if c["place"] == "fresh" else wall("P6", mode)
            base = wall(base_arm, mode)
            if not s.n or not base.n:
                continue
            bar00 = bars["step00"][mode]["bar1" if use == "A-opt" else "bar2"]
            p00 = bars["step00"][mode][key]
            scaled = bar00 / p00 * base.mean
            cost = sampler["self"] if sampler else None
            adj = s.mean * (1 + max(cost, 0.0)) if cost is not None else None
            ok1 = adj is not None and adj <= scaled and adj <= frac * base.mean
            go.append([use, f"bar {'1' if use == 'A-opt' else '2'}: long wall", fx(s.mean),
                       f"{100 * cost:+.2f} %" if cost is not None else "not measured", fx(adj),
                       f"{scaled:.2f} (00's {bar00} x {base.mean:.2f} / {p00})", f"{frac * base.mean:.2f}",
                       "PASS" if ok1 else ("FAIL" if adj is not None else "not evaluated (P8 missing)")])
            sh, sh0 = wall("best", mode, "short"), wall("off-O0", mode, "short")
            if sh.n and sh0.n:
                go.append([use, "bar 3: short wall <= 1.05 x untiered -O0", fx(sh.mean), "", "",
                           f"{1.05 * sh0.mean:.2f} (own off-O0 short {sh0.mean:.2f})", "",
                           "PASS" if sh.mean <= 1.05 * sh0.mean else "FAIL"])
            rs = long_rows(arm, mode) + (long_rows("P5", mode) if c["place"] == "fresh" else [])
            off0 = long_rows("off-O0", mode)
            if rs and off0:
                rss = max(float(r["max_rss_kb"]) for r in rs) / 1048576
                rss0 = sum(float(r["max_rss_kb"]) for r in off0) / len(off0) / 1048576
                go.append([use, "bar 5: peak RSS <= 12 GiB and <= untiered -O0 + 1 GiB", f"{rss:.2f} GiB", "", "",
                           f"{rss0 + 1:.2f} GiB (own off-O0 {rss0:.2f})", "12 GiB",
                           "PASS" if rss <= 12 and rss <= rss0 + 1 else "FAIL"])
        md_table(w, ["use", "bar", "chosen arm", "sampler cost (P8)", "arm + sampler", "limit 1", "limit 2", "result"], go)
        w("Bar 4 is the table above (the chosen placement's P7 row) with json-long below; bar 6 is the "
          "`check` column of every row and block H.")
        w()
        if lc and os.path.exists(os.path.join(ROOT, "json", "json-P7lazy-5.out")):
            jd = os.path.join(ROOT, "json")
            lz = r14.json_pool([f"{jd}/json-P7lazy-{i}.out" for i in range(1, 6)])
            md_table(w, ["arm", "json-long pooled median ms", "ratio to lazy -O2", "<= 1.05"],
                     [[a, lc[k]["median"], f"{lc[k]['median'] / lz['median']:.4f}",
                       "PASS" if lc[k]["median"] <= 1.05 * lz["median"] else "FAIL"]
                      for a, k in (("P7packed", "json_packed"), ("P7fresh", "json_fresh"))] +
                     [["P7lazy (-O2)", lz["median"], "1", ""]])

    # 4 CPUs.
    if any(r["cpus"] == "0-3" for r in rows):
        w("## 4 CPUs (`taskset -c 0-3`; reported, not a veto)")
        w()
        t = []
        for mode in r14.MODES:
            o0, o2, b = (wall(a, mode, cpus="0-3") for a in ("small-O0", "small-O2", "small-best"))
            if not (o0.n and o2.n and b.n):
                continue
            bar1 = bars["step00"]["opt"]["bar1"] / bars["step00"]["opt"]["P2"] * o2.mean if bars else None
            bar2 = bars["step00"]["dev"]["bar2"] / bars["step00"]["dev"]["P0"] * o0.mean if bars else None
            if mode == "opt":
                verdict = "would pass" if b.mean <= bar1 and b.mean <= 0.95 * o2.mean else "would fail"
                lim = f"bar 1: {bar1:.2f} and {0.95 * o2.mean:.2f}"
            else:
                verdict = "would pass" if b.mean <= bar2 and b.mean <= 0.90 * o0.mean else "would fail"
                lim = f"bar 2: {bar2:.2f} and {0.90 * o0.mean:.2f}"
            t.append([mode, str(o0), str(o2), str(b), lim, verdict + " (before the sampler's cost)"])
        md_table(w, ["mode", "small-O0", "small-O2", "small-best (k = 1)", "limits", "verdict"], t)

    # P8.
    sc = sampler_cost()
    if sc:
        w("## P8: the cost of a 1 ms sampler with no consumer")
        w()
        w(f"- self-build (opt, -O0): P8s1 / P8off = pairs {', '.join(f'{x:.4f}' for x in sc['self_pairs'])}; "
          f"mean ratio - 1 = **{100 * sc['self']:+.2f} %** (spread of the off rows {100 * sc['off_spread']:.2f} %, "
          f"of the sampled rows {100 * sc['on_spread']:.2f} %). Samples per run: {sc['samples']}; overruns: {sc['overruns']}.")
        if sc.get("jit") is not None:
            w(f"- jit-core geomean (lazy -O2): P8s1 / P8off = pairs {', '.join(f'{x:.4f}' for x in sc['jit_pairs'])}; "
              f"mean ratio - 1 = **{100 * sc['jit']:+.2f} %**.")
        w()
    brows = read_csv(BENCH_CSV)
    if brows:
        w("## Block H: correctness on Bench (forced tiering, drain at exit; untimed)")
        w()
        t = []
        for arm in dict.fromkeys(r["arm"] for r in brows):
            rs = [r for r in brows if r["arm"] == arm]
            t.append([arm, len(rs), sum(r["ok"] == "true" for r in rs),
                      sum(int(r["published"] or 0) for r in rs), sum(int(r["abandoned"] or 0) for r in rs),
                      sum(int(r["abandoned_abi"] or 0) for r in rs), rs[0]["env"],
                      "; ".join(f"{r['workload']}: {r['check']}" for r in rs if r["ok"] != "true") or "-"])
        md_table(w, ["arm", "processes", "ok", "tier units published", "abandoned", "of them ABI",
                     "environment", "failures"], t)
    if c:
        w("## The chosen arm")
        w()
        w("```json")
        w(json.dumps(c, indent=2))
        w("```")
    text = "\n".join(lines) + "\n"
    out = args.get("out") or os.path.join(HERE, "results.md")
    extra = os.path.join(ROOT, "results-extra.md")
    if os.path.exists(extra):
        text += "\n" + open(extra).read()
    open(out, "w").write(text)
    print(f"wrote {out} ({len(lines)} lines)")


def sampler_cost():
    off, on = long_rows("P8off", "opt"), long_rows("P8s1", "opt")
    if len(off) < 2 or len(on) < 2:
        return None
    # Interleaved off s1 s1 off: the pairs are (off 1, s1 1) and (off 2, s1 2).
    off.sort(key=lambda r: int(r["rep"]))
    on.sort(key=lambda r: int(r["rep"]))
    pairs = [float(b["wall_s"]) / float(a["wall_s"]) for a, b in zip(off, on)]
    out = {"self_pairs": pairs, "self": sum(pairs) / len(pairs) - 1,
           "off_spread": Stat(float(r["wall_s"]) for r in off).spread,
           "on_spread": Stat(float(r["wall_s"]) for r in on).spread,
           "samples": " / ".join(r["samples"] for r in on), "overruns": " / ".join(r["overruns"] for r in on)}
    ids = (("01-p8off", "01-p8s1"), ("01-p8off-r2", "01-p8s1-r2"))
    if all(os.path.exists(peak_file(i, "o2")) for pair in ids for i in pair):
        jp = [r14.peak_ratio(peak_file(a, "o2"), peak_file(b, "o2"))[0] for a, b in ids]
        out["jit_pairs"], out["jit"] = jp, sum(jp) / len(jp) - 1
    return out


def main():
    if len(sys.argv) < 2 or sys.argv[1] not in ("row", "json", "bench", "decide-b", "decide-d2", "summary"):
        sys.exit(__doc__)
    os.makedirs(ROOT, exist_ok=True)
    args = parse_args(sys.argv[2:])
    {"row": row, "json": json_run, "bench": bench, "decide-b": decide_b, "decide-d2": decide_d2,
     "summary": summary}[sys.argv[1]](args)


if __name__ == "__main__":
    main()
