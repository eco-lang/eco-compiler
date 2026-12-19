#!/usr/bin/env python3
"""eco-run-r14.py: hot re-lowering (tiering) of eco-run's lazy units, measured
(plans/eco-run-jit-14-tiering-and-speculation.md, rules R-14A-dev and R-14A-opt; re-measured for the
tiering series by plans/eco-run-tiering-00-remeasure.md).

usage:
  eco-run-r14.py collect --hist=DIR [--eco-run=PATH] [--tmp-root=DIR] [--force]
                         [--set=r14|tier00] [--eco-run-nf=PATH | --fallback-env]
                         [--keep-dev-mlir=PATH] [--gate=LOAD] <label>
  eco-run-r14.py rules --hist=DIR --run=<run id> --peak-dev=<peak run id>
  eco-run-r14.py tier00 --hist=DIR --run=<run id> [--peak-dev=<peak run id>]
                        [--peak-o2=<json>,<json> --peak-o2nf=<json>,<json>]
                        [--json-o2=<file>,... --json-o2nf=<file>,...] [--keep=DIR]

`collect` records one session: the compiler (build/compiler/build-kernel/bin/eco-compiler-boot.mlir,
and dev mode's MLIR made at the start) run by eco-run with the unit log (ECO_RUN_UNIT_LOG) on two
probes: P_short (the compiler makes examples/system's Hello) and P_long (the compiler makes
itself). The P_long runs are run plain and under `perf record -e cpu-clock`, whose samples of the
mutator thread are attributed to units by the unit log's code table. Each run once, one at a time.
Speculation stays at eco-run's default. Every run passes --no-cache and its -O level. Records go to
<hist>/r14/<machine>/<run id>/; the machine name is read from <hist>/machine-name.

  --set=r14 (default): plan 14's twelve runs, -O0 and -O2.
  --set=tier00: 26 runs (plans/eco-run-tiering-00-remeasure.md, Design 1). Besides the twelve: per
      mode, lazy -O2 on base-level (-O0) split facts (`O2nf`: the scratch binary --eco-run-nf with
      ECO_SCRATCH_FACTS_LEVEL=0), plain, under perf and a second plain run; a second plain -O2 run
      (the four plain -O2 runs form an A-B-B-A block); one -O1 perf run; and the scratch binary's
      two facts probes (the second split facts set built before main, and built serially on a niced
      thread after main). Each run starts only when the 1-minute load is below --gate (default 1.5).
      --fallback-env replaces the scratch rows by one `O2env` perf run per mode (the stock binary
      with the import settings zeroed: a lower bound on O2nf).
  --keep-dev-mlir=PATH copies dev mode's MLIR there before the session's temporary folder goes.

`rules` replays each -O0 P_long run under the tiering model (plan 14, Design 4) and prints the
verdicts of R-14A-dev and R-14A-opt (`=> GO`, `=> NO-GO`, `=> not evaluated (<reason>)`). Rule (a1)
reads a peak session of the eco-run benchmark history (engines eco-run-dev-O0 and eco-run-dev-O2,
<hist>/peak/<machine>/<peak id>.csv). It reads plan 14's twelve runs only, so it works on a tier00
session too. Exits 1 if a rule is not evaluated because a run failed.

`tier00` analyses a tier00 session for the tiering series: Model A with the series' parameters
under both answers to D13 (tier-1 code as lazy -O2's, and as lazy -O2 on base facts), the variants,
hot time and -O2 lowering time by unit ops with the proposed kTierMaxUnitOps, the init, main and
pinned units, slab bytes, -O1, the bar-4 baselines (from spec-predict-peak.sh results and Bench
json-long outputs given on the command line), D13's rule on the measured walls, the proposals and
the filled bars. It prints every table and writes tier00.json, tier00-models.csv, tier00-tables.md
and hotlist-<mode>-<a|b>.csv into the session's folder (the hot lists also into --keep).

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


# A run's variant names its level and, for the tier00 set, the binary and environment
# (plans/eco-run-tiering-00-remeasure.md, Design 1): O2nf is the scratch binary at -O2 with
# base-level (-O0) split facts, O2env the stock binary at -O2 with the import settings zeroed (the
# fallback, a lower bound on O2nf), facts the scratch binary's facts probes.
VARIANTS = {"O0": 0, "O1": 1, "O2": 2, "O2nf": 2, "O2env": 2, "facts": 0}
O2ENV = ["ECO_SPLIT_IMPORT_LEAF_MAX_OPS=0", "ECO_SPLIT_SOLO_INLINE_THRESHOLD=0", "ECO_CAP_INLINE_MAX_INSTS=0"]


def run_tags(set_="r14", fallback_env=False):
    """The runs of a set in recording order: `r14`, plan 14's twelve (its step 1 item 4); `tier00`,
    the 26 of plans/eco-run-tiering-00-remeasure.md, Design 1 (with `fallback_env`, the O2nf and
    facts rows are replaced by one `O2env` perf run per mode)."""
    tags = [f"{m}-O{l}-short" for m in MODES for l in LEVELS]
    for m in MODES:
        for l in LEVELS:
            tags += [f"{m}-O{l}-long", f"{m}-O{l}-long-perf"]
        if set_ == "tier00" and fallback_env:
            tags += [f"{m}-O2env-long-perf", f"{m}-O1-long-perf"]
        elif set_ == "tier00":
            tags += [f"{m}-O2nf-long", f"{m}-O2nf-long-perf", f"{m}-O1-long-perf", f"{m}-facts-probe",
                     f"{m}-facts-main", f"{m}-O2nf-long-r2", f"{m}-O2-long-r2"]
    return tags


def parse_tag(tag):
    """(mode, level, variant, probe, perf, repeat) of a run tag
    `<mode>-<variant>-<probe>[-perf][-r<n>]`; the facts rows are `<mode>-facts-probe|main`."""
    parts = tag.split("-")
    mode, variant, probe = parts[:3]
    if variant not in VARIANTS or mode not in MODES:
        raise ValueError(f"run tag not understood: {tag}")
    rep = 1
    for x in parts[3:]:
        if x[:1] == "r" and x[1:].isdigit():
            rep = int(x[1:])
    return mode, VARIANTS[variant], variant, probe, "perf" in parts[3:], rep


def plain_twin(tag):
    """The plain run a perf run is compared with."""
    return tag[:-len("-perf")] if tag.endswith("-perf") else None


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


def start_rows(log):
    """The rows of the units linked before main: the data unit, the units of __eco_init_globals
    and eco_main, and every pinned unit."""
    return [e for e in log.events if e["trigger"] == "start"]


def startup_units(log):
    """name -> unit of __eco_init_globals and eco_main."""
    return {name: u for (name, u) in log.functions.values() if name in ("__eco_init_globals", "eco_main")}


def pinned_units(log):
    """Units with a `start` row other than the data unit and the units of __eco_init_globals and
    eco_main: those holding a function that is not lazy-callable (EcoUnitPlan.h)."""
    own = set(startup_units(log).values())
    return {e["unit"] for e in start_rows(log) if e["unit"] >= 0} - own


def unit_costs(events, include_start=False):
    """L (lowering) and K (link and publish) seconds per unit from the call:* rows (Design 4): for a
    unit lowered on demand the link follows the lowering, for a held one it follows the call. With
    include_start, also from the `start` rows of the units linked before main."""
    L, K = {}, {}
    for e in events:
        if not (e["trigger"].startswith("call:") or (include_start and e["trigger"] == "start")):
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
    max_ops: int = 0       # units of more plan ops are never re-lowered (kTierMaxUnitOps); 0: no cap
    facts_s: float = 0.0   # s to build the tier split facts after main: no tier job starts before
                           # it, and it is background CPU (D13 (a); 0 under D13 (b))


def simulate_tiering(samples, pauses, residual, counts2, time2, L2, K2, excluded, p, ops=None):
    """Model A. samples/pauses: the tier-0 run; counts2/time2: per-unit samples and seconds of
    the plain run at the higher level; L2/K2: per-unit lowering and link+publish seconds at
    that level; excluded: units never re-lowered; ops: unit -> plan ops, read when p.max_ops is
    set. Besides plan 14's results it returns queued_at and published_at, the virtual clock
    (seconds after main) at which each switched unit was queued and its tier-1 code published."""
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
        return (u not in excluded and u in L2 and u in K2 and L2[u] <= p.lmax
                and (p.max_ops == 0 or (ops is not None and ops.get(u, 0) <= p.max_ops)))

    free = [max(p.hold, p.facts_s)] * p.k
    queue = deque()          # (unit, enqueue time)
    running = []             # heap of (finish, unit)
    up = {}                  # unit -> virtual time its tier-1 code is published
    cum, queued = {}, set()
    queued_at = {}
    bg_cpu = p.facts_s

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
                queued_at[u] = v
                queue.append((u, v))
    advance(v)
    return {"t_pred": v + residual, "switched": len(up), "bg_cpu": bg_cpu,
            "late_share": late / elm0 if elm0 > 0 else 0.0, "switched_units": set(up),
            "queued_at": {u: queued_at[u] for u in up}, "published_at": dict(up)}


# ---------------------------------------------------------------------------------------------
# Session records

RUN_FIELDS = ["tag", "mode", "level", "probe", "perf", "rc", "ok", "check", "start_mono", "end_mono",
              "wall_s", "exit_s", "max_rss_kb", "load_1m", "out_sha256", "main_s", "mutator_tid",
              "speculate", "spec_threads", "plan_hash", "units_called", "skipped", "samples_total",
              "samples_kept", "lost",
              # Appended for the tier00 set (readers go by header name):
              "variant", "rep", "eco_run_sha256", "env_extra", "affinity", "threads", "facts_level",
              "facts_ms", "facts_rss_kb", "facts_hwm_kb", "facts_max_fn_ms", "user_s", "sys_s"]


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


# ---------------------------------------------------------------------------------------------
# Readers and helpers of the tier00 set (plans/eco-run-tiering-00-remeasure.md, Design 2-4)

def all_lowerings(prefix):
    """unit -> (lowering seconds, kind) over EVERY lowering of a run's events.csv, one per unit:
    `start` rows, `call:*` rows and `spec` rows that lowered (a cancelled one did not). kind is
    `start`, `demand` (a call row with spec `none`: lowered because it was called) or `spec` (lowered
    by a speculative thread, whether or not it was called later). Speculation lowers the largest
    units, which demand rows alone miss (review ruling R-F)."""
    out = {}
    with _open(prefix + ".events.csv") as f:
        f.readline()
        for r in csv.DictReader(f):
            trig = r["trigger"]
            a, b = _num(r.get("start_s")), _num(r.get("lowered_s"))
            if a is None or b is None or (r.get("spec") or "") == "cancelled":
                continue
            u = int(r["unit"])
            if u < 0:
                continue
            if trig == "start":
                kind = "start"
            elif trig.startswith("call:"):
                kind = "demand" if (r.get("spec") or "none") == "none" else "spec"
            elif trig == "spec":
                kind = "spec"
            else:
                continue
            if u not in out or (kind == "demand" and out[u][1] != "demand"):
                out[u] = (b - a, kind)
    return out


def read_objects(prefix):
    """`<prefix>.objects.csv`: {"unit": unit -> (code bytes, data bytes) of its object,
    "all_bytes": code + data bytes of every row (units, data units, the stub object)}. Sizes are
    decimal (EcoLazyEngine.cpp writes them with %zu)."""
    units, total = {}, 0
    with _open(prefix + ".objects.csv") as f:
        for r in csv.DictReader(f):
            c, d = int(r["code_size"] or 0), int(r["data_size"] or 0)
            total += c + d
            if r["object"] == "unit":
                u = int(r["unit"])
                pc, pd = units.get(u, (0, 0))
                units[u] = (pc + c, pd + d)
    return {"unit": units, "all_bytes": total}


PAGE = 4096


def slab_bytes(units, objects):
    """Slab bytes of `units`' objects: packed (code + data), and the upper bound when each tier link
    first moves the code end to a page boundary (at most one page minus one byte of padding each)."""
    packed = sum(sum(objects[u]) for u in units if u in objects)
    n = sum(1 for u in units if u in objects)
    return {"packed": packed, "fresh": packed + n * (PAGE - 1), "objects": n}


OPS_BOUNDS = (64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384)
PLAN_UNIT_OPS = 1024   # kDefaultUnitMaxOps (EcoUnitPlan.h): larger units are single functions


def ops_bucket(ops):
    """The (lower, upper] bucket of a unit's plan ops; the last is (16384, inf)."""
    lo = 0
    for hi in OPS_BOUNDS:
        if ops <= hi:
            return (lo, hi)
        lo = hi
    return (lo, math.inf)


