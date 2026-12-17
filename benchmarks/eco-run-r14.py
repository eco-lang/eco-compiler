#!/usr/bin/env python3
"""eco-run-r14.py: hot re-lowering (tiering) of eco-run's lazy units, measured
(plans/eco-run-jit-14-tiering-and-speculation.md, rules R-14A-dev and R-14A-opt).

usage:
  eco-run-r14.py collect --hist=DIR [--eco-run=PATH] [--tmp-root=DIR] [--force] <label>
  eco-run-r14.py rules --hist=DIR --run=<run id> --peak-dev=<peak run id>

`collect` records one session: the compiler (build/compiler/build-kernel/bin/eco-compiler-boot.mlir,
and dev mode's MLIR made at the start) run by eco-run with the unit log (ECO_RUN_UNIT_LOG), at -O0
and -O2, on two probes: P_short (the compiler makes examples/system's Hello) and P_long (the
compiler makes itself). The P_long runs are each run twice, once plain and once under
`perf record -e cpu-clock`, whose samples of the mutator thread are attributed to units by the unit
log's code table. Twelve runs, each once, one at a time. Speculation stays at eco-run's default.
Every run passes --no-cache. Records go to <hist>/r14/<machine>/<run id>/; the machine name is read
from <hist>/machine-name.

`rules` replays each -O0 P_long run under the tiering model (plan 14, Design 4) and prints the
verdicts of R-14A-dev and R-14A-opt (`=> GO`, `=> NO-GO`, `=> not evaluated (<reason>)`). Rule (a1)
reads a peak session of the eco-run benchmark history (engines eco-run-dev-O0 and eco-run-dev-O2,
<hist>/peak/<machine>/<peak id>.csv). Exits 1 if a rule is not evaluated because a run failed.

Linux x86-64 glibc only: perf through `sudo -n`, setpriv, /usr/bin/time. Standard library only;
run with `python3 -I`.
"""
import bisect
import csv
import fcntl
import gzip
import hashlib
import heapq
import io
import json
import math
import os
import re
import shutil
import subprocess
import sys
import time
from collections import deque
from dataclasses import dataclass, field, replace

WORK = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BK = os.path.join(WORK, "build", "compiler", "build-kernel")
ECO = os.path.join(BK, "bin", "eco")
OPT_MLIR = os.path.join(BK, "bin", "eco-compiler-boot.mlir")
DEFAULT_ECO_RUN = os.path.join(WORK, "build", "runtime", "src", "codegen", "eco-run")
LLVM_CONFIG = "/opt/llvm-mlir/bin/llvm-config"
SPEC_HEADER = os.path.join(WORK, "runtime", "src", "jit", "EcoSpeculation.h")
LOCK_NAME = ".session.lock"
GIB = 1024 ** 3
# Settings of what is compiled, how, the heap and the JIT (01's harness refused the same list). Every
# run starts from `env -i` anyway; the refusal keeps a session from believing it measured them.
LEAK = re.compile(r"ECO_(MONO|OPT|SPLIT|PARALLEL|INLINE|REPORT|VALIDATE|TLS|LOWERING|HEAP|GC|NURSERY|"
                  r"TENURE|REACH|ALLOC|GCFREE|CAP|RUN_|RUNNER|JIT_)")

MODES = ("dev", "opt")
LEVELS = (0, 2)
HOST, ENGINE = -1, -2

# Probes (Design 2).
SHORT_ARGS = ["make", "src/Hello.elm", "--optimize",
              "--local-package", "eco/system=" + os.path.join(WORK, "system-kernel"),
              "--local-package", "eco/experimental=" + os.path.join(WORK, "experimental-kernel")]


def long_args(tag, out):
    # eco/system is named explicitly: under eco-run the compiler's System.applicationPath is the
    # eco-run binary (master ruling M6), so its look-up of the bundled eco/system beside the
    # executable fails, while the native eco finds it there.
    return ["make", "--optimize", "--kernel-package", "eco/compiler",
            "--local-package", "eco/kernel=" + os.path.join(WORK, "eco-kernel"),
            "--local-package", "eco/system=" + os.path.join(WORK, "system-kernel"),
            "--builddir=r14-" + tag, "--output=" + out,
            os.path.join(WORK, "compiler", "src", "Terminal", "Main.elm")]


def run_tags():
    """The twelve runs in recording order (step 1 item 4)."""
    tags = [f"{m}-O{l}-short" for m in MODES for l in LEVELS]
    for m in MODES:
        for l in LEVELS:
            tags += [f"{m}-O{l}-long", f"{m}-O{l}-long-perf"]
    return tags


def parse_tag(tag):
    mode, lvl, probe = tag.split("-")[:3]
    return mode, int(lvl[1:]), probe, tag.endswith("-perf")


class NotEvaluated(Exception):
    pass


# ---------------------------------------------------------------------------------------------
# Unit log readers (plan 05 Design 18, with 06's extensions; plan 14 step 2)

def _open(path):
    """A unit-log file, plain or gzipped by `collect`."""
    if os.path.exists(path):
        return open(path, newline="")
    if os.path.exists(path + ".gz"):
        return io.TextIOWrapper(gzip.open(path + ".gz"), newline="")
    raise FileNotFoundError(path)


def _first_line_keys(line, what):
    """The key=value pairs of a `# eco-run unit <what> v1 ...` first line; ValueError otherwise."""
    words = line.split()
    if len(words) < 5 or words[0] != "#" or words[1:3] != ["eco-run", "unit"] or words[4] != "v1":
        raise ValueError(f"{what}: first line does not name version v1: {line.strip()!r}")
    return dict(w.split("=", 1) for w in words[5:] if "=" in w)


def _num(s):
    return None if s is None or s == "" else float(s)


KEPT_TRIGGERS = ("main", "start", "eager")
TIME_COLUMNS = ("request_s", "start_s", "lowered_s", "published_s", "released_s")


@dataclass
class UnitLog:
    functions: dict          # function index -> (name, unit)
    plan: dict               # unit -> (ops, members, refs)
    events: list             # kept rows (main, start, eager, call:*), times as floats or None
    header: dict             # key=value pairs of events.csv's first line
    plan_header: dict
    skipped: dict = field(default_factory=dict)   # trigger -> rows skipped
    spec_rows: dict = field(default_factory=dict)  # `spec` value of the skipped `spec` rows -> count
    spec_last_lowered: float = None                # largest lowered_s of the `spec` rows


