#!/usr/bin/env python3
"""run_cache_test.py: the eco-run object cache end to end (plans/eco-run-jit-13-warm-start-cache.md,
"E2E", JITC_001..003). Run by test/eco-run/run-eco-run-tests.sh.

usage: run_cache_test.py --eco-run <eco-run> --work <dir> --mlir <dir> --tool <eco-run-cache-tool>

--work holds HelloRun.mlir, ArgsRun.mlir, CacheEditA.mlir and CacheEditB.mlir (run-eco-run-tests.sh
makes them); --mlir is test/eco-run/mlir (exit_code.mlir). Each case runs in a fresh directory under
/tmp (removed when it passes) and prints `PASS eco-run/cache-<case>` or
`FAIL eco-run/cache-<case>: <seen>`. Exits with the number of failures (at most 125).

Every run's environment is the caller's without any ECO_RUN_* variable, plus its own
ECO_RUN_CACHE_REPORT file and the case's variables. Every run passes --speculate=off unless the
case says otherwise: with speculation the set of units looked up depends on timing.

Only cases that hold whatever was stored are kept. Stores are written by a detached thread and
dropped at exit (JITC_003), so how much a short run stores depends on host load; the cases that
needed a run to have stored something, a cache to fill ("settle") within a few runs, or the cache to
grow past a size bound (cold-then-warm, the warm-cache and corrupt-entry cases, eviction, ...) were
retired on 2026-12-18. The cache's own behaviour on hits, corrupt entries and eviction is covered by
test/jit/EcoRunCacheTest.cpp, which waits for its writer (waitIdleForTest).
"""
import argparse, os, re, shutil, subprocess, sys, tempfile, threading, time

A = None
FAILURES = 0
NPROC = str(os.cpu_count() or 4)


class Run:
    def __init__(self, rc, out, err, events, report):
        self.rc, self.out, self.err, self.events, self.report = rc, out, err, events, report

    def ev(self, *names):
        return [e for e in self.events if e["event"] in names]

    def lookups(self):
        return self.ev("hit", "miss")

def parse_report(path):
    events = []
    if not os.path.exists(path):
        return events
    with open(path) as f:
        for line in f:
            p = line.rstrip("\n").split("\t")
            if len(p) != 7:
                continue
            events.append(dict(event=p[0], kind=p[1], key=p[2], head=p[3], why=p[4], reason=p[5], ms=p[6]))
    return events


def filt_out(s):
    i = s.find("=== GC Statistics ===")
    if i >= 0:
        s = s[:i]
    return s.rstrip("\n")


class Case:
    def __init__(self, name):
        self.name = name
        self.dir = tempfile.mkdtemp(dir="/tmp", prefix="eco-run-cache-")
        os.chmod(self.dir, 0o700)
        self.n = 0
        self.problems = []

    def path(self, *p):
        return os.path.join(self.dir, *p)

    def run(self, mlir, args=(), cache=None, env=None, spec="off", flags=(), cwd=None, guest=(),
            preexec=None, exe=None, timeout=180):
        self.n += 1
        report = self.path(f"r{self.n}.tsv")
        e = {k: v for k, v in os.environ.items() if not k.startswith("ECO_RUN_")}
        e["ECO_RUN_CACHE_REPORT"] = report
        e.update(env or {})
        # -O2 first: eco-run's default is -O0 (2026-12-18), these cases were written against -O2,
        # and a level in `flags` comes later, so it wins.
        cmd = [exe or A.eco_run, "-O2"]
        if spec == "off":
            cmd.append("--speculate=off")
        cmd += list(flags)
        if cache:
            cmd.append("--cache-dir=" + cache)
        cmd += list(args) + [mlir]
        if guest:
            cmd += ["--"] + list(guest)
        try:
            p = subprocess.run(cmd, env=e, cwd=cwd or self.dir, capture_output=True, timeout=timeout,
                               preexec_fn=preexec)
            rc, out, err = p.returncode, p.stdout.decode(errors="replace"), p.stderr.decode(errors="replace")
        except subprocess.TimeoutExpired:
            rc, out, err = "timeout", "", ""
        return Run(rc, out, err, parse_report(report), report)

    def check(self, cond, why):
        if not cond:
            self.problems.append(why)
        return cond

    def finish(self):
        global FAILURES
        if self.problems:
            FAILURES += 1
            print(f"FAIL eco-run/cache-{self.name}: " + "; ".join(self.problems)[:2000] + f" (dir {self.dir})")
        else:
            print(f"PASS eco-run/cache-{self.name}")
            shutil.rmtree(self.dir, ignore_errors=True)
        sys.stdout.flush()