def all_buckets():
    return [ops_bucket(b) for b in OPS_BOUNDS] + [(OPS_BOUNDS[-1], math.inf)]


def quantile(xs, q):
    """The nearest-rank quantile of a non-empty list."""
    xs = sorted(xs)
    return xs[min(len(xs) - 1, max(0, math.ceil(q * len(xs)) - 1))]


def ops_buckets(rows):
    """rows: (ops, lowering seconds, kind). Per bucket: rows, p50, p95, max over all rows, and the
    same over the demand rows."""
    out = {}
    for b in all_buckets():
        every = [l for (o, l, k) in rows if ops_bucket(o) == b]
        dem = [l for (o, l, k) in rows if ops_bucket(o) == b and k == "demand"]
        d = {"rows": len(every), "demand_rows": len(dem)}
        for name, xs in (("", every), ("demand_", dem)):
            d[name + "p50"] = quantile(xs, 0.5) if xs else None
            d[name + "p95"] = quantile(xs, 0.95) if xs else None
            d[name + "max"] = max(xs) if xs else None
        out[b] = d
    return out


def propose_max_ops(rows, lmax=0.25):
    """D7's maximum rule (Design 4.4, review ruling R-F). rows: (ops, lowering seconds, kind) of
    every lowering at the tier level. B is the smallest bucket holding ANY row above lmax, and the
    cap is B's lower bound: every bucket from B up is excluded whatever its rows, so a bucket with
    few rows never inherits a pass, and the cap stops at the last bucket below B that has rows at
    all. Without a row above lmax, the cap is the upper bound of the largest bucket that has rows. The cap is never below the plan's own unit cap (1024 ops).
    Returns (cap, rows of at most `cap` ops above lmax): those are the exit wait D7 accepts."""
    over = sorted({ops_bucket(o) for (o, l, k) in rows if l > lmax})
    have = sorted({ops_bucket(o) for (o, l, k) in rows})
    if over:
        below = [b for b in have if b < over[0]]
        # An empty bucket just below B has no row that passed: the cap stops at the last bucket
        # that has rows.
        cap = below[-1][1] if below else 0
        cap = min(cap, over[0][0]) if below else PLAN_UNIT_OPS
    else:
        cap = have[-1][1] if have else PLAN_UNIT_OPS
        if cap == math.inf:
            cap = 0   # no cap
    if cap != 0:
        cap = max(cap, PLAN_UNIT_OPS)
    accepted = sorted((r for r in rows if r[1] > lmax and (cap == 0 or r[0] <= cap)),
                      key=lambda r: -r[1])
    return cap, accepted


FACTS_RE = re.compile(r"^eco-run-scratch: facts (.*)$")


def parse_facts_lines(text):
    """The scratch binary's stderr lines `eco-run-scratch: facts key=value ...` as dicts (numbers
    as int or float)."""
    out = []
    for line in text.splitlines():
        m = FACTS_RE.match(line.strip())
        if not m:
            continue
        d = {}
        for w in m.group(1).split():
            if "=" in w:
                k, v = w.split("=", 1)
                try:
                    d[k] = int(v)
                except ValueError:
                    try:
                        d[k] = float(v)
                    except ValueError:
                        d[k] = v
        out.append(d)
    return out


def parse_facts_line(text):
    """(level, ms, rss_kb, hwm_kb) of one facts line."""
    d = parse_facts_lines(text)
    if len(d) != 1:
        raise ValueError(f"not one facts line: {text!r}")
    return d[0]["level"], d[0]["ms"], d[0]["rss_kb"], d[0]["hwm_kb"]


def peak_workloads(path):
    """name -> (ok, ecoNative ms) of a spec-predict-peak.sh peak-o2.json (run.mjs's results.json:
    a workload's median is `ecoNative`; there is no top-level medianMs)."""
    out = {}
    for w in json.load(open(path))["workloads"]:
        if w.get("ecoNative") is None and w.get("ok"):
            raise KeyError(f"{path}: workload {w.get('name')} has no ecoNative")
        out[w["name"]] = (bool(w["ok"]), w.get("ecoNative"))
    return out


def peak_ratio(a_json, b_json):
    """(geomean over the workloads ok in both of ecoNative(b) / ecoNative(a), their count)."""
    a, b = peak_workloads(a_json), peak_workloads(b_json)
    names = sorted(n for n in a if n in b and a[n][0] and b[n][0])
    if not names:
        raise ValueError("no workload ok in both peak files")
    return geomean(b[n][1] / a[n][1] for n in names), len(names)


def json_workload(path):
    """The first workload of Bench's --json document at the head of a stdout file (the GC
    statistics follow it), sliced as benchmarks/spec-predict-probe.sh does."""
    lines = open(path).read().split("\n")
    s = lines.index("{")
    e = lines.index("}", s)
    w = json.loads("\n".join(lines[s:e + 1]))["workloads"][0]
    if not w.get("ok"):
        raise ValueError(f"{path}: the workload's self-check failed")
    return w


def json_median(path):
    return json_workload(path)["medianMs"]


