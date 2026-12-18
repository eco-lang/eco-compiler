#!/usr/bin/env python3
"""spec-predict-startup.py: the D3 start-up probes and the E3 compiler jobs of the spec-predict loop
(benchmarks/spec-predict-loop.md). Adapted from the bounded-speculation round's startup.py
(/tmp/ecorun/bound/bin/startup.py, which made the D3 baseline rows): same commands, flags,
repetitions and columns; the paths are the loop's fixed inputs; outputs are checked.

usage: spec-predict-startup.py <id> <eco-run> <row-spec> ...
  row-spec  <program>/<probe>:<mode>:lazy[:<extra eco-run flags, comma separated>]
            hello/run, bench/list, bench/ep1 (D3; modes dev and opt as the baseline),
            compiler/make-hello, compiler/make-bench (E3; mode opt)
  Writes $RAW_ROOT/<id>/startup.csv (one row per row-spec) and raw files under $RAW_ROOT/<id>/st/.

Every eco-run run: --report-lowering --no-cache -O0 (dev) or -O2 (opt; explicit since eco-run's
default became -O0, 2026-12-18) --program-name=<name>, with
ECO_LOWERING_STATS_CSV. Timing: one run; if it took under 10 s, 4 more and the median (by wall;
first output = median of the runs; report columns from the median-wall run). Before each row:
wait for a 1-minute load below 1.5 (recorded, with the load at the end of the row).
Peak RSS from /usr/bin/time -f %M. Output digest: stdout with the GC statistics block removed
(Bench work probes: only the workload/size/check columns), plus the created file's sha256.

Loop additions: each process has a time limit (LIMIT_S below; the row fails when it is passed);
a non-zero exit, a missing output file or a digest that differs from the expected one in
$KEEP/expected-digests.txt fails the row (exit 1) after the row is written. The compiler jobs
(class work-large) also write a unit log (ECO_RUN_UNIT_LOG; the baseline D3 rows had none, so the
short probes do not) and add its accounting (spec-predict-ulog.py) to the row.
SPEC_RECORD_EXPECTED=1 (loop setup only) records a missing expected digest instead of failing.
"""
import csv, hashlib, os, re, selectors, shutil, statistics, subprocess, sys, time

KEEP = "/home/dev/ecorun-keep/predloop-inputs"
ID = sys.argv[1]
F = f"/tmp/ecorun/predloop/{ID}"
FM = KEEP
W = "/work"
ECO_RUN = sys.argv[2]
BK = f"{W}/build/compiler/build-kernel"
LIMIT_S = {"short": 60, "work-small": 120, "work-large": 900}
FAILS = []
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import importlib.util
_spec = importlib.util.spec_from_file_location("ulog", os.path.join(os.path.dirname(os.path.abspath(__file__)), "spec-predict-ulog.py"))
ulog = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ulog)
SYS = f"eco/system={W}/system-kernel"
EXP = f"eco/experimental={W}/experimental-kernel"
MLIR = {("hello", "dev"): f"{FM}/hello-dev.mlir", ("hello", "opt"): f"{FM}/hello-opt.mlir",
        ("bench", "dev"): f"{FM}/bench-dev.mlir", ("bench", "opt"): f"{FM}/bench-opt.mlir",
        ("compiler", "opt"): f"{FM}/compiler.mlir"}