def read_unit_log(prefix):
    """Reads `<prefix>.{functions,plan,events}.csv` (the code table is read by code_table). Columns
    are read by header name, so appended columns are carried and ignored; extra key=value pairs on a
    first line are kept; events rows with a trigger other than main, start, eager or call:* are
    skipped and counted. objects.csv and any later file are never opened."""
    functions = {}
    with _open(prefix + ".functions.csv") as f:
        for r in csv.DictReader(f):
            functions[int(r["index"])] = (r["name"], int(r["unit"]))
    with _open(prefix + ".plan.csv") as f:
        plan_header = _first_line_keys(f.readline(), "plan.csv")
        plan = {}
        for r in csv.DictReader(f):
            members = [int(x) for x in r["members"].split()]
            refs = [int(x) for x in (r.get("refs") or "").split()]
            plan[int(r["unit"])] = (int(r["ops"]), members, refs)
    log = UnitLog(functions, plan, [], {}, plan_header)
    with _open(prefix + ".events.csv") as f:
        log.header = _first_line_keys(f.readline(), "events.csv")
        for r in csv.DictReader(f):
            trig = r["trigger"]
            if trig in KEPT_TRIGGERS or trig.startswith("call:"):
                row = dict(r)
                for c in TIME_COLUMNS:
                    row[c] = _num(r.get(c))
                row["unit"] = int(r["unit"])
                row["object_bytes"] = int(r["object_bytes"]) if r.get("object_bytes") else 0
                log.events.append(row)
                continue
            log.skipped[trig] = log.skipped.get(trig, 0) + 1
            if trig == "spec":
                v = r.get("spec") or ""
                log.spec_rows[v] = log.spec_rows.get(v, 0) + 1
                lw = _num(r.get("lowered_s"))
                if lw is not None and (log.spec_last_lowered is None or lw > log.spec_last_lowered):
                    log.spec_last_lowered = lw
    return log


def main_row(log):
    for e in log.events:
        if e["trigger"] == "main":
            return e
    return None


def call_rows(log):
    return [e for e in log.events if e["trigger"].startswith("call:")]


def unit_costs(events):
    """L (lowering) and K (link and publish) seconds per unit from the call:* rows (Design 4): for a
    unit lowered on demand the link follows the lowering, for a held one it follows the call."""
    L, K = {}, {}
    for e in events:
        if not e["trigger"].startswith("call:"):
            continue
        u = e["unit"]
        if None in (e["start_s"], e["lowered_s"], e["published_s"], e["request_s"]):
            continue
        L[u] = e["lowered_s"] - e["start_s"]
        K[u] = e["published_s"] - max(e["lowered_s"], e["request_s"])
    return L, K


class CodeTable:
    """Address -> unit from `<prefix>.code.csv`: a body of function i belongs to i's unit, the stub
    object's code part (function -2) to ENGINE, anything else to HOST."""

    def __init__(self, prefix, functions):
        rows = []
        with _open(prefix + ".code.csv") as f:
            for r in csv.DictReader(f):
                fn, start, size = int(r["function"]), int(r["start"], 16), int(r["size"])
                if size <= 0:
                    continue
                unit = ENGINE if fn == -2 else functions[fn][1]
                rows.append((start, start + size, unit))
        rows.sort()
        self.starts = [r[0] for r in rows]
        self.entries = [(r[1], r[2]) for r in rows]

    def attribute(self, ip):
        i = bisect.bisect_right(self.starts, ip) - 1
        if i >= 0 and ip < self.entries[i][0]:
            return self.entries[i][1]
        return HOST


def code_table(prefix, functions):
    return CodeTable(prefix, functions)


# ---------------------------------------------------------------------------------------------
# Model A (Design 4)

def clamp(x, lo, hi):
    return max(lo, min(hi, x))


@dataclass(frozen=True)
class Sample:
    t: float    # seconds since the guest's main, mutator thread only
    unit: int   # unit id, or HOST / ENGINE
    d: float    # the sample's period in seconds


@dataclass(frozen=True)
class Pause:
    t: float    # request time, seconds since the guest's main
    dur: float  # released - request


@dataclass(frozen=True)
class TierParams:
    theta: float = 0.010   # s of tier-0 CPU in one unit before it is queued
    k: int = 2             # background threads
    lmax: float = 0.25     # s: units whose -O2 lowering takes longer are never re-lowered
    min_samples: int = 20
    hold: float = 0.0      # no tier job starts before this time after main (Design 3's variant)


def simulate_tiering(samples, pauses, residual, counts2, time2, L2, K2, excluded, p):
    """Model A. samples/pauses: the tier-0 run; counts2/time2: per-unit samples and seconds of
    the plain run at the higher level; L2/K2: per-unit lowering and link+publish seconds at
    that level; excluded: units never re-lowered."""
    counts0, time0 = {}, {}
    for s in samples:
        if s.unit >= 0:
            counts0[s.unit] = counts0.get(s.unit, 0) + 1
            time0[s.unit] = time0.get(s.unit, 0.0) + s.d
    elm0, elm2 = sum(time0.values()), sum(time2.values())
    r_all = clamp(elm2 / elm0, 0.1, 1.0) if elm0 > 0 and elm2 > 0 else 1.0

    def ratio(u):
        if counts0.get(u, 0) >= p.min_samples and counts2.get(u, 0) >= p.min_samples:
            return clamp(time2[u] / time0[u], 0.1, 1.0)
        return r_all

    def eligible(u):
        return u not in excluded and u in L2 and u in K2 and L2[u] <= p.lmax

    free = [p.hold] * p.k
    queue = deque()          # (unit, enqueue time)
    running = []             # heap of (finish, unit)
    up = {}                  # unit -> virtual time its tier-1 code is published
    cum, queued = {}, set()
    bg_cpu = 0.0

    def advance(v):
        nonlocal bg_cpu
        while True:
            nc = running[0][0] if running else None
            ns = None
            if queue:
                i = min(range(p.k), key=lambda j: free[j])
                ns = max(free[i], queue[0][1])
            if nc is not None and nc <= v and (ns is None or nc <= ns):
                f, u = heapq.heappop(running)
                up[u] = f
            elif ns is not None and ns <= v:
                u, _ = queue.popleft()
                f = ns + L2[u] + K2[u]
                free[i] = f
                bg_cpu += L2[u] + K2[u]
                heapq.heappush(running, (f, u))
            else:
                return

    stream = [(q.t, 0, q) for q in pauses] + [(s.t, 1, s) for s in samples]
    stream.sort(key=lambda x: (x[0], x[1]))
    v, late = 0.0, 0.0
    for _, kind, x in stream:
        advance(v)
        if kind == 0:
            v += x.dur
            continue
        u = x.unit
        if u >= 0 and u in up and up[u] <= v:
            v += x.d * ratio(u)
            late += x.d
        else:
            v += x.d
        if u >= 0:
            cum[u] = cum.get(u, 0.0) + x.d
            if u not in queued and cum[u] >= p.theta and eligible(u):
                queued.add(u)
                queue.append((u, v))
    advance(v)
    return {"t_pred": v + residual, "switched": len(up), "bg_cpu": bg_cpu,
            "late_share": late / elm0 if elm0 > 0 else 0.0, "switched_units": set(up)}