def W(name):
    return os.path.join(A.work, name)


def entries(cache):
    out = {}
    v1 = os.path.join(cache, "v1")
    if not os.path.isdir(v1):
        return out
    for bid in os.listdir(v1):
        if bid in ("tmp", "last"):
            continue
        for shard in os.listdir(os.path.join(v1, bid)):
            sd = os.path.join(v1, bid, shard)
            if len(shard) != 2 or not os.path.isdir(sd):
                continue
            for f in os.listdir(sd):
                if f.endswith(".o"):
                    out[f[:-2]] = os.path.join(sd, f)
    return out


def tool(*args):
    p = subprocess.run([A.tool] + list(args), capture_output=True)
    return p.returncode, p.stdout.decode(), p.stderr.decode()


def keys_of(run, kinds=("hit", "miss")):
    return {(e["kind"], e["key"]) for e in run.events if e["event"] in kinds}


# ========== Cases ==========

def deterministic_keys():
    c = Case("deterministic-keys")
    a = c.run(W("HelloRun.mlir"), cache=c.path("a"))
    b = c.run(W("HelloRun.mlir"), cache=c.path("b"))
    c.check(keys_of(a) and keys_of(a) == keys_of(b), "two cold runs looked up different keys")
    t1 = c.run(W("HelloRun.mlir"), cache=c.path("t1"), flags=["--jit-threads=1"])
    t8 = c.run(W("HelloRun.mlir"), cache=c.path("t8"), flags=["--jit-threads=8"])
    c.check(keys_of(t1) == keys_of(t8) == keys_of(a), "--jit-threads changed the keys")
    s1 = c.run(W("HelloRun.mlir"), cache=c.path("s1"), spec="default")
    s2 = c.run(W("HelloRun.mlir"), cache=c.path("s2"), spec="default")
    m1 = {(e["kind"], e["head"]): e["key"] for e in s1.lookups()}
    m2 = {(e["kind"], e["head"]): e["key"] for e in s2.lookups()}
    bad = [h for h in m1 if h in m2 and m1[h] != m2[h]]
    c.check(m1 and not bad, f"speculative runs: heads with two keys {bad[:3]}")
    allm = {(e["kind"], e["head"]): e["key"] for e in a.lookups()}
    bad = [h for h in m1 if h in allm and allm[h] != m1[h]]
    c.check(not bad, f"speculation changed keys {bad[:3]}")
    c.finish()


def bypass():
    c = Case("bypass")
    cache = c.path("c")
    r = c.run(os.path.join(A.mlir, "exit_code.mlir"), cache=cache, env={"ECO_PAP_HISTO": ""})
    off = r.ev("off")
    c.check(r.rc == 37, f"rc {r.rc}")
    c.check(off and "ECO_PAP_HISTO" in off[0]["reason"], f"off lines {off}")
    c.check(not entries(cache), "an entry was written")
    c.finish()


def build_id():
    c = Case("build-id")
    r = c.run(os.path.join(A.mlir, "exit_code.mlir"), flags=["--verbose"])
    m = re.search(r"eco-run: cache: build id ([0-9a-f]+)", r.err)
    p = subprocess.run(["readelf", "-n", A.eco_run], capture_output=True, text=True)
    m2 = re.search(r"Build ID: ([0-9a-f]+)", p.stdout)
    c.check(m and len(m.group(1)) == 40 and m2 and m.group(1) == m2.group(1),
            f"verbose {m and m.group(1)}, readelf {m2 and m2.group(1)}")
    c.finish()


def unit_log_rows(prefix):
    rows = [l.rstrip("\n").split(",") for l in open(prefix + ".events.csv") if not l.startswith("#")][1:]
    fn = {int(l.split(",")[0]): l.split(",")[1] for l in list(open(prefix + ".functions.csv"))[1:]}
    plan = {}
    for l in open(prefix + ".plan.csv"):
        if l.startswith("#") or l.startswith("unit,"):
            continue
        f = l.rstrip("\n").split(",")
        plan[int(f[0])] = [int(x) for x in f[2].split()]
    head = lambda u: fn[plan[u][0]]
    return rows, head