def median(xs):
    xs = sorted(xs)
    n = len(xs)
    return xs[n // 2] if n % 2 else (xs[n // 2 - 1] + xs[n // 2]) / 2


def json_pool(paths):
    """Several json-long runs of one binary pooled: the median of all timed iterations, each run's
    median, and the spread: the largest relative difference between one run's median and the pooled
    median."""
    ws = [json_workload(p) for p in paths]
    times = [t for w in ws for t in w["timesMs"]]
    med = median(times)
    meds = [w["medianMs"] for w in ws]
    return {"median": med, "n": len(times), "run_medians": meds,
            "spread": max(abs(m - med) / med for m in meds), "min": min(times), "max": max(times)}


def fill_bars(P2, Tpred_opt, P0, Tpred_dev, S0):
    """The bars of the index's Part 5 that step 00 fills (Design 4.9): bar 1 (A-opt long), bar 2
    (A-dev long), bar 3 (short runs, per mode: 1.05 x the untiered -O0 run)."""
    return {"bar1": min(P2 - 0.5 * (P2 - Tpred_opt), 0.95 * P2),
            "bar2": min(P0 - 0.5 * (P0 - Tpred_dev), 0.90 * P0),
            "bar3": {m: 1.05 * s for m, s in S0.items()}}


class GateTimeout(Exception):
    pass


def gate_wait(gate, what, load=None, sleep=time.sleep, now=time.monotonic, out=sys.stdout,
              give_up_s=1800, step_s=10):
    """The per-run start gate (index Part 5, measurement rules): returns once the 1-minute load is
    below `gate`, printing the load each minute while it waits; raises GateTimeout after
    `give_up_s`. Returns the number of waits."""
    load = load or load_1m
    t0 = now()
    waits, next_print = 0, 0.0
    while True:
        l = load()
        if l < gate:
            return waits
        el = now() - t0
        if el >= give_up_s:
            raise GateTimeout(f"load stayed >= {gate} for {give_up_s} s before {what}")
        if el >= next_print:
            print(f"   gate ({what}): load {l}, waiting for < {gate} ({el:.0f} s)", file=out, flush=True)
            next_print += 60.0
        waits += 1
        sleep(step_s)


def time_cpu(path):
    """(user seconds, system seconds) from a `/usr/bin/time -v` output file."""
    u = s = None
    if os.path.exists(path):
        for line in open(path):
            line = line.strip()
            if line.startswith("User time (seconds):"):
                u = float(line.rsplit(" ", 1)[1])
            elif line.startswith("System time (seconds):"):
                s = float(line.rsplit(" ", 1)[1])
    return u, s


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


def run_one(sess, tag, mlir, level, argv, cwd, perf=False, binary=None, env_extra=()):
    d = sess["dir"]
    env = base_env() + [f"ECO_RUN_UNIT_LOG={d}/{tag}"] + list(env_extra)
    cmd = [binary or sess["eco_run"], "--no-cache", f"-O{level}", "--program-name=eco"]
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
    rec["threads"] = log.header.get("threads", "")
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
    set_ = args.get("set", "r14")
    if set_ not in ("r14", "tier00"):
        sys.exit(f"eco-run-r14: unknown set --set={set_} (r14 or tier00)")
    fallback = bool(args.get("fallback-env"))
    eco_run_nf = None
    if set_ == "tier00" and not fallback:
        if not args.get("eco-run-nf"):
            sys.exit("eco-run-r14: --set=tier00 needs --eco-run-nf=PATH (the scratch binary of "
                     "plans/eco-run-tiering-00-remeasure.md, Design 3), or --fallback-env")
        eco_run_nf = os.path.abspath(args["eco-run-nf"])
        if not os.access(eco_run_nf, os.X_OK):
            sys.exit(f"eco-run-r14: {eco_run_nf} is not an executable")
    try:
        gate = float(args["gate"]) if "gate" in args else (1.5 if set_ == "tier00" else None)
    except ValueError:
        sys.exit(f"eco-run-r14: --gate={args['gate']} is not a number")
    tags = run_tags(set_, fallback)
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
        "set": set_, "gate": gate, "fallback_env": fallback,
        "eco_run_nf": eco_run_nf or "", "eco_run_nf_sha256": sha256(eco_run_nf, 64) if eco_run_nf else "",
        "eco_run_nf_patch_sha256": "", "eco_dev_mlir_kept": "",
    }
    if eco_run_nf and os.path.exists(eco_run_nf + ".patch"):
        info["eco_run_nf_patch_sha256"] = sha256(eco_run_nf + ".patch", 64)
    shas = {eco_run: info["eco_run_sha256"], eco_run_nf: info["eco_run_nf_sha256"]}
    affinity = ",".join(str(c) for c in sorted(os.sched_getaffinity(0)))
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
    if args.get("keep-dev-mlir"):
        kept = os.path.abspath(args["keep-dev-mlir"])
        os.makedirs(os.path.dirname(kept), exist_ok=True)
        shutil.copy(dev_mlir, kept)
        info["eco_dev_mlir_kept"] = kept
    json.dump(info, open(os.path.join(d, "session.json"), "w"), indent=2)
    mlirs = {"dev": dev_mlir, "opt": OPT_MLIR}

    runs_csv = os.path.join(d, "runs.csv")
    with open(runs_csv, "w", newline="") as f:
        csv.DictWriter(f, fieldnames=RUN_FIELDS, lineterminator="\n").writeheader()
    ok_runs = 0
    for tag in tags:
        mode, level, variant, probe, perf, repeat = parse_tag(tag)
        binary, extra = eco_run, []
        if variant == "O2nf":
            binary, extra = eco_run_nf, ["ECO_SCRATCH_FACTS_LEVEL=0"]
        elif variant == "O2env":
            extra = list(O2ENV)
        elif variant == "facts":
            binary, extra = eco_run_nf, ["ECO_SCRATCH_FACTS_PROBE=" + ("1" if probe == "probe" else "main")]
        # The facts probe runs P_short's command and exits inside the engine's creation; the
        # after-main facts row runs P_long's command.
        shortlike = probe in ("short", "probe")
        if shortlike:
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
        if gate is not None:
            try:
                gate_wait(gate, tag)
            except GateTimeout as err:
                sys.exit(f"eco-run-r14: {err}; the session stops (recorded so far: {d})")
        lo = load_1m()
        print(f"-- {tag} (load {lo})", flush=True)
        rec = run_one(sess, tag, mlirs[mode], level, argv, cwd, perf, binary, extra)
        if not shortlike:
            clean_builddirs("r14-" + tag)
        exit_s, rss = time_file(f"{d}/{tag}.time")
        user_s, sys_s = time_cpu(f"{d}/{tag}.time")
        rec.update(mode=mode, level=level, probe=probe, perf=int(perf), exit_s=exit_s,
                   max_rss_kb=rss, load_1m=lo, variant=variant, rep=repeat,
                   eco_run_sha256=shas[binary][:16], env_extra=" ".join(extra), affinity=affinity,
                   user_s=user_s, sys_s=sys_s)
        facts = []
        if binary == eco_run_nf and eco_run_nf:
            with open(f"{d}/{tag}.err", errors="replace") as ef:
                facts = parse_facts_lines(ef.read())
            if facts:
                last = facts[-1]
                rec.update(facts_level=last.get("level", ""), facts_ms=last.get("ms", ""),
                           facts_rss_kb=last.get("rss_kb", ""), facts_hwm_kb=last.get("hwm_kb", ""),
                           facts_max_fn_ms=last.get("max_fn_ms", ""))
        if probe == "probe":
            # No output and no unit log: the engine stopped before either existed.
            good = rec["rc"] == 0 and len(facts) == 2
            rec["check"] = "ok" if good else ("status " + str(rec["rc"]) if rec["rc"] else "facts lines missing")
            rec["out_sha256"] = ""
        else:
            good = rec["rc"] == 0 and os.path.exists(out) and os.path.getsize(out) > 0
            rec["check"] = "ok" if good else ("status " + str(rec["rc"]) if rec["rc"] else "no output")
            rec["out_sha256"] = sha256(out) if good else ""
            if good and variant == "O2nf" and not (len(facts) == 1 and facts[0].get("level") == 0):
                good, rec["check"] = False, "the scratch binary did not report level-0 facts"
            if good and probe == "main" and not (len(facts) == 2 and facts[-1].get("where") == "main"):
                good, rec["check"] = False, "the after-main facts build did not finish"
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
        if facts:
            print("   " + "; ".join("facts " + " ".join(f"{k}={v}" for k, v in f.items()) for f in facts),
                  flush=True)
        if os.path.exists(out):
            os.remove(out)
        if shortlike:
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
    print(f"== recorded {run_id}: {ok_runs} of {len(tags)} runs ok", flush=True)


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


def is_long(tag):
    """A run of P_long's command, which writes the compiler's MLIR."""
    return parse_tag(tag)[3] in ("long", "main")


def check_common(sess, mode, tags=None):
    """Design 7's checks that do not depend on the rule's arithmetic. `tags` is the session's set
    (default: plan 14's twelve, so `rules` reads any session the same way)."""
    tags = run_tags() if tags is None else tags

    def ok(t):
        return t in sess.runs and sess.runs[t]["ok"] == "true"

    def logged(t):
        return ok(t) and parse_tag(t)[3] != "probe"

    longs = [t for t in tags if is_long(t) and ok(t)]
    shas = {sess.runs[t]["out_sha256"] for t in longs}
    if len(shas) > 1:
        ref = sess.runs[longs[0]]["out_sha256"]
        bad = next(t for t in longs if sess.runs[t]["out_sha256"] != ref)
        raise NotEvaluated(f"P_long output differs ({bad})")
    hashes = {}
    for t in tags:
        if t.startswith(mode + "-") and logged(t):
            lg = sess.log(t)
            hashes.setdefault(lg.header.get("plan_hash"), t)
    if len(hashes) > 1:
        raise NotEvaluated(f"unit plan differs between runs of {mode}")
    spec = None
    for t in tags:
        if not logged(t):
            continue
        lg = sess.log(t)
        s = (lg.header.get("speculate", "off"), lg.header.get("spec_threads", "0"))
        if spec is None:
            spec = s
        elif s != spec:
            raise NotEvaluated(f"speculation differs between runs ({t})")
    for t in tags:
        if t.startswith(mode + "-") and logged(t):
            m = main_row(sess.log(t))
            if m is None or not m.get("requester_tid"):
                raise NotEvaluated(f"unit log incomplete ({t})")
    for t in tags:
        if not (t.startswith(mode + "-") and t.endswith("-perf")):
            continue
        r = sess.runs[t]
        if int(r["lost"] or 0) > 0 or int(r["samples_kept"] or 0) < 1000:
            raise NotEvaluated(f"perf data unusable ({t})")
        twin = plain_twin(t)
        if twin not in tags:
            continue   # a perf run without a plain twin (O1, O2env) gets no perturbation check
        ratio = sess.f(t, "exit_s") / sess.f(twin, "exit_s")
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


# ---------------------------------------------------------------------------------------------
# The tier00 analysis (plans/eco-run-tiering-00-remeasure.md, Design 4)

D13 = (("a", "O2"), ("b", "O2nf"))
SERIES_THETA, SERIES_K = 0.010, 2
THETAS = (0.001, 0.003, 0.010, 0.030, 0.100)
MODEL_A_OMITS = (
    "Model A leaves out, each in favour of GO: thread competition between tier jobs, the mutator, "
    "thread 0, speculation and the GC markers; the publication cost on the mutator; the sampler's "
    "cost and detection lag; and on-stack replacement (frames already running in a unit, and calls "
    "inside it, stay in tier 0 until they return, while the model speeds up every later sample). "
    "The tier facts build is the one cost it carries. A GO here is necessary, not sufficient; step "
    "01's measured rows are the stronger evidence, and no verdict stops the series (U3).")


class Doc:
    """The analysis' output: every line goes to stdout and to tier00-tables.md."""

    def __init__(self):
        self.lines = []

    def w(self, s=""):
        self.lines.append(s)
        print(s, flush=True)

    def h(self, title):
        self.w()
        self.w("#### " + title)
        self.w()

    def table(self, head, rows):
        self.w("| " + " | ".join(head) + " |")
        self.w("|" + "|".join("---" for _ in head) + "|")
        for r in rows:
            self.w("| " + " | ".join(str(x) for x in r) + " |")
        self.w()


def fnum(x, nd=2, unit=""):
    return "-" if x is None or x == "" else f"{float(x):.{nd}f}{unit}"


def gib(kb):
    return "-" if kb in (None, "") else f"{float(kb) / 1024 / 1024:.2f}"


def have_run(sess, tag):
    r = sess.runs.get(tag)
    return r is not None and r["ok"] == "true" and r["rc"] == "0"


def t00_inputs(sess, mode, x):
    """Model A's arguments for one mode with tier-1 code from variant x's runs (Design 4.2)."""
    t0, tx = f"{mode}-O0-long-perf", f"{mode}-{x}-long-perf"
    need_runs(sess, [t0, tx, f"{mode}-O0-long"])
    log0, logx = sess.log(t0), sess.log(tx)
    m0 = main_row(log0)["request_s"]
    mx = main_row(logx)["request_s"]
    samples = sess.samples(t0)
    pauses = [Pause(e["request_s"] - m0, e["released_s"] - e["request_s"]) for e in call_rows(log0)]
    after_main = sess.f(t0, "exit_s") - m0
    residual = after_main - sum(s.d for s in samples) - sum(p.dur for p in pauses)
    timex, countsx = unit_time(sess.samples(tx))
    time0, counts0 = unit_time(samples)
    Lx, Kx = unit_costs(logx.events, include_start=True)
    objx = {e["unit"]: e["object_bytes"] for e in logx.events
            if e["trigger"] == "start" or e["trigger"].startswith("call:")}
    plain_x = f"{mode}-{x}-long"
    return {
        "samples": samples, "pauses": pauses, "residual": residual, "counts2": countsx,
        "time2": timex, "L2": Lx, "K2": Kx, "excluded": pinned_units(log0),
        "ops": {u: v[0] for u, v in log0.plan.items()}, "time0": time0, "counts0": counts0,
        "main0": m0, "after_main": after_main, "obj2": objx,
        "called0": {e["unit"] for e in call_rows(log0)}, "calledx": {e["unit"] for e in call_rows(logx)},
        "holds": {"x": (logx.spec_last_lowered - mx) if logx.spec_last_lowered is not None else 0.0,
                  "O0": (log0.spec_last_lowered - m0) if log0.spec_last_lowered is not None else 0.0},
        "rss0": sess.f(f"{mode}-O0-long", "max_rss_kb") * 1024,
        "rssx": sess.f(plain_x if have_run(sess, plain_x) else tx, "max_rss_kb") * 1024,
        "perf_to_plain": sess.f(f"{mode}-O0-long", "exit_s") / sess.f(t0, "exit_s"),
        "log0": log0, "logx": logx, "tag0": t0, "tagx": tx,
    }