# ---------------------------------------------------------------------------------------------
# Session records

RUN_FIELDS = ["tag", "mode", "level", "probe", "perf", "rc", "ok", "check", "start_mono", "end_mono",
              "wall_s", "exit_s", "max_rss_kb", "load_1m", "out_sha256", "main_s", "mutator_tid",
              "speculate", "spec_threads", "plan_hash", "units_called", "skipped", "samples_total",
              "samples_kept", "lost"]


def machine_name(hist):
    p = os.path.join(hist, "machine-name")
    if not os.path.exists(p):
        sys.exit(f"eco-run-r14: {p} does not exist (one line: this machine's name)")
    return open(p).read().strip()


def sha256(path, n=16):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()[:n]


TREE_DIRS = ("compiler/src", "compiler/scripts", "runtime/src", "elm-kernel", "eco-kernel",
             "system-kernel", "experimental-kernel", "examples/benchmarks/src", "examples/system/src")
TREE_PRUNE = {"eco-stuff", "elm-stuff", "node_modules", "build"}


def tree_hash():
    """The sources that decide what is measured, as 01's tree-hash.sh hashed them (git does not run
    in the container): every file under TREE_DIRS, build output and caches pruned, hashed one by one
    in byte order of the path, then the list of `<sha256>  <path>` lines hashed again."""
    paths = []
    for top in TREE_DIRS:
        for root, dirs, files in os.walk(os.path.join(WORK, top)):
            dirs[:] = [x for x in dirs if x not in TREE_PRUNE]
            paths += [os.path.relpath(os.path.join(root, f), WORK) for f in files]
    lines = "".join(f"{sha256(os.path.join(WORK, p), 64)}  {p}\n" for p in sorted(paths, key=os.fsencode))
    return hashlib.sha256(lines.encode()).hexdigest()[:16]


def linker_of(eco_run, mlir, cwd):
    """The JIT linker eco-run uses (its --verbose line `eco-run: JIT linker: <name>`), from one untimed
    run of a small program."""
    p = subprocess.run(["env", "-i"] + base_env() + [eco_run, "--verbose", "--no-cache", mlir],
                       cwd=cwd, capture_output=True, text=True)
    for line in p.stderr.splitlines():
        if line.startswith("eco-run: JIT linker:"):
            return line.split(":", 2)[2].strip()
    return "unknown"


def load_1m():
    return float(open("/proc/loadavg").read().split()[0])


def time_file(path):
    """(elapsed seconds, maximum RSS in kB) from a `/usr/bin/time -v` output file."""
    el, rss = None, None
    if os.path.exists(path):
        for line in open(path):
            line = line.strip()
            if line.startswith("Elapsed (wall clock) time"):
                parts = [float(x) for x in line.rsplit(" ", 1)[1].split(":")]
                el = 0.0
                for x in parts:
                    el = el * 60 + x
            elif line.startswith("Maximum resident set size (kbytes):"):
                rss = int(line.rsplit(" ", 1)[1])
    return el, rss


def touch_registries():
    """The front end asks the package server for registry news when registry.dat is older than
    thirty minutes (compiler/src/Builder/Deps/Registry.elm, `update`); touching it keeps every run
    off the network, as benchmarks/fe-loop-run.sh does."""
    home = os.path.join(os.environ["HOME"], ".eco")
    if os.path.isdir(home):
        for ver in os.listdir(home):
            p = os.path.join(home, ver, "packages", "registry.dat")
            if os.path.exists(p):
                os.utime(p)


def clean_builddirs(prefix):
    stuff = os.path.join(BK, "eco-stuff")
    if os.path.isdir(stuff):
        for ver in os.listdir(stuff):
            d = os.path.join(stuff, ver)
            if os.path.isdir(d):
                for name in os.listdir(d):
                    if name.startswith(prefix):
                        shutil.rmtree(os.path.join(d, name), ignore_errors=True)


def base_env():
    return ["HOME=" + os.environ["HOME"], "PATH=/usr/bin:/bin", "LANG=C.UTF-8"]


def run_one(sess, tag, mlir, level, argv, cwd, perf=False):
    d = sess["dir"]
    env = base_env() + [f"ECO_RUN_UNIT_LOG={d}/{tag}"]
    cmd = [sess["eco_run"], "--no-cache", f"-O{level}", "--program-name=eco"]
    cmd += [mlir, "--"] + argv
    cmd = ["/usr/bin/time", "-v", "-o", f"{d}/{tag}.time"] + cmd
    if perf:
        cmd = ["sudo", "-n", "perf", "record", "-q", "-e", "cpu-clock", "-F", "997",
               "-k", "CLOCK_MONOTONIC", "-o", f"{sess['tmp']}/{tag}.perf.data", "--",
               "setpriv", f"--reuid={os.getuid()}", f"--regid={os.getgid()}",
               "--init-groups", "--", "env", "-i"] + env + cmd
    else:
        cmd = ["env", "-i"] + env + cmd
    t0 = time.clock_gettime(time.CLOCK_MONOTONIC)
    with open(f"{d}/{tag}.out", "wb") as o, open(f"{d}/{tag}.err", "wb") as e:
        rc = subprocess.run(cmd, cwd=cwd, stdout=o, stderr=e).returncode
    t1 = time.clock_gettime(time.CLOCK_MONOTONIC)
    return {"tag": tag, "rc": rc, "start_mono": t0, "end_mono": t1, "wall_s": t1 - t0}