def speculation_store_after_link(case_dir_cache=None):
    c = Case("speculation-store-after-link")
    cache = c._cache = c.path("c")
    a = W("CacheEditA.mlir")
    ul = c.path("ul")
    r = c.run(a, cache=cache, spec="default", flags=["--speculate=plan", "--jit-threads=" + NPROC],
              env={"ECO_JIT_UNIT_MAX_OPS": "0", "ECO_RUN_UNIT_LOG": ul}, guest=["a", "b"])
    c.check(r.rc == 0 and filt_out(r.out) == "259 1002", f"rc {r.rc} out {filt_out(r.out)!r}")
    seen_linked_miss = set()
    for e in r.events:
        if e["event"] == "linked" and e["reason"] == "miss":
            seen_linked_miss.add(e["key"])
        if e["event"] == "store":
            c.check(e["key"] in seen_linked_miss, f"store of {e['head']} without an earlier linked miss")
    rows, head = unit_log_rows(ul)
    ran = {head(int(x[0])) for x in rows if len(x) > 1 and (x[1] == "start" or x[1].startswith("call:"))}
    spec_only = {head(int(x[0])) for x in rows if len(x) > 1 and x[1] == "spec"} - ran
    linked = {e["head"] for e in r.ev("linked") if e["kind"] == "code"}
    c.check(linked == ran, f"linked heads differ from called units: {sorted(linked ^ ran)[:5]}")
    stored = {e["head"] for e in r.ev("store")}
    c.check(not (stored & spec_only), "a never-called unit was stored")
    print(f"  speculation-store-after-link: {len(spec_only)} units lowered by speculation only, none stored")
    c.finish()
    return c


def racing_processes():
    c = Case("racing-processes")
    cache = c.path("c")
    e = {k: v for k, v in os.environ.items() if not k.startswith("ECO_RUN_")}
    t0 = time.time()
    procs = [subprocess.Popen([A.eco_run, "-O2", "--cache-dir=" + cache, W("HelloRun.mlir")], env=e,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) for _ in range(6)]
    # communicate() drains both pipes while waiting: a child blocked on a full pipe never deadlocks.
    outs = []
    for p in procs:
        out, _ = p.communicate(timeout=300)
        outs.append((p.returncode, filt_out(out.decode())))
    c.check(len(set(outs)) == 1 and outs[0][0] == 0, f"outputs {set(outs)}")
    rc, out, _ = tool("verify", cache)
    c.check(rc == 0 and out.startswith("ok"), "verify: " + out[:300])
    c.finish()


def input_rewritten_during_runs():
    c = Case("input-rewritten-during-runs")
    cache = c.path("c")
    a = open(os.path.join(A.mlir, "exit_code.mlir")).read()
    b = a.replace("37 : i32", "38 : i32")
    inp = c.path("in.mlir")
    open(inp, "w").write(a)
    stop = threading.Event()

    def writer():
        k = 0
        while not stop.is_set():
            k += 1
            tmp = inp + ".tmp"
            open(tmp, "w").write(b if k % 2 else a)
            os.replace(tmp, inp)
            time.sleep(0.01)
    t = threading.Thread(target=writer)
    t.start()
    rcs = [c.run(inp, cache=cache, flags=["-O2"]).rc for _ in range(10)]
    stop.set()
    t.join()
    c.check(all(rc in (37, 38) for rc in rcs), f"statuses {rcs}")
    open(inp, "w").write(a)
    r37 = c.run(inp, cache=cache, flags=["-O2"]).rc
    open(inp, "w").write(b)
    r38 = c.run(inp, cache=cache, flags=["-O2"]).rc
    c.check(r37 == 37 and r38 == 38, f"after: {r37} {r38}")
    c.finish()


EVICT_INPUTS = ("HelloRun.mlir", "ArgsRun.mlir", "CacheEditA.mlir")