NAME = {"hello": "hello", "bench": "bench", "compiler": "eco"}
REPEAT_UNDER_S, REPS = 10.0, 5
# probe: (class, args, expect bytes or None (first byte), stream, cwd kind, output file or None)
PROBES = {
    "hello/run": ("short", [], b"Hello World!", "out", None, None),
    "bench/list": ("short", ["--list"], b"fib", "out", None, None),
    "bench/ep1": ("work-small", ["expr-parser", "--warmup", "0", "--runs", "1"], b"expr-parser", "out", None, None),
    "compiler/version": ("short", ["--version"], b".", "out", None, None),
    "compiler/help": ("short", ["--help"], b"Hi,", "err", None, None),
    "compiler/make-hello": ("work-large", ["make", "--optimize", "src/Hello.elm", "--builddir=fin-mh",
                                           "--output={tmp}/cm.mlir", "--local-package", SYS,
                                           "--local-package", EXP], None, "out", "hello", "{tmp}/cm.mlir"),
    "compiler/make-bench": ("work-large", ["make", "--optimize", "src/Bench.elm", "--builddir=fin-mb",
                                           "--output={tmp}/mb.mlir", "--local-package", SYS,
                                           "--local-package", EXP], None, "out", "bench", "{tmp}/mb.mlir"),
    "compiler/self": ("work-large", ["make", "--optimize", "--kernel-package", "eco/compiler",
                                     "--local-package", f"eco/kernel={W}/eco-kernel", "--local-package", SYS,
                                     "--builddir=fin-self", "--output={tmp}/self.mlir",
                                     f"{W}/compiler/src/Terminal/Main.elm"], None, "out", "bk", "{tmp}/self.mlir"),
}
ROWS = {  # report row -> (seconds column, calls column)
    "eco-run: process start to guest main": ("to_main_s", None),
    "eco-run: process start to exit report": ("report_exit_s", None),
    "eco-run: units": (None, "plan_units"), "eco-run: functions": (None, "plan_fns"), "eco-run: ops": (None, "plan_ops"),
    "eco-run: units lowered before main": ("unit_cpu_main_s", "units_main"),
    "eco-run: ops lowered before main": (None, "ops_main"),
    "eco-run: units lowered after main": ("unit_cpu_after_s", "units_after"),
    "eco-run: ops lowered after main": (None, "ops_after"),
    "eco-run: lazy pauses": ("pause_s", "pauses"),
    "eco-run: lazy pauses before main": ("pause_main_s", "pauses_main"),
    "eco-run: longest lazy pause": ("pause_max_s", None),
    "eco-run: compile threads": (None, "jit_threads"), "eco-run: lazy": (None, "lazy"),
    "eco-run: speculation": (None, "speculate"),
    "eco-run: speculative units lowered": ("spec_cpu_s", "spec_units"),
    "eco-run: speculative units used": (None, "spec_used"),
    "eco-run: speculative units unused": ("spec_unused_s", "spec_unused"),
    "eco-run: speculation exit wait": ("exit_wait_s", None),
}
TOP = {"MLIR parse + verify": "parse_s", "MLIR lowering pipeline": "mlir_pipeline_s", "JIT unit plan": "plan_s",
       "JIT link + load": "link_s", "Runtime start": "start_s",
       "Link (clang++ driver)": "aot_link_s", "Link (system ld)": "aot_link_s"}
COLS = ["program", "probe", "class", "mode", "engine", "flags", "mlir_sha16", "reps", "load_start", "load_end",
        "rc", "first_output_s", "exit_s", "rss_kb", "backend_wall_s", "backend_rss_kb", "parse_s",
        "mlir_pipeline_s", "plan_s", "link_s", "start_s", "aot_link_s", "llvm_backend_s", "part_cpu_s",
        "to_main_s", "report_exit_s", "plan_units", "plan_fns", "plan_ops", "units_main", "ops_main",
        "unit_cpu_main_s", "units_after", "ops_after", "unit_cpu_after_s", "pauses", "pause_s", "pause_max_s",
        "pauses_main", "pause_main_s", "jit_threads", "lazy", "speculate", "spec_units", "spec_used",
        "spec_unused", "spec_cpu_s", "spec_unused_s", "exit_wait_s", "out_sha16", "err_sha16", "file_sha16",
        "walls", "tag", "erun_sha16", "llvm_assertions", "plan_units_log", "first_called", "run_s",
        "last_call_s", "spec_jobs_log", "spec_used_log", "spec_unused_log", "spec_cpu_log_s", "spec_waste_log_s",
        "lazy_calls", "spec_end_s", "check"]


def load():
    return float(open("/proc/loadavg").read().split()[0])


def wait_idle():
    t0 = time.time()
    nxt = 0
    while load() >= 1.5:
        if time.time() - t0 >= nxt:
            print(f"   gate: load {load()}, waiting for < 1.5 ({time.time() - t0:.0f} s)", flush=True)
            nxt += 60
        if time.time() - t0 > 1800:
            sys.exit("spec-predict-startup: FAIL: load stayed >= 1.5 for 1800 s")
        time.sleep(10)
    return load()


def sha16(b):
    return hashlib.sha256(b).hexdigest()[:16]