def reduce_perf(sess, tag, rec, log, table):
    """Step 2 item 3: the mutator's samples after main, attributed to units, written as
    <tag>.samples.csv.gz (t_s,unit,d_s)."""
    d, tmp = sess["dir"], sess["tmp"]
    data = f"{tmp}/{tag}.perf.data"
    subprocess.run(["sudo", "-n", "chown", f"{os.getuid()}:{os.getgid()}", data], check=True)
    with open(f"{d}/{tag}.perfstats.txt", "w") as f:
        subprocess.run(["perf", "report", "-i", data, "--stats"], stdout=f,
                       stderr=subprocess.STDOUT, check=True)
    lost = 0
    total = 0
    for line in open(f"{d}/{tag}.perfstats.txt"):
        s = line.strip()
        if s.startswith("LOST") and ":" in s:
            lost += int(s.split(":", 1)[1].split()[0])
        if s.startswith("SAMPLE events:"):
            total = max(total, int(s.split(":", 1)[1].split()[0]))
    mrow = main_row(log)
    tid = int(mrow["requester_tid"])
    main_abs = int(log.header["epoch_monotonic_ns"]) / 1e9 + mrow["request_s"]
    kept = 0
    classes = {"unit": 0.0, "host": 0.0, "engine": 0.0}
    proc = subprocess.Popen(["perf", "script", "-i", data, "-F", "tid,time,period,ip", "--ns"],
                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    with gzip.open(f"{d}/{tag}.samples.csv.gz", "wt") as out:
        out.write("t_s,unit,d_s\n")
        for line in proc.stdout:
            parts = line.split()
            if len(parts) != 4 or not parts[1].endswith(":"):
                raise ValueError(f"perf script line not understood: {line!r}")
            if int(parts[0]) != tid:
                continue
            t = float(parts[1][:-1])
            if t < main_abs:
                continue
            per = int(parts[2]) / 1e9
            u = table.attribute(int(parts[3], 16))
            out.write(f"{t - main_abs:.6f},{u},{per:.9f}\n")
            kept += 1
            classes["unit" if u >= 0 else "engine" if u == ENGINE else "host"] += per
    if proc.wait() != 0:
        raise RuntimeError(f"perf script failed on {data}")
    os.remove(data)
    rec.update(samples_total=total, samples_kept=kept, lost=lost)
    tot = sum(classes.values()) or 1.0
    print(f"   {tag}: {kept} mutator samples after main; shares unit {classes['unit'] / tot:.3f}, "
          f"host {classes['host'] / tot:.3f}, engine {classes['engine'] / tot:.3f}; lost {lost}",
          flush=True)


def log_summary(rec, log):
    mrow = main_row(log)
    rec["main_s"] = mrow["request_s"] if mrow else ""
    rec["mutator_tid"] = mrow["requester_tid"] if mrow else ""
    rec["speculate"] = log.header.get("speculate", "off")
    rec["spec_threads"] = log.header.get("spec_threads", "0")
    rec["plan_hash"] = log.header.get("plan_hash", "")
    rec["units_called"] = len(call_rows(log))
    rec["skipped"] = " ".join(f"{k}={v}" for k, v in sorted(log.skipped.items()))


def collect(args):
    leak = sorted(k for k in os.environ if LEAK.match(k))
    if leak:
        sys.exit(f"eco-run-r14: unset these first, the session measures the defaults: {' '.join(leak)}")
    if not (os.path.exists(ECO) and os.path.exists(OPT_MLIR)):
        print("eco-run-r14: no bootstrap (build/compiler/build-kernel/bin/eco and "
              "eco-compiler-boot.mlir are needed)", file=sys.stderr)
        sys.exit(1)
    hist = os.path.abspath(args["hist"])
    machine = machine_name(hist)
    eco_run = os.path.abspath(args.get("eco-run") or DEFAULT_ECO_RUN)
    if not os.access(eco_run, os.X_OK):
        sys.exit(f"eco-run-r14: {eco_run} is not an executable")
    for cmd in (["sudo", "-n", "true"], ["sudo", "-n", "perf", "--version"]):
        if subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
            sys.exit(f"eco-run-r14: `{' '.join(cmd)}` failed (perf needs sudo without a password)")
    for p in ("/usr/bin/setpriv", "/usr/bin/time"):
        if not os.path.exists(p):
            sys.exit(f"eco-run-r14: {p} is missing")
    load = load_1m()
    if load > 1.0 and not args.get("force"):
        print(f"eco-run-r14: 1-minute load is {load}; wait for an idle machine, or pass --force",
              file=sys.stderr)
        sys.exit(1)
    os.makedirs(hist, exist_ok=True)
    lockf = open(os.path.join(hist, LOCK_NAME), "w")
    try:
        fcntl.flock(lockf, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        print("eco-run-r14: another session of this history is running", file=sys.stderr)
        sys.exit(1)
    label = "".join(c if c.isalnum() or c in ".-" else "-" for c in args["label"])
    run_id = time.strftime("%Y%m%d-%H%M%S") + "-" + label
    d = os.path.join(hist, "r14", machine, run_id)
    os.makedirs(d)
    tmp = os.path.join(os.path.abspath(args.get("tmp-root") or "/tmp"), "eco-r14." + run_id)
    os.makedirs(tmp)
    sess = {"dir": d, "tmp": tmp, "eco_run": eco_run}
    spec_line = next((f"{SPEC_HEADER}:{i + 1}: {l.strip()}" for i, l in enumerate(open(SPEC_HEADER))
                      if "kDefaultSpeculatePolicy =" in l), "")
    tree = tree_hash()
    info = {
        "run_id": run_id, "machine": machine, "tree_hash": tree, "eco_run": eco_run,
        "eco_run_sha256": sha256(eco_run, 64),
        "eco_compiler_boot_mlir_sha256": sha256(OPT_MLIR, 64),
        "llvm_assertions": subprocess.run([LLVM_CONFIG, "--assertion-mode"], capture_output=True,
                                          text=True).stdout.strip(),
        "eco_run_version": subprocess.run([eco_run, "--version"], capture_output=True,
                                          text=True).stdout.strip().replace("\n", "; "),
        "linker": "",
        "nproc": os.cpu_count(),
        "mem_total_kb": next(int(l.split()[1]) for l in open("/proc/meminfo")
                             if l.startswith("MemTotal:")),
        "speculate_default": spec_line, "load_1m_start": load, "cache": "--no-cache",
        "started": time.strftime("%Y-%m-%dT%H:%M:%S"),
    }
    json.dump(info, open(os.path.join(d, "session.json"), "w"), indent=2)
    print(f"== {run_id} (load {load})", flush=True)

    # Dev mode's MLIR of the compiler (Design 2), untimed.
    dev_mlir = os.path.join(tmp, "eco-dev.mlir")
    clean_builddirs("r14-")
    touch_registries()
    with open(os.path.join(d, "devmlir.log"), "wb") as lg:
        rc = subprocess.run(["env", "-i"] + base_env() +
                            [ECO, "make", "--builddir=r14-devmlir", "--kernel-package", "eco/compiler",
                             "--local-package", "eco/kernel=" + os.path.join(WORK, "eco-kernel"),
                             "--output=" + dev_mlir,
                             os.path.join(WORK, "compiler", "src", "Terminal", "Main.elm")],
                            cwd=BK, stdout=lg, stderr=subprocess.STDOUT).returncode
    clean_builddirs("r14-")
    if rc != 0 or not os.path.exists(dev_mlir):
        sys.exit(f"eco-run-r14: making dev mode's MLIR failed (rc {rc}); see {d}/devmlir.log")
    info["eco_dev_mlir_sha256"] = sha256(dev_mlir, 64)
    json.dump(info, open(os.path.join(d, "session.json"), "w"), indent=2)
    mlirs = {"dev": dev_mlir, "opt": OPT_MLIR}

    runs_csv = os.path.join(d, "runs.csv")
    with open(runs_csv, "w", newline="") as f:
        csv.DictWriter(f, fieldnames=RUN_FIELDS, lineterminator="\n").writeheader()
    ok_runs = 0
    for tag in run_tags():
        mode, level, probe, perf = parse_tag(tag)
        if probe == "short":
            cwd = os.path.join(tmp, "probe-" + tag)
            os.makedirs(cwd)
            shutil.copy(os.path.join(WORK, "examples", "system", "elm.json"), cwd)
            shutil.copytree(os.path.join(WORK, "examples", "system", "src"), os.path.join(cwd, "src"))
            out = os.path.join(tmp, f"hello-{tag}.mlir")
            argv = SHORT_ARGS + ["--output=" + out]
        else:
            cwd = BK
            out = os.path.join(tmp, f"self-{tag}.mlir")
            clean_builddirs("r14-" + tag)
            argv = long_args(tag, out)
        touch_registries()
        lo = load_1m()
        print(f"-- {tag} (load {lo})", flush=True)
        rec = run_one(sess, tag, mlirs[mode], level, argv, cwd, perf)
        if probe == "long":
            clean_builddirs("r14-" + tag)
        exit_s, rss = time_file(f"{d}/{tag}.time")
        rec.update(mode=mode, level=level, probe=probe, perf=int(perf), exit_s=exit_s,
                   max_rss_kb=rss, load_1m=lo)
        good = rec["rc"] == 0 and os.path.exists(out) and os.path.getsize(out) > 0
        rec["check"] = "ok" if good else ("status " + str(rec["rc"]) if rec["rc"] else "no output")
        rec["out_sha256"] = sha256(out) if good else ""
        try:
            log = read_unit_log(f"{d}/{tag}")
            log_summary(rec, log)
            if perf and good:
                reduce_perf(sess, tag, rec, log, code_table(f"{d}/{tag}", log.functions))
        except (OSError, ValueError, KeyError, TypeError, RuntimeError,
                subprocess.CalledProcessError) as err:
            print(f"   {tag}: unit log or perf data unusable: {err}", flush=True)
            good = False
            rec["check"] = "unit log or perf data unusable"
        rec["ok"] = "true" if good else "false"
        ok_runs += good
        print(f"   {tag}: rc {rec['rc']}, {rec['check']}, exit {exit_s} s, main "
              f"{rec.get('main_s')} s, max RSS {rss} kB", flush=True)
        with open(runs_csv, "a", newline="") as f:
            csv.DictWriter(f, fieldnames=RUN_FIELDS, lineterminator="\n",
                           extrasaction="ignore").writerow(rec)
        if not info["linker"] and probe == "short" and good:
            info["linker"] = linker_of(eco_run, out, cwd)
            json.dump(info, open(os.path.join(d, "session.json"), "w"), indent=2)
        if os.path.exists(out):
            os.remove(out)
        if probe == "short":
            shutil.rmtree(cwd, ignore_errors=True)

    clean_builddirs("r14-")
    shutil.rmtree(tmp, ignore_errors=True)
    for name in sorted(os.listdir(d)):
        if any(name.endswith(f".{k}.csv") for k in ("functions", "plan", "events", "code", "objects")):
            p = os.path.join(d, name)
            with open(p, "rb") as src, gzip.open(p + ".gz", "wb") as dst:
                shutil.copyfileobj(src, dst)
            os.remove(p)
    index = os.path.join(hist, "r14", machine, "runs.csv")
    new = not os.path.exists(index)
    with open(index, "a", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        if new:
            w.writerow(["run_id", "tree_hash", "eco_run_sha256", "assertion_mode", "linker", "ok_runs"])
        w.writerow([run_id, tree, info["eco_run_sha256"][:16], info["llvm_assertions"],
                    info["linker"], ok_runs])
    print(f"== recorded {run_id}: {ok_runs} of {len(run_tags())} runs ok", flush=True)


# ---------------------------------------------------------------------------------------------
# Rules (Design 6, 7)

@dataclass
class Session:
    hist: str
    machine: str
    run_id: str
    dir: str
    info: dict
    runs: dict          # tag -> record (strings as in runs.csv)
    _logs: dict = field(default_factory=dict)
    _samples: dict = field(default_factory=dict)

    def log(self, tag):
        if tag not in self._logs:
            self._logs[tag] = read_unit_log(os.path.join(self.dir, tag))
        return self._logs[tag]

    def samples(self, tag):
        if tag not in self._samples:
            out = []
            with gzip.open(os.path.join(self.dir, tag + ".samples.csv.gz"), "rt") as f:
                for r in csv.DictReader(f):
                    out.append(Sample(float(r["t_s"]), int(r["unit"]), float(r["d_s"])))
            self._samples[tag] = out
        return self._samples[tag]

    def f(self, tag, key):
        return float(self.runs[tag][key])


def load_session(hist, run_id):
    machine = machine_name(hist)
    d = os.path.join(hist, "r14", machine, run_id)
    if not os.path.isdir(d):
        sys.exit(f"eco-run-r14: no session {d}")
    info = json.load(open(os.path.join(d, "session.json")))
    runs = {r["tag"]: r for r in csv.DictReader(open(os.path.join(d, "runs.csv")))}
    return Session(hist, machine, run_id, d, info, runs)


class RunFailed(NotEvaluated):
    pass


def need_runs(sess, tags):
    for t in tags:
        r = sess.runs.get(t)
        if r is None or r["ok"] != "true" or r["rc"] != "0":
            raise RunFailed(f"run {t} missing or failed")


def check_common(sess, mode):
    """Design 7's checks that do not depend on the rule's arithmetic."""
    longs = [t for t in run_tags() if "-long" in t and sess.runs.get(t, {}).get("ok") == "true"]
    shas = {sess.runs[t]["out_sha256"] for t in longs}
    if len(shas) > 1:
        ref = sess.runs[longs[0]]["out_sha256"]
        bad = next(t for t in longs if sess.runs[t]["out_sha256"] != ref)
        raise NotEvaluated(f"P_long output differs ({bad})")
    hashes = {}
    for t in run_tags():
        if t.startswith(mode + "-") and t in sess.runs and sess.runs[t]["ok"] == "true":
            lg = sess.log(t)
            hashes.setdefault(lg.header.get("plan_hash"), t)
    if len(hashes) > 1:
        raise NotEvaluated(f"unit plan differs between runs of {mode}")
    spec = None
    for t in run_tags():
        if t not in sess.runs or sess.runs[t]["ok"] != "true":
            continue
        lg = sess.log(t)
        s = (lg.header.get("speculate", "off"), lg.header.get("spec_threads", "0"))
        if spec is None:
            spec = s
        elif s != spec:
            raise NotEvaluated(f"speculation differs between runs ({t})")
    for t in run_tags():
        if t.startswith(mode + "-") and t in sess.runs and sess.runs[t]["ok"] == "true":
            m = main_row(sess.log(t))
            if m is None or not m.get("requester_tid"):
                raise NotEvaluated(f"unit log incomplete ({t})")
    for lvl in LEVELS:
        t = f"{mode}-O{lvl}-long-perf"
        r = sess.runs[t]
        if int(r["lost"] or 0) > 0 or int(r["samples_kept"] or 0) < 1000:
            raise NotEvaluated(f"perf data unusable ({t})")
        ratio = sess.f(t, "exit_s") / sess.f(f"{mode}-O{lvl}-long", "exit_s")
        if ratio > 1.10:
            raise NotEvaluated(f"perf perturbed {t} ({ratio:.3f})")


def geomean(xs):
    xs = list(xs)
    return math.exp(sum(math.log(x) for x in xs) / len(xs)) if xs else None


def peak_geomean(hist, machine, peak_id):
    """Rule (a1): the jit-core geomean of eco-run-dev-O0 / eco-run-dev-O2 median_ms over the
    workloads ok in both engines; the only place that knows the peak history's layout
    (peak/<machine>/<run id>.csv, columns engine, name, ok, median_ms, llvm_assertions)."""
    p = os.path.join(hist, "peak", machine, peak_id + ".csv")
    if not os.path.exists(p):
        raise NotEvaluated("no peak session")
    rows = {}
    modes = set()
    for r in csv.DictReader(open(p)):
        rows.setdefault(r["engine"], {})[r["name"]] = r
        modes.add(r.get("llvm_assertions", ""))
    a, b = rows.get("eco-run-dev-O0"), rows.get("eco-run-dev-O2")
    if not a or not b:
        raise NotEvaluated("no peak session")
    oka = {n for n, r in a.items() if r["ok"] == "true"}
    okb = {n for n, r in b.items() if r["ok"] == "true"}
    if oka != okb or set(a) != set(b):
        raise NotEvaluated("ok sets differ")
    g = geomean(float(a[n]["median_ms"]) / float(b[n]["median_ms"]) for n in sorted(oka))
    return g, len(oka), modes


def unit_time(samples):
    t = {}
    n = {}
    for s in samples:
        if s.unit >= 0:
            t[s.unit] = t.get(s.unit, 0.0) + s.d
            n[s.unit] = n.get(s.unit, 0) + 1
    return t, n


def init_globals_unit(log):
    return {u for (name, u) in log.functions.values() if name == "__eco_init_globals"}


def tiering_inputs(sess, mode):
    """Model A's arguments for one mode (Design 4) and the numbers around them."""
    t0, t2 = f"{mode}-O0-long-perf", f"{mode}-O2-long-perf"
    log0, log2 = sess.log(t0), sess.log(t2)
    m0 = main_row(log0)["request_s"]
    samples = sess.samples(t0)
    pauses = [Pause(e["request_s"] - m0, e["released_s"] - e["request_s"]) for e in call_rows(log0)]
    after_main = sess.f(t0, "exit_s") - m0
    residual = after_main - sum(s.d for s in samples) - sum(p.dur for p in pauses)
    time2, counts2 = unit_time(sess.samples(t2))
    L2, K2 = unit_costs(log2.events)
    called0 = {e["unit"] for e in call_rows(log0)}
    called2 = {e["unit"] for e in call_rows(log2)}
    obj2 = {e["unit"]: e["object_bytes"] for e in call_rows(log2)}
    m2 = main_row(log2)["request_s"]
    holds = {
        "O2": (log2.spec_last_lowered - m2) if log2.spec_last_lowered is not None else 0.0,
        "O0": (log0.spec_last_lowered - m0) if log0.spec_last_lowered is not None else 0.0,
    }
    return {
        "samples": samples, "pauses": pauses, "residual": residual, "counts2": counts2,
        "time2": time2, "L2": L2, "K2": K2, "excluded": init_globals_unit(log0),
        "main0": m0, "after_main": after_main, "P0": sess.f(t0, "exit_s"),
        "called0_not2": len(called0 - called2), "obj2": obj2, "holds": holds,
    }


def model(sess, mode, inp, p):
    r = simulate_tiering(inp["samples"], inp["pauses"], inp["residual"], inp["counts2"],
                         inp["time2"], inp["L2"], inp["K2"], inp["excluded"], p)
    rss0 = sess.f(f"{mode}-O0-long", "max_rss_kb") * 1024
    rss2 = sess.f(f"{mode}-O2-long", "max_rss_kb") * 1024
    r["mpred"] = rss0 + max(0.0, rss2 - rss0) + sum(inp["obj2"].get(u, 0) for u in r["switched_units"])
    r["predicted_exit"] = inp["main0"] + r["t_pred"]
    return r


def verdict_a_dev(o):
    """R-14A-dev from its inputs: a1 (geomean), s_dev0, s_dev2 (P_short exits), m_dev0 + tpred
    (predicted), p_dev0 (perf P_long exit), mpred (bytes). Returns GO or NO-GO."""
    if o["a1"] < 1.5:
        return "NO-GO"
    if o["s_dev2"] - o["s_dev0"] < 2.0:
        return "NO-GO (dev mode could run at -O2: {:.2f} s more on P_short)".format(
            o["s_dev2"] - o["s_dev0"])
    if not (o["predicted"] <= 0.85 * o["p_dev0"] and o["p_dev0"] - o["predicted"] >= 5.0):
        return "NO-GO"
    if o["mpred"] > 12 * GIB:
        return "NO-GO"
    return "GO"


def verdict_a_opt(o):
    """R-14A-opt from its inputs: s_opt0, s_opt2 (P_short exits), predicted (M_opt0 + Tpred_opt),
    p_opt2 (perf P_long exit at -O2), mpred (bytes)."""
    if not (o["s_opt0"] <= 0.7 * o["s_opt2"] and o["s_opt2"] - o["s_opt0"] >= 1.0):
        return "NO-GO"
    if o["predicted"] > o["p_opt2"]:
        return "NO-GO"
    if o["mpred"] > 12 * GIB:
        return "NO-GO"
    return "GO"


def pause_split(log):
    out = {}
    for e in call_rows(log):
        k = e.get("spec") or "none"
        dur = e["released_s"] - e["request_s"]
        c, t, m = out.get(k, (0, 0.0, 0.0))
        out[k] = (c + 1, t + dur, max(m, dur))
    return out


def concentration(samples):
    t, _ = unit_time(samples)
    tot_all = sum(s.d for s in samples)
    tot = sum(t.values())
    xs = sorted(t.values(), reverse=True)
    return {n: (sum(xs[:n]) / tot if tot else 0.0) for n in (10, 100, 1000)}, tot / tot_all if tot_all else 0.0


def print_tables(sess, mode, w):
    for lvl in LEVELS:
        plain, perf = f"{mode}-O{lvl}-long", f"{mode}-O{lvl}-long-perf"
        lg = sess.log(plain)
        ps = pause_split(lg)
        conc, ushare = concentration(sess.samples(perf))
        tot = sum(v[1] for v in ps.values())
        cnt = sum(v[0] for v in ps.values())
        mx = max((v[2] for v in ps.values()), default=0.0)
        split = "; ".join(f"{k} {c} / {t:.2f} s / max {m * 1000:.0f} ms" for k, (c, t, m) in sorted(ps.items()))
        w(f"  {plain}: exit {sess.f(plain, 'exit_s'):.2f} s, main {main_row(lg)['request_s']:.2f} s, "
          f"pauses {cnt} / {tot:.2f} s / max {mx * 1000:.0f} ms ({split}); units called {len(call_rows(lg))}, "
          f"spec rows {sum(lg.spec_rows.values())} ({', '.join(f'{k} {v}' for k, v in sorted(lg.spec_rows.items()))}); "
          f"max RSS {sess.f(plain, 'max_rss_kb') / 1024 / 1024:.2f} GiB")
        w(f"  {perf}: exit {sess.f(perf, 'exit_s'):.2f} s ({sess.f(perf, 'exit_s') / sess.f(plain, 'exit_s'):.3f} x plain), "
          f"{sess.runs[perf]['samples_kept']} mutator samples, unit share {ushare:.3f}, unit time in top "
          f"10/100/1000 units {conc[10]:.3f}/{conc[100]:.3f}/{conc[1000]:.3f}")


def evaluate_mode(sess, mode, w, rows, peak_id=None):
    """Returns the verdict line's text; raises NotEvaluated."""
    tags = [f"{mode}-O{l}-{p}" for l in LEVELS for p in ("short", "long", "long-perf")]
    need_runs(sess, tags)
    o = {}
    if mode == "dev":
        g, n, amodes = peak_geomean(sess.hist, sess.machine, peak_id)
        if amodes != {sess.info.get("llvm_assertions")}:
            raise NotEvaluated("assertion modes differ")
        o["a1"] = g
        o["a1_n"] = n
    check_common(sess, mode)
    inp = tiering_inputs(sess, mode)
    base = TierParams()
    r = model(sess, mode, inp, base)
    s0, s2 = sess.f(f"{mode}-O0-short", "exit_s"), sess.f(f"{mode}-O2-short", "exit_s")
    p0 = sess.f(f"{mode}-O0-long-perf", "exit_s")
    p2 = sess.f(f"{mode}-O2-long-perf", "exit_s")
    lg0 = sess.log(f"{mode}-O0-long-perf")
    lg2 = sess.log(f"{mode}-O2-long-perf")
    w(f"  policy speculate={lg0.header.get('speculate', 'off')} spec_threads={lg0.header.get('spec_threads', '0')}; "
      f"-O2 perf pauses by spec: " + "; ".join(f"{k} {c} / {t:.2f} s" for k, (c, t, _) in sorted(pause_split(lg2).items())))
    print_tables(sess, mode, w)
    t0 = f"{mode}-O0-long-perf"
    elig_t = sum(s.d for s in inp["samples"] if s.unit >= 0 and s.unit not in inp["excluded"]
                 and s.unit in inp["L2"] and inp["L2"][s.unit] <= base.lmax)
    unit_t = sum(s.d for s in inp["samples"] if s.unit >= 0)
    w(f"  model inputs: {len(inp['samples'])} samples, {len(inp['pauses'])} pauses "
      f"({sum(p.dur for p in inp['pauses']):.2f} s), residual {inp['residual']:.2f} s, after main "
      f"{inp['after_main']:.2f} s; units with -O2 costs {len(inp['L2'])}; units called at -O0 but not "
      f"at -O2: {inp['called0_not2']}; eligible share of unit time {elig_t / unit_t if unit_t else 0:.3f}")
    w(f"  Model A ({t0}): t_pred {r['t_pred']:.2f} s, switched {r['switched']}, bg_cpu {r['bg_cpu']:.2f} s, "
      f"late_share {r['late_share']:.3f}; predicted exit {r['predicted_exit']:.2f} s against perf "
      f"P_long -O0 {p0:.2f} s and -O2 {p2:.2f} s; Mpred {r['mpred'] / GIB:.2f} GiB")

    def row(variant, p, res):
        rows.append({"rule": "R-14A-" + mode, "variant": variant, "theta": p.theta, "k": p.k,
                     "lmax": p.lmax, "hold": round(p.hold, 3), "t_pred": round(res["t_pred"], 3),
                     "predicted_exit": round(res["predicted_exit"], 3), "switched": res["switched"],
                     "bg_cpu": round(res["bg_cpu"], 3), "late_share": round(res["late_share"], 4),
                     "mpred_gib": round(res["mpred"] / GIB, 3), "p_O0": round(p0, 3), "p_O2": round(p2, 3)})

    row("main", base, r)
    for which in ("O2", "O0"):
        hp = replace(base, hold=max(0.0, inp["holds"][which]))
        hr = model(sess, mode, inp, hp)
        row(f"held-back-{which}", hp, hr)
        w(f"  held back until the -{which} log's last spec lowering ({hp.hold:.2f} s after main): "
          f"predicted exit {hr['predicted_exit']:.2f} s, switched {hr['switched']} (information)")
    for theta in (0.001, 0.010, 0.100):
        for k in (1, 2, 4):
            for lmax in (0.1, 0.25, 1.0):
                sp = TierParams(theta=theta, k=k, lmax=lmax)
                row("sweep", sp, model(sess, mode, inp, sp))
    if mode == "dev":
        o.update(s_dev0=s0, s_dev2=s2, predicted=r["predicted_exit"], p_dev0=p0, mpred=r["mpred"])
        v = verdict_a_dev(o)
        a3 = f"{r['predicted_exit']:.1f} s <= 0.85 x {p0:.1f} s ({0.85 * p0:.1f} s), saving {p0 - r['predicted_exit']:.1f} s >= 5.0 s"
        return (f"R-14A-dev hot re-lowering in dev mode: (a1) geomean {o['a1']:.2f} >= 1.5 "
                f"({o['a1_n']} workloads); (a2) +{s2 - s0:.2f} s >= 2.0 s; (a3) {a3}; "
                f"(a4) {r['mpred'] / GIB:.1f} GiB <= 12 GiB\n  => {v}")
    o.update(s_opt0=s0, s_opt2=s2, predicted=r["predicted_exit"], p_opt2=p2, mpred=r["mpred"])
    v = verdict_a_opt(o)
    return (f"R-14A-opt hot re-lowering from -O0 in --optimize: (o1) {s0:.2f} s <= 0.7 x {s2:.2f} s "
            f"({0.7 * s2:.2f} s), gain {s2 - s0:.2f} s >= 1.0 s; (o2) {r['predicted_exit']:.1f} s <= "
            f"{p2:.1f} s; (o3) {r['mpred'] / GIB:.1f} GiB <= 12 GiB\n  => {v}")


def rules(args):
    hist = os.path.abspath(args["hist"])
    sess = load_session(hist, args["run"])
    lines = []

    def w(s):
        lines.append(s)
        print(s, flush=True)

    i = sess.info
    w(f"session {sess.run_id}: tree {i.get('tree_hash')}, eco-run {i.get('eco_run_sha256', '')[:16]}, "
      f"llvm_assertions={i.get('llvm_assertions')}, {i.get('linker')}, nproc {i.get('nproc')}, "
      f"MemTotal {i.get('mem_total_kb')} kB, {i.get('cache')}")
    rows = []
    failed = False
    for mode, name in (("dev", "R-14A-dev hot re-lowering in dev mode"),
                       ("opt", "R-14A-opt hot re-lowering from -O0 in --optimize")):
        try:
            w(evaluate_mode(sess, mode, w, rows, args.get("peak-dev")))
        except NotEvaluated as e:
            failed |= isinstance(e, RunFailed)
            w(f"{name}\n  => not evaluated ({e})")
    if rows:
        with open(os.path.join(sess.dir, "models.csv"), "w", newline="") as f:
            wr = csv.DictWriter(f, fieldnames=list(rows[0]), lineterminator="\n")
            wr.writeheader()
            wr.writerows(rows)
    sys.exit(1 if failed else 0)


def parse_args(argv):
    if not argv or argv[0] not in ("collect", "rules"):
        sys.exit(__doc__)
    args = {"cmd": argv[0]}
    pos = []
    for a in argv[1:]:
        if a == "--force":
            args["force"] = True
        elif a.startswith("--") and "=" in a:
            k, v = a[2:].split("=", 1)
            if k not in ("hist", "eco-run", "tmp-root", "run", "peak-dev"):
                sys.exit(f"eco-run-r14: unknown option --{k}")
            args[k] = v
        elif a.startswith("-"):
            sys.exit(f"eco-run-r14: unknown option {a}")
        else:
            pos.append(a)
    if "hist" not in args:
        sys.exit("eco-run-r14: --hist=DIR is required")
    if args["cmd"] == "collect":
        if len(pos) != 1:
            sys.exit("eco-run-r14: collect needs one label")
        args["label"] = pos[0]
    elif "run" not in args or "peak-dev" not in args or pos:
        sys.exit("eco-run-r14: rules needs --run=<id> and --peak-dev=<id>")
    return args


def main():
    args = parse_args(sys.argv[1:])
    collect(args) if args["cmd"] == "collect" else rules(args)


if __name__ == "__main__":
    main()