def evict_while_running():
    c = Case("evict-while-running")
    cache = c.path("c")
    e = {k: v for k, v in os.environ.items() if not k.startswith("ECO_RUN_")}
    e.update({"ECO_RUN_CACHE_MAX_SIZE": "1M", "ECO_JIT_UNIT_MAX_OPS": "0"})
    bad = []
    reports = []

    def worker(w):
        for i in range(10):
            rep = c.path(f"w{w}-{i}.tsv")
            reports.append(rep)
            env = dict(e, ECO_RUN_CACHE_REPORT=rep)
            name = EVICT_INPUTS[(w + i) % 3]
            p = subprocess.run([A.eco_run, "-O2", "--speculate=off", "--cache-dir=" + cache, W(name)] +
                               (["--", "a", "b"] if name.startswith("CacheEdit") else []),
                               env=env, capture_output=True)
            out = filt_out(p.stdout.decode())
            if p.returncode != 0 or (name.startswith("CacheEdit") and out != "259 1002") or \
                    (name == "HelloRun.mlir" and out != "Hello from eco-run"):
                bad.append(f"{name}: rc {p.returncode} out {out[:60]!r}")
    ts = [threading.Thread(target=worker, args=(w,)) for w in range(4)]
    for t in ts:
        t.start()
    for t in ts:
        t.join()
    c.check(not bad, "; ".join(bad[:3]))
    allowed = {"hit", "miss", "linked", "store", "evict", "prefetch", "exit"}
    kinds = set()
    for rep in reports:
        kinds |= {ev["event"] for ev in parse_report(rep)}
    c.check(kinds <= allowed, f"unexpected events {sorted(kinds - allowed)}")
    c.finish()


def file_size_limit():
    import resource
    c = Case("file-size-limit")
    cache = c.path("c")

    def limit():
        resource.setrlimit(resource.RLIMIT_FSIZE, (1024, 1024))
    r = c.run(W("HelloRun.mlir"), cache=cache, preexec=limit)
    c.check(r.rc == 0 and filt_out(r.out) == "Hello from eco-run", f"rc {r.rc} out {r.out[:80]!r}")
    c.check(r.ev("store-failed"), "no store-failed line")
    # Entries that fit under the limit may be stored; every one is whole and verifies.
    big = [p for p in entries(cache).values() if os.path.getsize(p) > 1024]
    c.check(not big, f"{len(big)} entries above the limit")
    rc, out, _ = tool("verify", cache)
    c.check(not entries(cache) or (rc == 0 and out.startswith("ok")), "verify: " + out[:200])
    c.finish()


def no_cache_dir():
    c = Case("no-cache-dir")
    home, cwd = c.path("home"), c.path("cwd")
    os.makedirs(home)
    os.makedirs(cwd)
    r = c.run(W("HelloRun.mlir"), env={"HOME": home}, cwd=cwd)
    c.check(r.rc == 0 and r.ev("off"), "no off line")
    c.check(not os.listdir(home) and not os.listdir(cwd), "a file was created")
    c.finish()


def off_switch():
    c = Case("off-switch")
    e = c.path("e")
    r = c.run(os.path.join(A.mlir, "exit_code.mlir"), cache=e, env={"ECO_RUN_CACHE": "0"})
    c.check(r.rc == 37 and r.ev("off") and r.ev("off")[0]["reason"] == "ECO_RUN_CACHE=0", f"{r.ev('off')}")
    c.check(not os.path.exists(e), "the directory was created")
    c.finish()


CASES = [deterministic_keys, bypass, build_id, speculation_store_after_link, racing_processes,
         input_rewritten_during_runs, evict_while_running, file_size_limit, no_cache_dir, off_switch]


def main():
    global A
    ap = argparse.ArgumentParser()
    ap.add_argument("--eco-run", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--mlir", required=True)
    ap.add_argument("--tool", required=True)
    ap.add_argument("--only", default="")
    A = ap.parse_args()
    for case in CASES:
        name = case.__name__.replace("_", "-")
        if A.only and name not in A.only.split(","):
            continue
        try:
            case()
        except Exception as e:   # a crash of the script is that case's failure
            global FAILURES
            FAILURES += 1
            print(f"FAIL eco-run/cache-{name}: script error {type(e).__name__}: {e}")
    return min(FAILURES, 125)


if __name__ == "__main__":
    sys.exit(main())