def filt_out(b, probe):
    t = b.decode(errors="replace")
    i = t.find("=== GC Statistics ===")
    if i >= 0:
        t = t[:i]
    t = t.rstrip()
    # The compiler jobs print their --output path, which holds the row's id: digest it as {tmp}
    # (fix of 2026-12-17, protocol change log).
    t = t.replace(f"{F}/work/run", "{tmp}")
    if probe == "bench/ep1":   # Bench prints its times: keep workload, size, check (06's out_filter)
        keep = []
        for line in t.split("\n"):
            p = line.split()
            if len(p) >= 6 and p[2] in ("ok", "FAIL", "fail"):
                keep.append(" ".join(p[:3]))
            elif not line.startswith("warmup"):
                keep.append(line.rstrip())
        t = "\n".join(keep)
    return t.encode()


def filt_err(b):
    t = b.decode(errors="replace")
    for m in ("[gc-stats]", "\n=== eco-run lowering stats ===", "=== eco-run lowering stats ===",
              "\n=== GC Statistics ==="):
        i = t.find(m)
        if i >= 0:
            t = t[:i]
    return t.rstrip().encode()


def timed(cmd, cwd, env, tag, expect, stream, limit):
    rssf = f"{F}/st/{tag}.rss"
    out, err = bytearray(), bytearray()
    watch = out if stream == "out" else err
    t0 = time.perf_counter()
    p = subprocess.Popen(["/usr/bin/time", "-f", "%M", "-o", rssf] + cmd, cwd=cwd, env=env,
                         stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    sel = selectors.DefaultSelector()
    sel.register(p.stdout, selectors.EVENT_READ, out)
    sel.register(p.stderr, selectors.EVENT_READ, err)
    first = None
    killed = False
    while sel.get_map():
        if not killed and time.perf_counter() - t0 > limit:
            p.kill()          # /usr/bin/time: its child is orphaned; kill the group below
            subprocess.run(["pkill", "-KILL", "-P", str(p.pid)])
            killed = True
        for key, _ in sel.select(timeout=1.0):
            chunk = os.read(key.fileobj.fileno(), 1 << 16)
            if not chunk:
                sel.unregister(key.fileobj)
                continue
            key.data.extend(chunk)
            if key.data is watch and first is None and (expect is None or expect in watch):
                first = time.perf_counter() - t0
    rc = p.wait()
    wall = time.perf_counter() - t0
    open(f"{F}/st/{tag}.out", "wb").write(out)
    open(f"{F}/st/{tag}.err", "wb").write(err)
    try:
        rss = int(open(rssf).read().strip().splitlines()[-1])
    except Exception:
        rss = None
    if killed:
        print(f"   {tag}: TIME LIMIT {limit} s passed, killed", flush=True)
        rc = "timeout"
    return dict(first=first, wall=wall, rss=rss, rc=rc, out=bytes(out), err=bytes(err))


def report(path):
    c = {}
    if not os.path.exists(path):
        return c
    backend, part, seen_b, seen_p = 0.0, 0.0, False, False
    for r in csv.reader(open(path)):
        if len(r) < 4 or r[0] != "phase":
            continue
        name, secs, calls = r[1], float(r[2] or 0), int(r[3] or 0)
        if re.match(r"^  partition .* \(sum over workers\)$", name):
            part += secs; seen_p = True
        elif name.startswith(" "):
            continue
        elif name in TOP:
            c[TOP[name]] = c.get(TOP[name], 0.0) + secs
        elif name in ROWS:
            s, k = ROWS[name]
            if s:
                c[s] = secs
            if k:
                c[k] = calls
        elif name.startswith("eco-run: "):
            continue
        else:
            backend += secs; seen_b = True
    if seen_b:
        c["llvm_backend_s"] = backend
    if seen_p:
        c["part_cpu_s"] = part
    return c


def reps(tag, mk, cwd, env, expect, stream, limit, before=None, after=None):
    """mk(i) -> (cmd, stats csv path, extra env). Returns (median run, its report, n, runs)."""
    runs = []
    for i in range(REPS):
        if before:
            before()
        cmd, st, extra = mk(i)
        if st and os.path.exists(st):
            os.remove(st)
        e = dict(env, **extra)
        if st:
            e["ECO_LOWERING_STATS_CSV"] = st
        r = timed(cmd, cwd, e, f"{tag}.{i}", expect, stream, limit)
        r["st"] = st
        r["i"] = i
        r["file_sha"] = after() if after else None
        runs.append(r)
        if runs[0]["wall"] >= REPEAT_UNDER_S or r["rc"] != runs[0]["rc"] or r["rc"] != 0:
            break
    order = sorted(range(len(runs)), key=lambda i: runs[i]["wall"])
    mid = runs[order[len(order) // 2]]
    firsts = [r["first"] for r in runs if r["first"] is not None]
    mid = dict(mid, first=statistics.median(firsts) if len(firsts) == len(runs) else None)
    return mid, report(mid["st"]) if mid["st"] else {}, len(runs), runs


ECO_HOME = "/tmp/eco-home-work"


def base_env():
    return {"HOME": os.environ["HOME"], "PATH": "/usr/bin:/bin", "LANG": "C.UTF-8", "ECO_HOME": ECO_HOME}


def touch_registries():
    for ver in os.listdir(ECO_HOME):
        p = os.path.join(ECO_HOME, ver, "packages", "registry.dat")
        if os.path.exists(p):
            os.utime(p)


def expected():
    d = {}
    p = f"{KEEP}/expected-digests.txt"
    if os.path.exists(p):
        for line in open(p):
            if line.strip() and not line.startswith("#"):
                k, o, f = line.split()
                d[k] = (o, f)
    return d


def check(row, key):
    """Compares the row's digests with the expected ones; records a missing entry in setup only."""
    if row["rc"] != 0:
        return f"rc={row['rc']}"
    if row.get("file_sha16") == "missing":
        return "output file missing"
    got = (row["out_sha16"], row.get("file_sha16") or "-")
    exp = expected().get(key)
    if exp is None:
        if os.environ.get("SPEC_RECORD_EXPECTED") == "1":
            with open(f"{KEEP}/expected-digests.txt", "a") as fh:
                fh.write(f"{key} {got[0]} {got[1]}\n")
            return "recorded"
        return f"no expected digest for {key} in {KEEP}/expected-digests.txt"
    if got != exp:
        return f"OUTPUT DIFFERS: {got} expected {exp}"
    return "ok"


def main():
    out_csv = f"{F}/startup.csv"
    os.makedirs(f"{F}/st", exist_ok=True)
    if not os.access(ECO_RUN, os.X_OK):
        sys.exit(f"spec-predict-startup: FAIL: eco-run '{ECO_RUN}' is not executable")
    erun_sha = sha16(open(ECO_RUN, "rb").read())
    asserts = subprocess.run(["/opt/llvm-mlir/bin/llvm-config", "--assertion-mode"], capture_output=True,
                             text=True).stdout.strip()
    new = not os.path.exists(out_csv)
    fh = open(out_csv, "a", newline="")
    cw = csv.DictWriter(fh, fieldnames=COLS, extrasaction="ignore")
    if new:
        cw.writeheader()

    def w(row):
        cw.writerow(row)
        fh.flush()
        print("   " + " ".join(f"{k}={row[k]:.3f}" if isinstance(row.get(k), float) else f"{k}={row.get(k)}"
                       for k in ("program", "probe", "mode", "flags", "reps", "rc", "load_start",
                                 "load_end", "to_main_s", "first_output_s", "exit_s", "rss_kb", "spec_units",
                                 "spec_unused", "spec_cpu_s", "spec_unused_s", "pause_s", "first_called",
                                 "out_sha16", "file_sha16", "check") if row.get(k) is not None),
              flush=True)

    for spec in sys.argv[3:]:
        parts = spec.split(":")
        pp, mode, engine = parts[0], parts[1], parts[2]
        if engine != "lazy":
            sys.exit("spec-predict-startup: only the lazy engine (eco-run) is measured in this loop")
        extra = [x for x in (parts[3].split(",") if len(parts) > 3 else []) if x]
        program = pp.split("/")[0]
        cls, args, expect, stream, cwdk, ofile = PROBES[pp]
        limit = LIMIT_S[cls]
        tmp = f"{F}/work/run"
        os.makedirs(tmp, exist_ok=True)
        args = [a.replace("{tmp}", tmp) for a in args]
        ofile = ofile.replace("{tmp}", tmp) if ofile else None
        if cwdk in ("hello", "bench"):
            # A fresh copy of the fixed project for every row (its eco-stuff is deleted before each run).
            cwd = f"{F}/work/{cwdk}-project"
            shutil.rmtree(cwd, ignore_errors=True)
            src = f"{KEEP}/system-example" if cwdk == "hello" else f"{KEEP}/benchmarks"
            os.makedirs(cwd)
            shutil.copy(f"{src}/elm.json", cwd)
            shutil.copytree(f"{src}/src", f"{cwd}/src")
        elif cwdk == "bk":
            cwd = BK
        else:
            cwd = tmp

        def before():
            touch_registries()
            if ofile and os.path.exists(ofile):
                os.remove(ofile)
            if cwdk in ("hello", "bench"):
                shutil.rmtree(f"{cwd}/eco-stuff", ignore_errors=True)
            if cwdk == "bk":
                for v in os.listdir(f"{BK}/eco-stuff"):
                    shutil.rmtree(f"{BK}/eco-stuff/{v}/fin-self", ignore_errors=True)

        def after():
            if not ofile:
                return None
            s = sha16(open(ofile, "rb").read()) if os.path.exists(ofile) else "missing"
            if os.path.exists(ofile):
                os.remove(ofile)
            return s

        mlir = MLIR[(program, mode)]
        tag = f"{pp.replace('/', '-')}.{mode}.{engine}{'.' + '_'.join(x.strip('-') for x in extra) if extra else ''}"
        row0 = dict(program=program, probe=pp.split("/")[1], **{"class": cls}, mode=mode, engine=engine,
                    flags=" ".join(extra), mlir_sha16=sha16(open(mlir, "rb").read()), tag=tag,
                    erun_sha16=erun_sha, llvm_assertions=asserts)
        fl = ["--report-lowering", "--no-cache"] + (["-O0"] if mode == "dev" else ["-O2"]) + extra + \
             [f"--program-name={NAME[program]}"]
        logged = cls == "work-large"

        def mk(i):
            env = {}
            if logged:
                prefix = f"{F}/st/{tag}.{i}.ulog"
                for f_ in os.listdir(f"{F}/st"):
                    if f_.startswith(f"{tag}.{i}.ulog."):
                        os.remove(f"{F}/st/{f_}")
                env["ECO_RUN_UNIT_LOG"] = prefix
            return [ECO_RUN] + fl + [mlir, "--"] + args, f"{F}/st/{tag}.{i}.csv", env

        ls = wait_idle()
        print(f"== {ID} {tag} start {time.strftime('%F %T')} load {ls} limit {limit} s per process", flush=True)
        m, rep, n, runs = reps(tag, mk, cwd, base_env(), expect, stream, limit, before, after)
        row = dict(row0, **rep)
        if cwdk == "bk":
            for v in os.listdir(f"{BK}/eco-stuff"):
                shutil.rmtree(f"{BK}/eco-stuff/{v}/fin-self", ignore_errors=True)
        row.update(reps=n, load_start=ls, load_end=load(), rc=m["rc"], first_output_s=m["first"],
                   exit_s=m["wall"], rss_kb=m["rss"], out_sha16=sha16(filt_out(m["out"], pp)),
                   err_sha16=sha16(filt_err(m["err"])), file_sha16=m["file_sha"],
                   walls=" ".join(f"{r['wall']:.3f}" for r in runs))
        if logged and m["rc"] == 0:
            u = ulog.analyse(f"{F}/st/{tag}.{m['i']}.ulog")
            row.update(plan_units_log=u["plan_units"], first_called=u["first_called"], run_s=u["run_s"],
                       last_call_s=u["last_call_s"], spec_jobs_log=u["spec_jobs"], spec_used_log=u["spec_used"],
                       spec_unused_log=u["spec_unused"], spec_cpu_log_s=u["spec_cpu_s"],
                       spec_waste_log_s=u["spec_waste_s"], lazy_calls=u["lazy_calls"], spec_end_s=u["spec_end_s"])
        # Every run's digest must match, not only the median run's.
        bad = [r for r in runs if r["rc"] != 0 or sha16(filt_out(r["out"], pp)) != row["out_sha16"]
               or r["file_sha"] != row["file_sha16"]]
        row["check"] = check(row, f"{pp}:{mode}") if not bad else f"runs differ or failed: {[r['i'] for r in bad]}"
        w(row)
        if row["check"] not in ("ok", "recorded"):
            FAILS.append(f"{tag}: {row['check']}")
    if FAILS:
        sys.exit("spec-predict-startup: FAIL: " + "; ".join(FAILS))


if __name__ == "__main__":
    main()