def t00_model(inp, p, facts_bytes=0.0):
    r = simulate_tiering(inp["samples"], inp["pauses"], inp["residual"], inp["counts2"], inp["time2"],
                         inp["L2"], inp["K2"], inp["excluded"], p, ops=inp["ops"])
    r["obj_bytes"] = sum(inp["obj2"].get(u, 0) for u in r["switched_units"])
    r["mpred"] = inp["rss0"] + max(0.0, inp["rssx"] - inp["rss0"]) + r["obj_bytes"] + facts_bytes
    r["predicted_exit"] = inp["main0"] + r["t_pred"]
    r["tpred_plain"] = r["predicted_exit"] * inp["perf_to_plain"]
    return r


def least_squares(pts):
    """(a, b, r2, n) of y = a + b x over (x, y) points."""
    n = len(pts)
    if n < 2:
        return None
    sx = sum(x for x, _ in pts)
    sy = sum(y for _, y in pts)
    sxx = sum(x * x for x, _ in pts)
    sxy = sum(x * y for x, y in pts)
    den = n * sxx - sx * sx
    if den == 0:
        return None
    b = (n * sxy - sx * sy) / den
    a = (sy - b * sx) / n
    my = sy / n
    st = sum((y - my) ** 2 for _, y in pts)
    sr = sum((y - (a + b * x)) ** 2 for x, y in pts)
    return a, b, (1 - sr / st) if st > 0 else 0.0, n


def bucket_name(b):
    return f"({b[0]}, {b[1]}]" if b[1] != math.inf else f"> {b[0]}"


def head_name(log, u):
    members = log.plan[u][1]
    return log.functions[members[0]][0] if members else ""


def pair_spread(a, b):
    return abs(a - b) / ((a + b) / 2)


def facts_of(sess, tag):
    """The scratch binary's facts lines of a run."""
    p = os.path.join(sess.dir, tag + ".err")
    if not os.path.exists(p):
        return []
    with open(p, errors="replace") as f:
        return parse_facts_lines(f.read())


def tier00(args):
    hist = os.path.abspath(args["hist"])
    sess = load_session(hist, args["run"])
    doc = Doc()
    w = doc.w
    J = {"run_id": sess.run_id, "session": sess.info}
    i = sess.info
    fallback = bool(i.get("fallback_env"))
    tags = run_tags("tier00", fallback)
    options = (("a", "O2"), ("b", "O2env")) if fallback else D13
    failed = False
    peak_id = args.get("peak-dev")

    w(f"### tier00 analysis of session {sess.run_id}")
    w()
    w(f"tree {i.get('tree_hash')}, eco-run {i.get('eco_run_sha256', '')[:16]}, scratch eco-run-nf "
      f"{(i.get('eco_run_nf_sha256') or '-')[:16]} (patch {(i.get('eco_run_nf_patch_sha256') or '-')[:16]}), "
      f"llvm_assertions={i.get('llvm_assertions')}, {i.get('linker')}, nproc {i.get('nproc')}, "
      f"MemTotal {i.get('mem_total_kb')} kB, {i.get('cache')}, gate {i.get('gate')}, "
      f"compiler MLIR {i.get('eco_compiler_boot_mlir_sha256', '')[:16]}, dev MLIR "
      f"{i.get('eco_dev_mlir_sha256', '')[:16]}")
    if fallback:
        w("FALLBACK: the scratch binary was not used; option (b) is the O2env run, a LOWER BOUND on "
          "(b) (it also turns off the in-unit $cap prepass), and the facts cost is UNVERIFIED.")

    # -- the runs
    doc.h("Runs (each once, one at a time; every run passes --no-cache and -O<level>)")
    rows = []
    for t in tags:
        r = sess.runs.get(t)
        if r is None:
            rows.append([t] + ["missing"] + [""] * 12)
            continue
        cpu = (float(r["user_s"]) + float(r["sys_s"])) if r.get("user_s") and r.get("sys_s") else None
        rows.append([t, r.get("eco_run_sha256", "")[:8], "-O" + r["level"], r.get("env_extra", "") or "-",
                     fnum(r["exit_s"]), fnum(cpu), fnum(r.get("user_s")), fnum(r.get("sys_s")),
                     gib(r["max_rss_kb"]), r["load_1m"], fnum(r.get("main_s")), r.get("units_called", ""),
                     r.get("threads", "") + "/" + r.get("spec_threads", ""),
                     ("ok " + r["out_sha256"][:8]) if r["ok"] == "true" else "FAILED: " + r["check"]])
    doc.table(["run", "binary", "level", "extra environment", "wall s", "user+sys s", "user s", "sys s",
               "peak RSS GiB", "load at start", "main at s", "units called", "threads/spec", "check, output"],
              rows)

    # -- lazy pauses and perf samples
    doc.h("Lazy pauses (plain runs) and mutator samples (perf runs)")
    rows = []
    for t in tags:
        if not have_run(sess, t) or parse_tag(t)[3] not in ("long", "main"):
            continue
        lg = sess.log(t)
        ps = pause_split(lg)
        tot = sum(v[1] for v in ps.values())
        cnt = sum(v[0] for v in ps.values())
        mx = max((v[2] for v in ps.values()), default=0.0)
        row = [t, cnt, fnum(tot), fnum(mx * 1000, 0),
               "; ".join(f"{k} {c} / {tt:.2f} s" for k, (c, tt, _) in sorted(ps.items())),
               sum(lg.spec_rows.values()), ", ".join(f"{k} {v}" for k, v in sorted(lg.spec_rows.items()))]
        if t.endswith("-perf"):
            conc, ushare = concentration(sess.samples(t))
            twin = plain_twin(t)
            ratio = (sess.f(t, "exit_s") / sess.f(twin, "exit_s")) if have_run(sess, twin) else None
            row += [sess.runs[t]["samples_kept"], fnum(ushare, 3),
                    f"{conc[10]:.3f}/{conc[100]:.3f}/{conc[1000]:.3f}", fnum(ratio, 3)]
        else:
            row += ["", "", "", ""]
        rows.append(row)
    doc.table(["run", "pauses", "pause s", "max ms", "pauses by spec", "spec rows", "spec rows by outcome",
               "mutator samples", "unit share", "unit time in top 10/100/1000", "perf / plain wall"], rows)

    # -- checks, per mode
    checks = {}
    for mode in MODES:
        try:
            need_runs(sess, [t for t in tags if t.startswith(mode + "-")])
            check_common(sess, mode, tags)
            checks[mode] = None
        except NotEvaluated as e:
            checks[mode] = e
            failed |= isinstance(e, RunFailed)
    J["checks"] = {m: (str(e) if e else "ok") for m, e in checks.items()}
    boot = i.get("eco_compiler_boot_mlir_sha256", "")
    longs = [t for t in tags if is_long(t) and have_run(sess, t)]
    same = {sess.runs[t]["out_sha256"] for t in longs}
    fixed = len(same) == 1 and boot.startswith(next(iter(same)))
    w(f"Checks: dev {J['checks']['dev']}; opt {J['checks']['opt']}. P_long outputs: {len(longs)} runs, "
      f"{len(same)} distinct sha256 ({', '.join(sorted(same))}); equal to eco-compiler-boot.mlir "
      f"({boot[:16]}): {'yes' if fixed else 'NO'}.")
    J["outputs_equal_boot_mlir"] = fixed

    # -- the tier facts (Design 3, rows 12 and 13)
    doc.h("The second (tier, -O2) split facts set: scratch binary's probes")
    facts = {}
    rows = []
    for mode in MODES:
        fp = facts_of(sess, f"{mode}-facts-probe") if have_run(sess, f"{mode}-facts-probe") else []
        fm = facts_of(sess, f"{mode}-facts-main") if have_run(sess, f"{mode}-facts-main") else []
        d = {}
        if len(fp) == 2:
            d.update(base_ms=fp[0]["ms"], base_rss_kb=fp[0]["rss_kb"], probe_ms=fp[1]["ms"],
                     probe_rss_kb=fp[1]["rss_kb"], probe_hwm_kb=fp[1]["hwm_kb"])
            rows.append([mode, "before main, parallel (base set alive)", fnum(fp[0]["ms"], 1),
                         fnum(fp[0]["rss_kb"] / 1024, 1), fnum(fp[1]["ms"], 1), fnum(fp[1]["rss_kb"] / 1024, 1),
                         gib(fp[1]["hwm_kb"]), "-", "-"])
        if len(fm) == 2:
            m = fm[1]
            d.update(main_ms=m["ms"], main_rss_kb=m["rss_kb"], main_max_fn_ms=m.get("max_fn_ms"),
                     main_cpu_ms=m.get("cpu_ms"))
            wall = sess.f(f"{mode}-facts-main", "exit_s")
            base = sess.f(f"{mode}-O0-long", "exit_s") if have_run(sess, f"{mode}-O0-long") else None
            d.update(main_wall_s=wall, o0_wall_s=base)
            rows.append([mode, "after main, serial, niced (row 13)", fnum(fm[0]["ms"], 1),
                         fnum(fm[0]["rss_kb"] / 1024, 1), fnum(m["ms"], 1), fnum(m["rss_kb"] / 1024, 1),
                         gib(m["hwm_kb"]), fnum(m.get("max_fn_ms"), 2),
                         f"{wall:.2f} s against {base:.2f} s ({wall - base:+.2f} s)" if base else "-"])
        facts[mode] = d
    doc.table(["mode", "probe", "base set ms", "base set RSS MiB", "tier set ms", "tier set RSS growth MiB",
               "process HWM GiB", "longest single function ms", "run wall against m-O0-long"], rows)
    w("RSS growth brackets the facts' own size: the before-main probe's growth is a lower bound (the "
      "build can reuse memory the loader freed, which is already resident), and the after-main row's "
      "is an upper bound (it is the whole process's growth while the compiler runs beside the build). "
      "The larger of the two is the figure used for kTierFactsBytes, Mpred and D13.")
    J["facts"] = facts

    def facts_s(mode):
        return (facts[mode].get("main_ms") or 0.0) / 1000.0

    def facts_bytes(mode):
        return facts_kb(mode) * 1024.0

    def facts_kb(mode):
        return max(facts[mode].get("probe_rss_kb") or 0, facts[mode].get("main_rss_kb") or 0)

    # -- inputs per option and mode
    inputs = {}
    for opt_name, x in options:
        for mode in MODES:
            if checks[mode] is not None:
                continue
            try:
                inputs[(opt_name, mode)] = t00_inputs(sess, mode, x)
            except NotEvaluated as e:
                failed |= isinstance(e, RunFailed)
                w(f"option ({opt_name}) {mode}: not evaluated ({e})")

    # -- 4.4: ops, lowering time, the cap
    doc.h("4.4 Hot time by unit ops, -O2 lowering time by ops, kTierMaxUnitOps")
    cap_rows = []
    for mode in MODES:
        for t in (f"{mode}-O2-long", f"{mode}-O2-long-perf", f"{mode}-O2-long-r2"):
            if have_run(sess, t):
                lg = sess.log(t)
                cap_rows += [(lg.plan[u][0], l, k, t, u) for u, (l, k) in all_lowerings(
                    os.path.join(sess.dir, t)).items() if u in lg.plan]
    cap, accepted = propose_max_ops([(o, l, k) for (o, l, k, _, _) in cap_rows])
    J["kTierMaxUnitOps"] = cap
    J["ops"] = {}
    for (opt_name, mode), inp in sorted(inputs.items()):
        x = dict(options)[opt_name]
        lows = all_lowerings(os.path.join(sess.dir, inp["tagx"]))
        ops = inp["ops"]
        lrows = [(ops[u], l, k) for u, (l, k) in lows.items() if u in ops]
        bk = ops_buckets(lrows)
        unit_t = sum(inp["time0"].values())
        hot = {u for u, t in inp["time0"].items() if t >= SERIES_THETA}
        w(f"Option ({opt_name}), {mode}: tier-0 from {inp['tag0']}, -O2 lowerings from {inp['tagx']} "
          f"({len(lrows)} lowering rows: {sum(1 for r in lrows if r[2] == 'demand')} demand, "
          f"{sum(1 for r in lrows if r[2] == 'spec')} speculative, {sum(1 for r in lrows if r[2] == 'start')} start); "
          f"unit time {unit_t:.2f} s; hot units (>= {SERIES_THETA * 1000:.0f} ms) {len(hot)}")
        w()
        rows = []
        jb = {}
        for b in all_buckets():
            inb = [u for u, o in ops.items() if ops_bucket(o) == b]
            hb = [u for u in inb if u in hot]
            hs = sum(inp["time0"][u] for u in hb)
            d = bk[b]
            hl = sum(lows[u][0] for u in hb if u in lows)
            rows.append([bucket_name(b), len(inb), sum(1 for u in inb if u in inp["called0"]), len(hb),
                         fnum(hs), fnum(hs / unit_t if unit_t else 0, 3), d["rows"],
                         fnum(d["p50"], 4), fnum(d["p95"], 4), fnum(d["max"], 3), d["demand_rows"],
                         fnum(d["demand_p50"], 4), fnum(d["demand_p95"], 4), fnum(d["demand_max"], 3),
                         fnum(hl), sum(1 for u in hb if u not in lows)])
            jb[bucket_name(b)] = {"units": len(inb), "hot": len(hb), "hot_s": hs, **d}
        doc.table(["plan ops", "units", "called at -O0", "hot", "hot s", "share of unit time", "L2 rows",
                   "L2 p50 s", "L2 p95 s", "L2 max s", "demand rows", "demand p50 s", "demand p95 s",
                   "demand max s", "sum L2 of hot s", "hot without an L2"], rows)
        fit = least_squares([(o, l) for (o, l, k) in lrows if k == "demand"])
        if fit:
            w(f"Relation over the {fit[3]} demand rows: L2 = {fit[0] * 1000:.3f} ms + {fit[1] * 1e6:.3f} us x ops "
              f"(r2 {fit[2]:.3f}); for information, the cap does not use the fit.")
        rows = []
        for c in (1024, 2048, 4096, 8192, 16384):
            above = [u for u in hot if ops.get(u, 0) > c]
            ts = sum(inp["time0"][u] for u in above)
            rows.append([c, len(above), fnum(ts), fnum(ts / unit_t if unit_t else 0, 4)])
        w()
        doc.table(["candidate cap (ops)", "hot units above", "hot s above", "share of unit time"], rows)
        J["ops"][f"{opt_name}-{mode}"] = {"buckets": jb, "fit": fit,
                                          "above_cap": {str(r[0]): r[1:] for r in rows}}
    n_cap_logs = len({t for (_, _, _, t, _) in cap_rows})
    w(f"**Proposed kTierMaxUnitOps = {cap if cap else 'no cap'}** (D7's maximum rule, Lmax 0.25 s, over the "
      f"{len(cap_rows)} -O2 lowering rows of the {n_cap_logs} option-(a) logs of both modes: plain, "
      f"perf and repeat). Smallest bucket holding a lowering above 0.25 s: "
      + (bucket_name(min({ops_bucket(o) for (o, l, k, _, _) in cap_rows if l > 0.25}))
         if any(l > 0.25 for (_, l, _, _, _) in cap_rows) else "none") + ".")
    over = sorted(((o, l, k, t, u) for (o, l, k, t, u) in cap_rows if l > 0.25), key=lambda r: r[0])
    if over:
        doc.table(["run", "unit", "head", "plan ops", "kind", "L2 s"],
                  [[t, u, head_name(sess.log(t), u), o, k, fnum(l, 3)] for (o, l, k, t, u) in over[:40]])
    small_over = [r for r in over if r[0] <= (cap or math.inf)]
    w(f"Lowerings above 0.25 s at or below the cap (the exit wait D7 accepts): {len(small_over)}"
      + (f", the longest {max(r[1] for r in small_over):.3f} s" if small_over else "") + ".")
    J["cap_over_lmax"] = [{"run": t, "unit": u, "ops": o, "kind": k, "l2_s": l} for (o, l, k, t, u) in over]
    for (opt_name, mode), inp in sorted(inputs.items()):
        if opt_name != "a" or not cap:
            continue
        ops = inp["ops"]
        hot = {u for u, t in inp["time0"].items() if t >= SERIES_THETA}
        unit_t = sum(inp["time0"].values())
        above = [u for u in hot if ops.get(u, 0) > cap]
        below = [inp["L2"][u] for u in hot if ops.get(u, 0) <= cap and u in inp["L2"]]
        w(f"  {mode}: hot units above the cap {len(above)}, their tier-0 time "
          f"{sum(inp['time0'][u] for u in above):.2f} s ({sum(inp['time0'][u] for u in above) / unit_t:.4f} of "
          f"unit time); largest single L2 among hot units at or below the cap "
          f"{max(below) if below else 0:.3f} s.")

    # -- 4.5: init, main, pinned
    doc.h("4.5 The init unit, the main unit and pinned units (tier-0 time after main)")
    rows = []
    J["startup"] = {}
    for mode in MODES:
        inp = inputs.get(("a", mode))
        if not inp:
            continue
        log0 = inp["log0"]
        unit_t = sum(inp["time0"].values())
        for name, u in sorted(startup_units(log0).items()):
            t = inp["time0"].get(u, 0.0)
            rows.append([mode, name, u, inp["ops"].get(u, ""), fnum(t, 3), fnum(t / unit_t, 4),
                         fnum(inp["L2"].get(u), 3), "eligible"])
            J["startup"][f"{mode}-{name}"] = {"unit": u, "t0_s": t, "l2_s": inp["L2"].get(u)}
        pins = inp["excluded"]
        pt = sum(inp["time0"].get(u, 0.0) for u in pins)
        top = sorted(pins, key=lambda u: -inp["time0"].get(u, 0.0))[:5]
        rows.append([mode, f"{len(pins)} pinned units", "", "", fnum(pt, 3), fnum(pt / unit_t, 4), "",
                     "excluded; hottest: " + ", ".join(
                         f"{head_name(log0, u)} ({inp['time0'].get(u, 0.0):.3f} s)" for u in top)])
        J["startup"][f"{mode}-pinned"] = {"units": len(pins), "t0_s": pt}
    doc.table(["mode", "unit", "id", "plan ops", "tier-0 s", "share of unit time", "L2 s (start row)",
               "in Model A"], rows)

    # -- 4.2: the verdicts
    doc.h("4.2 Model A with the series parameters, per D13 option")
    w(f"Series parameters: theta {SERIES_THETA * 1000:.0f} ms, k {SERIES_K}, pinned units excluded, units "
      f"above {cap or 'no cap'} plan ops excluded, no Lmax, the init and main units eligible; under (a) no "
      f"tier job starts before the tier facts are built (row 13's time), under (b) the facts cost is 0.")
    w()
    a1 = None
    a1_reason = None
    try:
        g, n, amodes = peak_geomean(sess.hist, sess.machine, peak_id) if peak_id else (None, 0, set())
        if g is None:
            raise NotEvaluated("no peak session")
        if amodes != {i.get("llvm_assertions")}:
            raise NotEvaluated("assertion modes differ")
        a1 = (g, n)
    except NotEvaluated as e:
        a1_reason = str(e)
    J["a1"] = {"geomean": a1[0], "workloads": a1[1]} if a1 else {"not_evaluated": a1_reason}

    def series_params(opt_name, mode, **kw):
        base = dict(theta=SERIES_THETA, k=SERIES_K, lmax=math.inf, max_ops=cap,
                    facts_s=facts_s(mode) if opt_name == "a" else 0.0)
        base.update(kw)
        return TierParams(**base)

    def run_model(opt_name, mode, **kw):
        p = series_params(opt_name, mode, **kw)
        return p, t00_model(inputs[(opt_name, mode)], p, facts_bytes(mode) if opt_name == "a" else 0.0)

    mrows = []
    main = {}

    def mrow(opt_name, mode, variant, p, r):
        inp = inputs[(opt_name, mode)]
        mrows.append({"rule": "R-14A-" + mode, "option": opt_name, "variant": variant, "theta": p.theta,
                      "k": p.k, "lmax": p.lmax, "max_ops": p.max_ops, "facts_s": round(p.facts_s, 3),
                      "hold": round(p.hold, 3), "excluded": len(inp["excluded"]),
                      "t_pred": round(r["t_pred"], 3), "predicted_exit": round(r["predicted_exit"], 3),
                      "tpred_plain": round(r["tpred_plain"], 3), "switched": r["switched"],
                      "bg_cpu": round(r["bg_cpu"], 3), "late_share": round(r["late_share"], 4),
                      "mpred_gib": round(r["mpred"] / GIB, 3),
                      "p_O0": round(sess.f(f"{mode}-O0-long-perf", "exit_s"), 3),
                      "p_O2": round(sess.f(f"{mode}-O2-long-perf", "exit_s"), 3)})

    rows = []
    for (opt_name, mode) in sorted(inputs):
        p, r = run_model(opt_name, mode)
        main[(opt_name, mode)] = r
        mrow(opt_name, mode, "main", p, r)
        inp = inputs[(opt_name, mode)]
        not_x = inp["called0"] - inp["calledx"]
        nt = sum(inp["time0"].get(u, 0.0) for u in not_x)
        unit_t = sum(inp["time0"].values())
        rows.append([f"({opt_name}) {mode}", len(inp["samples"]), fnum(sum(q.dur for q in inp["pauses"])),
                     fnum(inp["residual"]), len(inp["L2"]), fnum(p.facts_s, 3), fnum(r["t_pred"]), r["switched"],
                     fnum(r["bg_cpu"]), fnum(r["late_share"], 3), fnum(r["predicted_exit"]),
                     fnum(r["tpred_plain"]), fnum(r["mpred"] / GIB),
                     f"{len(not_x)} units, {nt:.2f} s ({nt / unit_t:.3f}), "
                     f"{sum(1 for u in not_x if inp['time0'].get(u, 0.0) >= SERIES_THETA)} hot"])
        J.setdefault("model", {})[f"{opt_name}-{mode}"] = {
            "t_pred": r["t_pred"], "switched": r["switched"], "bg_cpu": r["bg_cpu"],
            "late_share": r["late_share"], "predicted_exit": r["predicted_exit"],
            "tpred_plain": r["tpred_plain"], "mpred": r["mpred"], "obj_bytes": r["obj_bytes"],
            "facts_s": p.facts_s, "called0_not_x": len(not_x), "called0_not_x_s": nt}
    doc.table(["option, mode", "samples", "pause s", "residual s", "units with -O2 costs", "facts s",
               "t_pred s", "switched", "bg CPU s", "late share", "predicted exit s (perf timeline)",
               "Tpred_plain s", "Mpred GiB", "inlining bias: called at -O0, not at the tier level"], rows)
    w("Inlining bias: units called at -O0 but never in the tier-level run have their work inlined "
      "into callers there; perf charges it to the callers, and the units themselves have no L2, so "
      "Model A keeps their time at -O0 speed. The same work is counted twice, against (a) more than "
      "(b) (fewer import copies under (b)). This is why D13 is not decided on Model A.")
    w()
    w(MODEL_A_OMITS)
    w()

    verdicts = {}

    def vline(key, text):
        verdicts[key] = text
        w(text)

    # the replication, as `rules` prints it
    null = []
    for mode, name in (("dev", "R-14A-dev hot re-lowering in dev mode"),
                       ("opt", "R-14A-opt hot re-lowering from -O0 in --optimize")):
        try:
            vline(f"r14-{mode}", evaluate_mode(sess, mode, null.append, [], peak_id) + "   [14's parameters, replication]")
        except NotEvaluated as e:
            failed |= isinstance(e, RunFailed)
            vline(f"r14-{mode}", f"{name}\n  => not evaluated ({e})   [14's parameters, replication]")
    P2 = sess.f("opt-O2-long", "exit_s") if have_run(sess, "opt-O2-long") else None
    P0 = sess.f("dev-O0-long", "exit_s") if have_run(sess, "dev-O0-long") else None
    for opt_name, x in options:
        for mode in MODES:
            label = f"R-14A-{mode} [D13 {opt_name}]"
            if (opt_name, mode) not in main:
                vline(f"{opt_name}-{mode}", f"{label}\n  => not evaluated ({checks[mode] or 'a run is missing'})")
                continue
            r = main[(opt_name, mode)]
            inp = inputs[(opt_name, mode)]
            s0, s2 = sess.f(f"{mode}-O0-short", "exit_s"), sess.f(f"{mode}-O2-short", "exit_s")
            p0 = sess.f(f"{mode}-O0-long-perf", "exit_s")
            p2 = sess.f(f"{mode}-O2-long-perf", "exit_s")
            cap1 = inp["rss0"] + GIB
            mem2 = f"{r['mpred'] / GIB:.2f} GiB <= RSS_0 + 1 GiB ({cap1 / GIB:.2f} GiB)"
            if mode == "dev":
                if a1 is None:
                    vline(f"{opt_name}-{mode}", f"{label}: (a1) not evaluated ({a1_reason}); (a2) +{s2 - s0:.2f} s >= 2.0 s; "
                          f"(a3) {r['predicted_exit']:.1f} s <= 0.85 x {p0:.1f} s ({0.85 * p0:.1f} s), saving "
                          f"{p0 - r['predicted_exit']:.1f} s >= 5.0 s; (a4) {r['mpred'] / GIB:.1f} GiB <= 12 GiB; (a4') {mem2}"
                          f"\n  => not evaluated ({a1_reason})")
                    continue
                o = {"a1": a1[0], "s_dev0": s0, "s_dev2": s2, "predicted": r["predicted_exit"], "p_dev0": p0,
                     "mpred": r["mpred"]}
                v = verdict_a_dev(o)
                if v == "GO" and r["mpred"] > cap1:
                    v = "NO-GO (a4')"
                vline(f"{opt_name}-{mode}",
                      f"{label} hot re-lowering in dev mode: (a1) geomean {a1[0]:.2f} >= 1.5 ({a1[1]} workloads); "
                      f"(a2) +{s2 - s0:.2f} s >= 2.0 s; (a3) {r['predicted_exit']:.1f} s <= 0.85 x {p0:.1f} s "
                      f"({0.85 * p0:.1f} s), saving {p0 - r['predicted_exit']:.1f} s >= 5.0 s; (a4) "
                      f"{r['mpred'] / GIB:.1f} GiB <= 12 GiB; (a4') {mem2}\n  => {v}")
            else:
                o = {"s_opt0": s0, "s_opt2": s2, "predicted": r["predicted_exit"], "p_opt2": p2,
                     "mpred": r["mpred"]}
                v = verdict_a_opt(o)
                if v == "GO" and r["mpred"] > cap1:
                    v = "NO-GO (o3')"
                floor = ""
                if P2 is not None:
                    gain = 1 - r["tpred_plain"] / P2
                    floor = (f"; bar 1's floor: Tpred_plain {r['tpred_plain']:.1f} s is {gain * 100:.1f} % below "
                             f"P2 {P2:.1f} s (>= 5 % needed)")
                    if v == "GO" and r["tpred_plain"] > 0.95 * P2:
                        v = "NO-GO (predicted gain under 5 % of P2)"
                vline(f"{opt_name}-{mode}",
                      f"{label} hot re-lowering from -O0 in --optimize: (o1) {s0:.2f} s <= 0.7 x {s2:.2f} s "
                      f"({0.7 * s2:.2f} s), gain {s2 - s0:.2f} s >= 1.0 s; (o2) {r['predicted_exit']:.1f} s <= "
                      f"{p2:.1f} s (stock -O2, perf run){floor}; (o3) {r['mpred'] / GIB:.1f} GiB <= 12 GiB; "
                      f"(o3') {mem2}\n  => {v}")
    w()
    w("A GO is necessary, not sufficient (see what Model A leaves out); no verdict stops the series (U3).")
    J["verdicts"] = verdicts

    # -- 4.3: variants
    doc.h("4.3 Model A variants (information)")
    hdr = next((sess.log(t).header for t in tags if have_run(sess, t) and parse_tag(t)[3] == "long"), {})
    T, S = int(hdr.get("threads", 0) or 0), int(hdr.get("spec_threads", 0) or 0)
    k3 = max(1, T - 1 - S)
    J["threads"] = {"T": T, "S": S, "k_free": k3}
    w(f"Compile threads T = {T}, speculative threads S = {S}, so T-1-S = {k3}.")
    w()
    rows = []
    variants = {}
    for (opt_name, mode) in sorted(inputs):
        inp = inputs[(opt_name, mode)]
        for k in sorted({1, 2, k3}):
            p, r = run_model(opt_name, mode, k=k)
            mrow(opt_name, mode, f"k={k}", p, r)
            variants[(opt_name, mode, "k", k)] = r
            rows.append([f"({opt_name}) {mode}", f"k = {k}", fnum(r["predicted_exit"]), fnum(r["tpred_plain"]),
                         r["switched"], fnum(r["bg_cpu"]), fnum(r["late_share"], 3)])
        for which, lab in (("O0", "held back to the -O0 log's last spec lowering"),
                           ("x", "held back to the tier-level log's last spec lowering")):
            hold = max(0.0, inp["holds"][which])
            p, r = run_model(opt_name, mode, hold=hold)
            mrow(opt_name, mode, "held-back-" + which, p, r)
            rows.append([f"({opt_name}) {mode}", f"{lab} ({hold:.1f} s after main)", fnum(r["predicted_exit"]),
                         fnum(r["tpred_plain"]), r["switched"], fnum(r["bg_cpu"]), fnum(r["late_share"], 3)])
        for theta in THETAS:
            p, r = run_model(opt_name, mode, theta=theta)
            mrow(opt_name, mode, "theta", p, r)
            variants[(opt_name, mode, "theta", theta)] = r
            rows.append([f"({opt_name}) {mode}", f"theta = {theta * 1000:.0f} ms", fnum(r["predicted_exit"]),
                         fnum(r["tpred_plain"]), r["switched"], fnum(r["bg_cpu"]), fnum(r["late_share"], 3)])
        for theta in (0.001, 0.010, 0.100):
            for k in (1, 2, 4):
                for lmax in (0.1, 0.25, 1.0):
                    p, r = run_model(opt_name, mode, theta=theta, k=k, lmax=lmax, max_ops=0)
                    mrow(opt_name, mode, "sweep14", p, r)
    doc.table(["option, mode", "variant", "predicted exit s (perf timeline)", "Tpred_plain s", "switched",
               "bg CPU s", "late share"], rows)
    w("14's sweep grid (theta x k x Lmax, no ops cap) is in tier00-models.csv as `sweep14`.")

    # -- 4.6: slab bytes
    doc.h("4.6 Slab bytes of the switched units' tier-level objects")
    rows = []
    J["slab"] = {}
    for (opt_name, mode) in sorted(main):
        inp = inputs[(opt_name, mode)]
        objs = read_objects(os.path.join(sess.dir, inp["tagx"]))
        objs0 = read_objects(os.path.join(sess.dir, inp["tag0"]))
        sb = slab_bytes(main[(opt_name, mode)]["switched_units"], objs["unit"])
        rows.append([f"({opt_name}) {mode}", main[(opt_name, mode)]["switched"], sb["objects"],
                     fnum(sb["packed"] / 2 ** 20), fnum(sb["fresh"] / 2 ** 20),
                     fnum(objs0["all_bytes"] / 2 ** 20), fnum(objs["all_bytes"] / 2 ** 20), "1536"])
        J["slab"][f"{opt_name}-{mode}"] = {**sb, "tier0_slab_bytes": objs0["all_bytes"],
                                           "tier_level_run_slab_bytes": objs["all_bytes"]}
    doc.table(["option, mode", "switched units", "with an object row", "packed MiB",
               "fresh-page upper bound MiB", "tier-0 slab in use at exit MiB (-O0 run, all objects)",
               "the tier-level run's slab in use MiB", "default slab MiB"], rows)

    # -- 4.7: -O1
    doc.h("4.7 -O1 as the tier level (D5, information)")
    J["O1"] = {}
    for mode in MODES:
        t1, t2, t0 = f"{mode}-O1-long-perf", f"{mode}-O2-long-perf", f"{mode}-O0-long-perf"
        if not all(have_run(sess, t) for t in (t0, t1, t2)) or checks[mode] is not None:
            w(f"{mode}: not evaluated (a run is missing or the mode's checks failed)")
            continue
        time0, _ = unit_time(sess.samples(t0))
        time1, _ = unit_time(sess.samples(t1))
        time2, _ = unit_time(sess.samples(t2))
        low1 = all_lowerings(os.path.join(sess.dir, t1))
        low2 = all_lowerings(os.path.join(sess.dir, t2))
        both = [u for u in sorted(time0, key=lambda u: -time0[u])
                if u in low1 and u in low2 and low1[u][1] == "demand" and low2[u][1] == "demand"][:1000]
        sp = sum(time1.get(u, 0.0) for u in both) / max(1e-9, sum(time2.get(u, 0.0) for u in both))
        co = sum(low1[u][0] for u in both) / max(1e-9, sum(low2[u][0] for u in both))
        d5 = sp <= 1.05 and co < 0.5
        line = (f"{mode}: over the top {len(both)} units by tier-0 time with demand rows at both levels: "
                f"speed T1/T2 = {sp:.3f} (D5 needs <= 1.05), cost L1/L2 = {co:.3f} (D5 needs < 0.5): "
                f"D5's test {'holds' if d5 else 'does not hold'}; whole-run wall -O1 perf "
                f"{sess.f(t1, 'exit_s'):.2f} s against -O2 perf {sess.f(t2, 'exit_s'):.2f} s")
        J["O1"][mode] = {"units": len(both), "speed_ratio": sp, "cost_ratio": co, "d5_holds": d5,
                         "wall_O1_perf": sess.f(t1, "exit_s")}
        try:
            inp1 = t00_inputs(sess, mode, "O1")
            p = series_params("a", mode)
            r1 = t00_model(inp1, p, facts_bytes(mode))
            line += (f"; Model A with -O1 costs and speeds (k = 2, series parameters): predicted exit "
                     f"{r1['predicted_exit']:.2f} s, switched {r1['switched']}")
            if ("a", mode) in main:
                line += f" (with -O2: {main[('a', mode)]['predicted_exit']:.2f} s)"
            J["O1"][mode]["model_predicted_exit"] = r1["predicted_exit"]
        except NotEvaluated as e:
            line += f"; Model A with -O1: not evaluated ({e})"
        w(line)
        w()

    # -- 4.8: bar-4 baselines
    doc.h("4.8 Bar-4 baselines: lazy -O2 (a) against lazy -O2 on base facts (b)")
    bar4 = {}
    po2 = [p for p in (args.get("peak-o2") or "").split(",") if p]
    pnf = [p for p in (args.get("peak-o2nf") or "").split(",") if p]
    if len(po2) == 2 and len(pnf) == 2:
        s_o2 = peak_ratio(po2[0], po2[1])[0]
        s_nf = peak_ratio(pnf[0], pnf[1])[0]
        wa = [peak_workloads(p) for p in po2]
        wb = [peak_workloads(p) for p in pnf]
        names = sorted(n for n in wa[0] if all(n in x and x[n][0] for x in wa + wb))
        ratio = geomean(((wb[0][n][1] + wb[1][n][1]) / 2) / ((wa[0][n][1] + wa[1][n][1]) / 2) for n in names)
        cross = [peak_ratio(a, b)[0] for a in po2 for b in pnf]
        spread = max(abs(s_o2 - 1), abs(s_nf - 1))
        bar4["jit_core"] = {"ratio": ratio, "workloads": len(names), "o2_r2_over_r1": s_o2,
                            "o2nf_r2_over_r1": s_nf, "spread": spread, "cross": cross}
        w(f"jit-core ({len(names)} workloads, each arm twice, order o2, o2nf, o2nf, o2): geomean O2nf / O2 of "
          f"the per-workload means = **{ratio:.4f}**; the four cross ratios "
          f"{', '.join(f'{c:.4f}' for c in cross)}; spread: O2 second / first {s_o2:.4f}, O2nf second / first "
          f"{s_nf:.4f}, so the pairs' spread is {spread * 100:.2f} %.")
        rows = [[n] + [x[n][1] for x in (wa[0], wb[0], wb[1], wa[1])] +
                [fnum(((wb[0][n][1] + wb[1][n][1]) / 2) / ((wa[0][n][1] + wa[1][n][1]) / 2), 3)] for n in names]
        w()
        doc.table(["workload", "O2 #1 ms", "O2nf #1 ms", "O2nf #2 ms", "O2 #2 ms", "O2nf / O2 (means)"], rows)
    else:
        w("jit-core: not evaluated (needs --peak-o2=<json>,<json> and --peak-o2nf=<json>,<json>)")
    jo2 = [p for p in (args.get("json-o2") or "").split(",") if p]
    jnf = [p for p in (args.get("json-o2nf") or "").split(",") if p]
    if jo2 and jnf:
        a, b = json_pool(jo2), json_pool(jnf)
        spread = max(a["spread"], b["spread"])
        bar4["json_long"] = {"o2": a, "o2nf": b, "ratio": b["median"] / a["median"], "spread": spread}
        w(f"json-long (json=25000, --warmup 262 --runs 10; {len(jo2)} runs per binary, alternating): pooled "
          f"median O2 **{a['median']:.1f} ms** over {a['n']} iterations (run medians "
          f"{', '.join(str(m) for m in a['run_medians'])}; range {a['min']}-{a['max']} ms; spread "
          f"{a['spread'] * 100:.1f} %), O2nf **{b['median']:.1f} ms** over {b['n']} (run medians "
          f"{', '.join(str(m) for m in b['run_medians'])}; range {b['min']}-{b['max']} ms; spread "
          f"{b['spread'] * 100:.1f} %); ratio O2nf / O2 = **{b['median'] / a['median']:.4f}**.")
    else:
        w("json-long: not evaluated (needs --json-o2 and --json-o2nf)")
    J["bar4"] = bar4

    # -- 4.10: D13
    doc.h("4.10 D13: the split facts of tier-1 units")
    d13 = {"decidable": True, "conditions": {}}
    rows = []
    walls_ok = True
    worst_thr = 0.0
    for mode in MODES:
        ta = [f"{mode}-O2-long", f"{mode}-O2-long-r2"]
        tb = [f"{mode}-O2nf-long", f"{mode}-O2nf-long-r2"]
        if not all(have_run(sess, t) for t in ta + tb):
            walls_ok = None
            rows.append([mode] + ["not evaluated (a run is missing)"] + [""] * 8)
            continue
        A = [sess.f(t, "exit_s") for t in ta]
        Bv = [sess.f(t, "exit_s") for t in tb]
        WA, WB = sum(A) / 2, sum(Bv) / 2
        s = max(pair_spread(*A), pair_spread(*Bv))
        thr = max(0.01, 2 * s)
        worst_thr = max(worst_thr, thr)
        ok = WB / WA <= 1 + thr
        if walls_ok is not None:
            walls_ok = walls_ok and ok
        rows.append([mode, fnum(A[0]), fnum(Bv[0]), fnum(Bv[1]), fnum(A[1]), fnum(WA), fnum(WB),
                     f"{pair_spread(*A) * 100:.2f} % / {pair_spread(*Bv) * 100:.2f} %", fnum(WB / WA, 4),
                     f"<= {1 + thr:.4f}: {'yes' if ok else 'no'}"])
        d13["conditions"][f"walls_{mode}"] = {"W_O2": WA, "W_O2nf": WB, "ratio": WB / WA, "threshold": 1 + thr,
                                              "spread": s, "holds": ok, "runs_O2": A, "runs_O2nf": Bv}
    doc.table(["mode", "O2 #1 s", "O2nf #1 s", "O2nf #2 s", "O2 #2 s", "W_O2 s", "W_O2nf s",
               "spread O2 / O2nf", "W_O2nf / W_O2", "(b) costs the long run nothing: 1 + max(1 %, 2 x spread)"],
              rows)
    c2 = None
    if "jit_core" in bar4 and "json_long" in bar4:
        jc, jl = bar4["jit_core"], bar4["json_long"]
        thr_jc = max(0.02, 2 * jc["spread"])
        thr_jl = max(0.02, 2 * jl["spread"])
        worst_thr = max(worst_thr, thr_jc, thr_jl)
        c2 = jc["ratio"] <= 1 + thr_jc and jl["ratio"] <= 1 + thr_jl
        w(f"(b)'s bar-4 losses: jit-core O2nf / O2 {jc['ratio']:.4f} <= {1 + thr_jc:.4f} (1 + max(2 %, 2 x "
          f"{jc['spread'] * 100:.2f} %)): {'yes' if jc['ratio'] <= 1 + thr_jc else 'no'}; json-long "
          f"{jl['ratio']:.4f} <= {1 + thr_jl:.4f} (1 + max(2 %, 2 x {jl['spread'] * 100:.1f} %)): "
          f"{'yes' if jl['ratio'] <= 1 + thr_jl else 'no'}.")
        d13["conditions"]["bar4"] = {"jit_core": jc["ratio"], "jit_core_threshold": 1 + thr_jc,
                                     "json_long": jl["ratio"], "json_long_threshold": 1 + thr_jl, "holds": c2}
    else:
        w("(b)'s bar-4 losses: not evaluated (no bar-4 baselines given).")
    fo = facts.get("opt", {})
    c3 = None
    if fo.get("main_ms") is not None and fo.get("probe_rss_kb") is not None:
        c3 = facts_kb("opt") * 1024 > 0.5 * GIB or fo["main_ms"] > 5000
        w(f"The tier facts are costly (opt mode): RSS at most {facts_kb('opt') / 1024:.0f} MiB > 512 MiB, or build "
          f"{fo['main_ms'] / 1000:.2f} s > 5 s (after main, serial, niced): {'yes' if c3 else 'no'}.")
        d13["conditions"]["facts"] = {"rss_kb": facts_kb("opt"), "ms": fo["main_ms"], "holds": c3}
    else:
        w("The tier facts' cost: not evaluated (the facts rows are missing).")
    if worst_thr > 0.05:
        d13["decidable"] = False
        d13["recommend"] = "a"
        w(f"**D13 not decidable on this session** (a threshold came out at {worst_thr * 100:.1f} %, above 5 %: "
          f"the noise is too large to tell the options apart); (a) is kept.")
    elif None in (walls_ok, c2, c3):
        d13["recommend"] = "a"
        w("**D13: (a) is kept** (a condition could not be evaluated).")
    elif walls_ok and c2 and c3:
        d13["recommend"] = "b"
        w("**D13 changed: recommend (b)**, base-level facts for tier-1 units: all three conditions hold.")
    else:
        d13["recommend"] = "a"
        w(f"**D13 confirmed: (a)**, tier-1 units are extracted with facts built at the tier level. Conditions "
          f"for (b): long runs cost nothing {'holds' if walls_ok else 'fails'}; bar-4 losses small "
          f"{'holds' if c2 else 'fails'}; tier facts costly {'holds' if c3 else 'fails'} (all three are needed).")
    rec = d13["recommend"]
    for mode in MODES:
        ra, rb = main.get(("a", mode)), main.get(("b", mode))
        if ra and rb and ra["mpred"] > 12 * GIB >= rb["mpred"]:
            w(f"Note ({mode}): Mpred under (a) {ra['mpred'] / GIB:.2f} GiB exceeds 12 GiB while (b)'s "
              f"{rb['mpred'] / GIB:.2f} GiB does not (index Part 6, tier split facts cost).")
    J["d13"] = d13

    # -- 4.11: proposals
    doc.h("4.11 Proposals (provisional: theta is the series' value from here on; k is decided by step 01)")
    prop = {"kTierMaxUnitOps": cap}
    if all((rec, m) in main for m in MODES):
        best_ok = None
        tl = []
        for theta in THETAS:
            ex = {m: variants[(rec, m, "theta", theta)]["predicted_exit"] for m in MODES}
            tl.append((theta, ex))
        best = {m: min(ex[m] for _, ex in tl) for m in MODES}
        for theta, ex in tl:
            if all(ex[m] <= 1.01 * best[m] for m in MODES):
                best_ok = theta
        prop["theta_s"] = best_ok
        w("theta: predicted exits at k = 2 under option (" + rec + "): " + "; ".join(
            f"{t * 1000:.0f} ms: dev {ex['dev']:.2f} s, opt {ex['opt']:.2f} s" for t, ex in tl)
          + f". The largest theta within 1 % of the best in both modes: **theta = "
          + (f"{best_ok * 1000:.0f} ms**." if best_ok else "none of the five** (10 ms is kept)."))
        k_prop = 2
        notes = []
        for m in MODES:
            e2 = variants[(rec, m, "k", 2)]["predicted_exit"]
            e3 = variants[(rec, m, "k", k3)]["predicted_exit"]
            notes.append(f"{m}: k = 2 {e2:.2f} s, k = {k3} {e3:.2f} s ({(1 - e3 / e2) * 100:+.2f} %)")
            if e3 < 0.99 * e2:
                k_prop = k3
        prop["k"] = k_prop
        w(f"k: {'; '.join(notes)}. **k = {k_prop}**" + (" (the larger predicts more than 1 % lower in a mode; "
                                                      "step 01 measures it)." if k_prop != 2 else "."))
    else:
        w("theta, k: not evaluated (the recommended option's model is missing in a mode).")
    w(f"kTierMaxUnitOps: **{cap if cap else 'no cap'}** (4.4).")
    if facts.get("opt", {}).get("probe_rss_kb") is not None:
        kb = max(facts_kb(m) for m in MODES)
        prop["kTierFactsBytes_measured"] = kb * 1024
        w(f"kTierFactsBytes (06): the tier facts' RSS is at most {kb / 1024:.0f} MiB (the larger mode, the "
          f"after-main upper bound); the longest single function of the serial build took "
          f"{max(facts[m].get('main_max_fn_ms') or 0 for m in MODES):.2f} ms (06's cancellation interval).")
    J["proposals"] = prop

    # -- 4.9: the bars
    doc.h("4.9 The bars of index Part 5, filled (proposed, D12; the series proceeds with them, the user may change them)")
    bars = {}
    if P2 is not None and P0 is not None and all((rec, m) in main for m in MODES):
        S0 = {m: sess.f(f"{m}-O0-short", "exit_s") for m in MODES if have_run(sess, f"{m}-O0-short")}
        other = "b" if rec == "a" else "a"
        fb = fill_bars(P2, main[(rec, "opt")]["tpred_plain"], P0, main[(rec, "dev")]["tpred_plain"], S0)
        fo2 = (fill_bars(P2, main[(other, "opt")]["tpred_plain"], P0, main[(other, "dev")]["tpred_plain"], S0)
               if all((other, m) in main for m in MODES) else None)
        bars = {"recommended": rec, "P2": P2, "P0": P0, "S0": S0, **fb, "other": fo2,
                "tpred_plain": {f"{o}-{m}": main[(o, m)]["tpred_plain"] for (o, m) in main}}
        rss0 = {m: sess.f(f"{m}-O0-long", "max_rss_kb") for m in MODES}
        bars["rss0_kb"] = rss0
        tp = main[(rec, "opt")]["tpred_plain"]
        td = main[(rec, "dev")]["tpred_plain"]
        rows = [
            ["1 A-opt long", f"T_opt <= min(P2 - 0.5 x (P2 - Tpred_plain), 0.95 x P2); P2 = {P2:.2f} s, "
             f"Tpred_plain = {tp:.2f} s ({(1 - tp / P2) * 100:.1f} % below P2)", f"**{fb['bar1']:.2f} s**",
             f"{fo2['bar1']:.2f} s" if fo2 else "-"],
            ["2 A-dev long", f"T_dev <= min(P0 - 0.5 x (P0 - Tpred_plain), 0.90 x P0); P0 = {P0:.2f} s, "
             f"Tpred_plain = {td:.2f} s ({(1 - td / P0) * 100:.1f} % below P0)", f"**{fb['bar2']:.2f} s**",
             f"{fo2['bar2']:.2f} s" if fo2 else "-"],
            ["3 short", "P_short tiered <= 1.05 x the untiered -O0 run: " + ", ".join(
                f"{m} {S0[m]:.2f} s" for m in S0), "**" + ", ".join(f"{m} {fb['bar3'][m]:.2f} s" for m in S0) + "**",
             "the same"],
        ]
        if "jit_core" in bar4 and "json_long" in bar4:
            jl = bar4["json_long"]
            base_med = jl["o2"]["median"] if rec == "a" else jl["o2nf"]["median"]
            oth_med = jl["o2nf"]["median"] if rec == "a" else jl["o2"]["median"]
            rows.append(["4 steady", "jit-core geomean tiered / lazy -O2 <= 1.10; json-long median <= 1.05 x the "
                         f"lazy -O2 median ({base_med:.1f} ms) of the option's baseline",
                         f"**1.10; {1.05 * base_med:.1f} ms**", f"1.10; {1.05 * oth_med:.1f} ms"])
            bars["bar4_json_ms"] = 1.05 * base_med
        rows.append(["5 memory", "peak RSS <= 12 GiB and <= RSS_0 + 1 GiB: RSS_0 " + ", ".join(
            f"{m} {rss0[m] / 1024 / 1024:.2f} GiB" for m in MODES),
            "**" + ", ".join(f"{m} {min(12.0, rss0[m] / 1024 / 1024 + 1):.2f} GiB" for m in MODES) + "**", "the same"])
        rows.append(["6 correctness", "outputs identical to eco-compiler-boot.mlir "
                     f"({boot[:16]}) in every row", "every P_long run of this session: " + ("yes" if fixed else "NO"),
                     "the same"])
        doc.table(["bar", "formula and inputs", f"under option ({rec}), recommended", f"under option ({other})"], rows)
        w(f"P2 is the first plain opt-O2-long run; with its repeat the mean is "
          + (f"{d13['conditions']['walls_opt']['W_O2']:.2f} s." if "walls_opt" in d13["conditions"] else "not available."))
    else:
        w("not evaluated (a plain run or a model is missing)")
    J["bars"] = bars

    # -- hot lists
    doc.h("Hot lists for step 01")
    keep = os.path.abspath(args["keep"]) if args.get("keep") else None
    if keep:
        os.makedirs(keep, exist_ok=True)
    J["hotlists"] = {}
    for (opt_name, mode) in sorted(main):
        r, inp = main[(opt_name, mode)], inputs[(opt_name, mode)]
        name = f"hotlist-{mode}-{opt_name}.csv"
        units = sorted(r["switched_units"], key=lambda u: (r["queued_at"][u], u))
        path = os.path.join(sess.dir, name)
        with open(path, "w", newline="") as f:
            wr = csv.writer(f, lineterminator="\n")
            wr.writerow(["head", "unit", "ops", "hot_s", "l2_s", "k2_s", "t0_s"])
            for u in units:
                wr.writerow([head_name(inp["log0"], u), u, inp["ops"].get(u, ""), f"{r['queued_at'][u]:.6f}",
                             f"{inp['L2'][u]:.6f}", f"{inp['K2'][u]:.6f}", f"{inp['time0'].get(u, 0.0):.6f}"])
        if keep:
            shutil.copy(path, os.path.join(keep, name))
        J["hotlists"][f"{mode}-{opt_name}"] = {"file": name, "rows": len(units), "sha256": sha256(path, 64),
                                               "plan_hash": inp["log0"].header.get("plan_hash")}
        w(f"{name}: {len(units)} units, plan_hash {inp['log0'].header.get('plan_hash')}, sha256 "
          f"{sha256(path, 64)[:16]}" + (f", copied to {keep}" if keep else ""))

    with open(os.path.join(sess.dir, "tier00.json"), "w") as f:
        json.dump(J, f, indent=1, default=lambda o: None if o == math.inf else str(o))
    if mrows:
        with open(os.path.join(sess.dir, "tier00-models.csv"), "w", newline="") as f:
            wr = csv.DictWriter(f, fieldnames=list(mrows[0]), lineterminator="\n")
            wr.writeheader()
            wr.writerows(mrows)
    w()
    w("#### Verdicts")
    w()
    for k in ("r14-dev", "r14-opt", "a-dev", "a-opt", "b-dev", "b-opt"):
        if k in verdicts:
            w(verdicts[k])
    with open(os.path.join(sess.dir, "tier00-tables.md"), "w") as f:
        f.write("\n".join(doc.lines) + "\n")
    sys.exit(1 if failed else 0)


OPTIONS = {
    "collect": ("hist", "eco-run", "tmp-root", "set", "eco-run-nf", "keep-dev-mlir", "gate"),
    "rules": ("hist", "run", "peak-dev"),
    "tier00": ("hist", "run", "peak-dev", "peak-o2", "peak-o2nf", "json-o2", "json-o2nf", "keep"),
}


def parse_args(argv):
    if not argv or argv[0] not in OPTIONS:
        sys.exit(__doc__)
    args = {"cmd": argv[0]}
    pos = []
    for a in argv[1:]:
        if a == "--force":
            args["force"] = True
        elif a == "--fallback-env" and args["cmd"] == "collect":
            args["fallback-env"] = True
        elif a.startswith("--") and "=" in a:
            k, v = a[2:].split("=", 1)
            if k not in OPTIONS[args["cmd"]]:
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
    elif args["cmd"] == "rules" and ("run" not in args or "peak-dev" not in args or pos):
        sys.exit("eco-run-r14: rules needs --run=<id> and --peak-dev=<id>")
    elif args["cmd"] == "tier00" and ("run" not in args or pos):
        sys.exit("eco-run-r14: tier00 needs --run=<id>")
    return args


def main():
    args = parse_args(sys.argv[1:])
    {"collect": collect, "rules": rules, "tier00": tier00}[args["cmd"]](args)


if __name__ == "__main__":
    main()
