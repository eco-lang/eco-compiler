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
case says otherwise: with speculation the set of units looked up depends on timing. Outputs are
compared, without the GC statistics block and the `eco-run: cache:` lines, with a --no-cache run.
A cache is *settled* when a run's every `linked` line says `hit` (stores may be dropped at exit, so
a fill is repeated, at most 4 runs).
"""
import argparse, os, re, shutil, statistics, subprocess, sys, tempfile, threading, time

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

    def settled(self):
        linked = self.ev("linked")
        return bool(linked) and all(e["reason"] == "hit" for e in linked)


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


def filt_err(s):
    return "\n".join(l for l in s.split("\n")
                     if l and not l.startswith("eco-run: cache:") and not l.startswith("[gc-stats]"))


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

    def reference(self, mlir, **kw):
        kw = dict(kw)
        kw.pop("cache", None)
        return self.run(mlir, flags=list(kw.pop("flags", ())) + ["--no-cache"], **kw)

    def same(self, r, ref, what):
        if r.rc != ref.rc or filt_out(r.out) != filt_out(ref.out) or filt_err(r.err) != filt_err(ref.err):
            self.problems.append(f"{what}: rc {r.rc} vs {ref.rc}, out {filt_out(r.out)[:80]!r} vs "
                                 f"{filt_out(ref.out)[:80]!r}, err {filt_err(r.err)[:200]!r}")
            return False
        return True

    def settle(self, mlir, cache, **kw):
        """Runs until a run is settled (at most 4 runs); returns the runs."""
        runs = []
        for _ in range(4):
            r = self.run(mlir, cache=cache, **kw)
            runs.append(r)
            if r.settled():
                return runs
        self.problems.append("cache did not settle")
        return runs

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


def record_key_lines(cache):
    """The engine key text of the cache's last-run record (one program per cache), as lines."""
    last = os.path.join(cache, "v1", "last")
    runs = [f for f in os.listdir(last) if f.endswith(".run")] if os.path.isdir(last) else []
    if len(runs) != 1:
        return []
    lines = open(os.path.join(last, runs[0]), errors="replace").read().split("\n")
    m = re.match(r"key-text-lines=(\d+)$", lines[2]) if len(lines) > 2 else None
    return lines[3:3 + int(m.group(1))] if m else []


def key_value(lines, name):
    """The values of the key lines named `name`."""
    return [l.split("=", 1)[1] for l in lines if "=" in l and l.split("=", 1)[0] == name]


def keys_of(run, kinds=("hit", "miss")):
    return {(e["kind"], e["key"]) for e in run.events if e["event"] in kinds}


# ========== Cases ==========

def cold_then_warm():
    c = Case("cold-then-warm")
    for label, flags in (("O0", ["-O0"]), ("O2", ["-O2"]), ("eager", ["--eager"])):
        cache = c.path("c-" + label)
        ref = c.reference(W("HelloRun.mlir"), flags=flags)
        r1 = c.run(W("HelloRun.mlir"), cache=cache, flags=flags)
        c.same(r1, ref, label + " run 1")
        c.check(r1.ev("miss") and r1.ev("store") and not r1.ev("hit"), f"{label}: run 1 has no miss/store or a hit")
        c.settle(W("HelloRun.mlir"), cache, flags=flags)
        r = c.run(W("HelloRun.mlir"), cache=cache, flags=flags)
        c.same(r, ref, label + " warm")
        c.check(r.ev("hit") and not r.ev("miss"), f"{label}: warm run has misses {len(r.ev('miss'))}")
    c.finish()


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


def eager_and_lazy():
    c = Case("eager-and-lazy")
    cache = c.path("c")
    runs = c.settle(W("HelloRun.mlir"), cache)
    lazy = keys_of(runs[-1])
    e = c.run(W("HelloRun.mlir"), cache=cache, flags=["--eager"])
    hits, misses = keys_of(e, ("hit",)), keys_of(e, ("miss",))
    c.check(lazy <= hits, f"eager missed {len(lazy - hits)} keys the lazy run looked up")
    c.check(not (misses & lazy), "eager missed a lazy key")
    c.settle(W("HelloRun.mlir"), cache, flags=["--eager"])
    r = c.run(W("HelloRun.mlir"), cache=cache)
    c.check(r.ev("hit") and not r.ev("miss"), "lazy after eager has misses")
    c.finish()


def edit_reuse():
    c = Case("edit-reuse")
    if not (os.path.exists(W("CacheEditA.mlir")) and os.path.exists(W("CacheEditB.mlir"))):
        c.problems.append("CacheEditA/B.mlir missing")
        return c.finish()
    for level in ("-O0", "-O2"):
        cache = c.path("c" + level)
        ra = c.settle(W("CacheEditA.mlir"), cache, flags=[level], guest=["a", "b"])[-1]
        c.check(filt_out(ra.out) == "259 1002", f"{level}: A printed {filt_out(ra.out)!r}")
        akeys = {e["key"] for e in ra.events if e["event"] in ("hit", "miss")}
        rb = c.run(W("CacheEditB.mlir"), cache=cache, flags=[level], guest=["a", "b"])
        refb = c.reference(W("CacheEditB.mlir"), flags=[level], guest=["a", "b"])
        c.same(rb, refb, level + " B")
        c.check(filt_out(rb.out) == "266 1002", f"{level}: B printed {filt_out(rb.out)!r}")
        misses = rb.ev("miss")
        c.check(all(m["key"] not in akeys for m in misses), f"{level}: a miss key of B was A's")
        if level == "-O0":
            code = [m for m in misses if m["kind"] == "code"]
            c.check(len(misses) == 1 and len(code) == 1,
                    f"-O0: {len(misses)} misses ({[m['head'] for m in misses]})")
            c.check([h for h in rb.ev("hit") if h["kind"] == "data"] and
                    not [m for m in misses if m["kind"] == "data"], "-O0: the data unit missed")
            print(f"  edit-reuse -O0: {len(rb.ev('hit'))} hits, missed {[m['head'] for m in misses]}")
        else:
            c.check(len(rb.ev("hit")) >= 1, "-O2: no hit")
            print(f"  edit-reuse -O2: {len(rb.ev('hit'))} hits, {len(misses)} misses")
    c.finish()


def key_components():
    c = Case("key-components")
    hello = W("HelloRun.mlir")
    cache = c.path("c")
    settled = c.settle(hello, cache)[-1]
    lazy_keys = keys_of(settled)
    base = record_key_lines(cache)
    c.check(key_value(base, "optLevel") == ["2"] and key_value(base, "jit-linker") == ["jitlink"] and
            key_value(base, "dataSliceGlobals") and key_value(base, "dataSliceGlobals") != ["0"],
            f"default key text: optLevel {key_value(base, 'optLevel')}, jit-linker "
            f"{key_value(base, 'jit-linker')}, dataSliceGlobals {key_value(base, 'dataSliceGlobals')}")
    # Each row misses every unit, and the key text the driver built holds the row's real value
    # (13 review K13): the last-run record carries it.
    all_miss = [("-O0", {}, ["-O0"], {"optLevel": "0"}), ("-O3", {}, ["-O3"], {"optLevel": "3"}),
                ("units0", {"ECO_JIT_UNIT_MAX_OPS": "0"}, [], {"unitMaxOps": "0"}),
                ("inline-alloc", {"ECO_INLINE_ALLOC": "0"}, [], {"env:ECO_INLINE_ALLOC": "0"}),
                ("unknown", {"ECO_NEW_UNKNOWN": "1"}, [], {"env:ECO_NEW_UNKNOWN": "1"}),
                ("tls0", {"ECO_JIT_TLS": "0"}, [], {"inline-tls": "0"}),
                # Another linker, which takes the data unit whole (dataSliceGlobals 0).
                ("rtdyld", {"ECO_JIT_LINKER": "rtdyld"}, [], {"jit-linker": "rtdyld", "dataSliceGlobals": "0"})]
    for name, env, flags, want in all_miss:
        r = c.run(hello, cache=cache, env=env, flags=flags)
        c.check(r.rc == 0 and r.ev("miss") and not r.ev("hit"), f"{name}: {len(r.ev('hit'))} hits")
        # The record is written when the writer is idle: a settled run's for certain.
        c.settle(hello, cache, env=env, flags=flags)
        lines = record_key_lines(cache)
        for kname, kval in want.items():
            got = key_value(lines, kname)
            c.check(got == [kval], f"{name}: key line {kname} is {got}, not [{kval!r}]")
    # ECO_CAP_INLINE_LIST names a file the backend reads at each lowering: the cache is off (K3).
    lst = c.path("inline.list")
    open(lst, "w").write("Nothing_x\n")
    r = c.run(hello, cache=cache, env={"ECO_CAP_INLINE_LIST": lst})
    off = r.ev("off")
    c.check(r.rc == 0 and off and "ECO_CAP_INLINE_LIST" in off[0]["reason"] and not r.lookups(),
            f"inline list: off {off}, {len(r.lookups())} lookups")
    other = c.path("other-cwd")
    os.makedirs(other)
    csv = c.path("stats.csv")
    ulog = c.path("ul")
    only_hits = [("gc-exit-major", {"ECO_GC_EXIT_MAJOR": "1"}, [], None, ()),
                 ("walk-check", {"ECO_GC_WALK_CHECK": "1"}, [], None, ()),
                 ("runner-flags", {"ECO_RUNNER_FLAGS": "-O0"}, [], None, ()),
                 ("e2e-dev", {"ECO_E2E_DEV_MODE": "1"}, [], None, ()),
                 ("slab", {"ECO_RUN_CODE_SLAB_MB": "1024"}, [], None, ()),
                 ("threads1", {}, ["--jit-threads=1"], None, ()),
                 ("program-name", {}, ["--program-name=x"], None, ()),
                 ("guest-args", {}, [], None, ("p", "q")),
                 ("cwd", {}, [], other, ()),
                 ("stats-csv", {"ECO_LOWERING_STATS_CSV": csv}, ["--report-lowering"], None, ()),
                 ("unit-log", {"ECO_RUN_UNIT_LOG": ulog}, [], None, ())]
    for name, env, flags, cwd, guest in only_hits:
        r = c.run(hello, cache=cache, env=env, flags=flags, cwd=cwd, guest=guest)
        c.check(r.rc == 0 and r.ev("hit") and not r.ev("miss"), f"{name}: {len(r.ev('miss'))} misses")
    c.check(os.path.exists(csv), "the stats CSV was not written")
    c.check(all(os.path.exists(f"{ulog}.{k}.csv") for k in ("functions", "plan", "events", "code", "objects")),
            "the unit log is incomplete")
    if os.path.exists(ulog + ".events.csv"):
        rows = [l.split(",") for l in open(ulog + ".events.csv") if not l.startswith("#")][1:]
        lowered = [r for r in rows if len(r) > 10 and (r[1].startswith("call:") or r[1] == "start")]
        c.check(lowered and all(r[10] == "hit" for r in lowered), "unit log rows without cache=hit")
    # ECO_JIT_EAGER: every key the lazy run looked up hits; the other units miss.
    r = c.run(hello, cache=cache, env={"ECO_JIT_EAGER": "1"})
    c.check(r.rc == 0 and lazy_keys <= keys_of(r, ("hit",)), "ECO_JIT_EAGER=1 missed a lazy key")
    # Speculation on: no linked miss, and every miss key is absent from the settled cache.
    present = set(entries(cache))
    for name, flags, env in (("spec-default", [], {}), ("spec-plan", ["--speculate=plan", "--jit-threads=" + NPROC], {}),
                             ("spec-refs", [], {"ECO_RUN_SPECULATE": "refs"})):
        r = c.run(hello, cache=cache, spec="default", flags=flags, env=env)
        c.check(r.rc == 0 and not [e for e in r.ev("linked") if e["reason"] == "miss"], f"{name}: a linked miss")
        c.check(all(e["key"] not in present for e in r.ev("miss")), f"{name}: a miss of a stored key")
    c.finish()


def changed_settings():
    c = Case("changed-settings")
    cache = c.path("c")
    c.settle(W("HelloRun.mlir"), cache, flags=["-O0"])
    time.sleep(1.2)
    r = c.run(W("HelloRun.mlir"), cache=cache, flags=["-O2", "--verbose"])
    m = re.search(r"settings changed since the last run of this program: (.*)", r.err)
    c.check(m and "optLevel" in m.group(1).split(", "), f"stderr: {r.err[-500:]!r}")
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


def other_build_id():
    c = Case("other-build-id")
    cache = c.path("c")
    hello = W("HelloRun.mlir")
    c.settle(hello, cache)
    p = subprocess.run(["readelf", "-n", A.eco_run], capture_output=True, text=True)
    old = bytes.fromhex(re.search(r"Build ID: ([0-9a-f]+)", p.stdout).group(1))
    data = open(A.eco_run, "rb").read()
    if data.count(old) != 1:
        c.problems.append(f"the build ID occurs {data.count(old)} times")
        return c.finish()
    new = bytes(b ^ 0x5a for b in old)
    copy = c.path("eco-run-copy")
    open(copy, "wb").write(data.replace(old, new))
    del data
    os.chmod(copy, 0o755)
    r = c.run(hello, cache=cache, exe=copy)
    ids = [d for d in os.listdir(os.path.join(cache, "v1")) if d not in ("tmp", "last")]
    c.check(r.rc == 0 and r.ev("miss") and not r.ev("hit"), "the copy hit an entry of the original")
    c.check(len(ids) == 2 and new.hex() in ids, f"build-id dirs {ids}")
    tree = os.path.join(cache, "v1", old.hex())
    t = time.time() - 1200
    for dirpath, dirs, files in os.walk(tree):
        for f in files + dirs:
            os.utime(os.path.join(dirpath, f), (t, t), follow_symlinks=False)
    os.utime(tree, (t, t))
    gone = False
    for mlir in (os.path.join(A.mlir, "exit_code.mlir"), W("ArgsRun.mlir"), W("CacheEditA.mlir")):
        r = c.run(mlir, cache=cache, exe=copy)
        time.sleep(0.5)
        if not os.path.exists(tree):
            gone = True
            c.check(r.ev("evict"), "no evict line")
            break
    c.check(gone, "the original's tree was not removed")
    os.remove(copy)
    c.finish()


def code_entry(c, run, head=None):
    """(key, path) of a code-unit entry looked up by `run` (of `head`, if given)."""
    for e in run.lookups():
        if e["kind"] == "code" and (head is None or e["head"] == head):
            p = entries(c._cache).get(e["key"])
            if p:
                return e["key"], p
    return None, None


def corrupt_entry():
    c = Case("corrupt-entry")
    cache = c._cache = c.path("c")
    m = os.path.join(A.mlir, "exit_code.mlir")
    r = c.settle(m, cache)[-1]
    key, path = code_entry(c, r)
    b = bytearray(open(path, "rb").read())
    b[130] ^= 0xff
    open(path, "wb").write(b)
    r2 = c.run(m, cache=cache)
    miss = [e for e in r2.ev("miss") if e["key"] == key]
    c.check(r2.rc == 37 and miss and miss[0]["reason"].startswith("rejected:"), f"rc {r2.rc}, {miss}")
    c.check([e for e in r2.ev("linked") if e["key"] == key and e["reason"] == "miss"],
            "the rejected entry's unit was not lowered and linked afresh")
    c.settle(m, cache)
    r3 = c.run(m, cache=cache)
    c.check([e for e in r3.ev("hit") if e["key"] == key], "not stored again")
    c.finish()


def corrupt_header_truncated_empty():
    c = Case("corrupt-header-truncated-empty")
    cache = c._cache = c.path("c")
    m = os.path.join(A.mlir, "exit_code.mlir")
    for how in ("key-byte", "half", "empty"):
        r = c.settle(m, cache)[-1]
        key, path = code_entry(c, r)
        b = bytearray(open(path, "rb").read())
        if how == "key-byte":
            b[16] ^= 1
        elif how == "half":
            b = b[:len(b) // 2]
        else:
            b = b""
        open(path, "wb").write(bytes(b))
        r2 = c.run(m, cache=cache)
        miss = [e for e in r2.ev("miss") if e["key"] == key]
        c.check(r2.rc == 37 and miss and miss[0]["reason"].startswith("rejected:"), f"{how}: rc {r2.rc} {miss}")
    c.finish()


def wrong_mode():
    c = Case("wrong-mode")
    cache = c._cache = c.path("c")
    m = os.path.join(A.mlir, "exit_code.mlir")
    r = c.settle(m, cache)[-1]
    key, path = code_entry(c, r)
    os.chmod(path, 0o666)
    r2 = c.run(m, cache=cache)
    miss = [e for e in r2.ev("miss") if e["key"] == key]
    c.check(miss and miss[0]["reason"] == "rejected:mode", f"0666 entry: {miss}")
    c.settle(m, cache)

    def snapshot():
        return sorted((d, tuple(sorted(f)), os.stat(d).st_mtime_ns) for d, _, f in os.walk(cache))
    os.chmod(cache, 0o777)
    before = snapshot()
    r3 = c.run(m, cache=cache)
    off = r3.ev("off")
    c.check(r3.rc == 37 and off and "not private" in off[0]["reason"], f"0777 dir: {off}")
    c.check(snapshot() == before, "the 0777 directory was changed")
    os.chmod(cache, 0o700)
    r4 = c.run(m, cache=cache)
    c.check(r4.ev("hit") and not r4.ev("off"), "0700 did not restore caching")
    c.finish()


def symlinked_entry():
    c = Case("symlinked-entry")
    cache = c._cache = c.path("c")
    m = os.path.join(A.mlir, "exit_code.mlir")
    r = c.settle(m, cache)[-1]
    key, path = code_entry(c, r)
    copy = c.path("copy.o")
    shutil.copy(path, copy)
    os.remove(path)
    os.symlink(copy, path)
    r2 = c.run(m, cache=cache)
    miss = [e for e in r2.ev("miss") if e["key"] == key]
    c.check(r2.rc == 37 and miss and miss[0]["reason"] == "rejected:symlink", f"{miss}")
    c.check(os.path.exists(copy), "the link's target was removed")
    c.finish()


def facts_bytes(path):
    rc, out, _ = tool("info", path)
    size = int(re.search(r"object-size (\d+)", out).group(1))
    return 128 + size


def verified_entry_fails_to_load():
    c = Case("verified-entry-fails-to-load")
    cache = c._cache = c.path("c")
    m = os.path.join(A.mlir, "exit_code.mlir")
    r = c.settle(m, cache)[-1]
    key, path = code_entry(c, r, "eco_main")
    if not path:
        c.problems.append("no entry of eco_main")
        return c.finish()
    b = bytearray(open(path, "rb").read())
    at = b.find(b"__eco_body.", facts_bytes(path))
    b[at:at + 11] = b"__eco_bodX."
    open(path, "wb").write(b)
    rc, _, err = tool("reseal", path)
    c.check(rc == 0, "reseal: " + err)
    r2 = c.run(m, cache=cache, flags=["--verbose"])
    ev = [(e["event"], e["reason"]) for e in r2.events if e["key"] == key]
    c.check(r2.rc == 37, f"rc {r2.rc}")
    names = [x[0] for x in ev]
    c.check("load-failed" in names and ("linked", "miss") in ev and names.index("load-failed") < names.index("linked"),
            f"events {ev}")
    c.check("failed to load (" in r2.err, "no verbose load-failed line")
    stored = "store" in names
    if not stored:   # dropped at exit: the next run stores it
        c.settle(m, cache)
    r3 = c.run(m, cache=cache)
    c.check([e for e in r3.ev("hit") if e["key"] == key], "the next run did not hit")
    c.finish()


def undefined_eco_symbol(c, path):
    """The first undefined eco_* symbol of the entry's object, or None."""
    data = open(path, "rb").read()
    obj = c.path("obj.o")
    open(obj, "wb").write(data[128:facts_bytes(path)])
    p = subprocess.run(["readelf", "-sW", obj], capture_output=True, text=True)
    for line in p.stdout.splitlines():
        f = line.split()
        if len(f) >= 8 and f[6] == "UND" and f[7].startswith("eco_"):
            return f[7]
    return None


def break_undefined_eco_symbol(c, path):
    """Renames the first undefined eco_* symbol of the entry's object to ecX_* and reseals."""
    data = bytearray(open(path, "rb").read())
    obj_end = facts_bytes(path)
    obj = c.path("obj.o")
    open(obj, "wb").write(data[128:obj_end])
    p = subprocess.run(["readelf", "-sW", obj], capture_output=True, text=True)
    name = None
    for line in p.stdout.splitlines():
        f = line.split()
        if len(f) >= 8 and f[6] == "UND" and f[7].startswith("eco_"):
            name = f[7]
            break
    if not name:
        c.problems.append("no undefined eco_ symbol")
        return None
    needle = b"\0" + name.encode() + b"\0"
    region = bytes(data[128:obj_end])
    if region.count(needle) != 1:
        c.problems.append(f"{name} occurs {region.count(needle)} times")
        return None
    at = 128 + region.find(needle) + 1
    data[at:at + 4] = b"ecX_"
    open(path, "wb").write(data)
    rc, _, err = tool("reseal", path)
    c.check(rc == 0, "reseal: " + err)
    return name


def relink_after_failed_load():
    c = Case("relink-after-failed-load")
    cache = c._cache = c.path("c")
    m = os.path.join(A.mlir, "exit_code.mlir")
    r = c.settle(m, cache)[-1]
    key, path = code_entry(c, r, "eco_main")
    if path and break_undefined_eco_symbol(c, path):
        r2 = c.run(m, cache=cache)
        ev = [(e["event"], e["reason"]) for e in r2.events if e["key"] == key]
        names = [x[0] for x in ev]
        c.check(r2.rc == 37, f"rc {r2.rc}: {r2.err[-300:]}")
        c.check("load-failed" in names and ("linked", "miss") in ev, f"events {ev}")
        c.check("duplicate definition" not in r2.err.lower(), "duplicate definition")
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


def held_entry_fails_to_load():
    c = Case("held-entry-fails-to-load")
    cache = c._cache = c.path("c")
    a = W("CacheEditA.mlir")
    env = {"ECO_JIT_UNIT_MAX_OPS": "0"}
    ul = c.path("ul")
    r = c.settle(a, cache, env=dict(env, ECO_RUN_UNIT_LOG=ul), guest=["a", "b"])[-1]
    rows, head = unit_log_rows(ul)
    calls = [x for x in rows if len(x) > 1 and x[1].startswith("call:")]
    if not calls:
        c.problems.append("no call: row")
        return c.finish()
    # The unit of the last call: row whose object names an eco_ runtime symbol (a unit that
    # calls only other units' slots has none to break).
    target, key, path = None, None, None
    for row in reversed(calls):
        h = head(int(row[0]))
        k, p = code_entry(c, r, h)
        if p and undefined_eco_symbol(c, p):
            target, key, path = h, k, p
            break
    if not path:
        c.problems.append("no called unit with an undefined eco_ symbol")
        return c.finish()
    if not path or not break_undefined_eco_symbol(c, path):
        if not path:
            c.problems.append(f"no entry of {target}")
        return c.finish()
    pristine = c.path("pristine")
    shutil.copytree(cache, pristine, symlinks=True)
    orders = []
    for i in range(5):
        shutil.rmtree(cache)
        shutil.copytree(pristine, cache, symlinks=True)
        ul2 = c.path(f"ul{i}")
        r2 = c.run(a, cache=cache, spec="default", flags=["--speculate=plan", "--jit-threads=" + NPROC],
                   env=dict(env, ECO_RUN_UNIT_LOG=ul2), guest=["a", "b"])
        c.check(r2.rc == 0 and filt_out(r2.out) == "259 1002", f"run {i}: rc {r2.rc} out {filt_out(r2.out)!r}")
        ev = [e["event"] + ":" + e["reason"] for e in r2.events if e["key"] == key and e["event"] in ("load-failed", "linked", "store")]
        c.check(ev and ev[0].startswith("load-failed") and "linked:miss" in ev, f"run {i}: {ev}")
        try:
            rows2, head2 = unit_log_rows(ul2)
            spec = [x[11] for x in rows2 if len(x) > 11 and x[1].startswith("call:") and head2(int(x[0])) == target]
            orders.append(spec[0] if spec else "?")
        except (OSError, KeyError, ValueError, IndexError):
            orders.append("?")
    print(f"  held-entry-fails-to-load: spec column of the call per run: {orders}")
    c.finish()


def wrong_tls_mode_entry():
    """The 12 review's T2: an object lowered with inline TLS (JITLink) placed at the key of a
    RuntimeDyld run's unit must be refused at the link, deleted and lowered afresh, never run."""
    import struct
    c = Case("wrong-tls-mode-entry")
    cache = c._cache = c.path("c")
    hello = W("HelloRun.mlir")
    jl = c.settle(hello, cache)[-1]
    rd = c.settle(hello, cache, env={"ECO_JIT_LINKER": "rtdyld"})[-1]
    ents = entries(cache)
    jl_keys = {e["head"]: e["key"] for e in jl.ev("linked") if e["kind"] == "code"}
    rd_keys = {e["head"]: e["key"] for e in rd.ev("linked") if e["kind"] == "code"}
    target = None
    for head, k in jl_keys.items():
        if head not in rd_keys or k not in ents or rd_keys[head] not in ents:
            continue
        data = open(ents[k], "rb").read()
        osize = facts_bytes(ents[k]) - 128
        obj = c.path("jl.o")
        open(obj, "wb").write(data[128:128 + osize])
        relocs = subprocess.run(["readelf", "-rW", obj], capture_output=True, text=True).stdout
        if "R_X86_64_GOTTPOFF" in relocs:
            target = (head, k, rd_keys[head], data, osize)
            break
    if not target:
        c.problems.append("no unit with a GOTTPOFF relocation in both runs")
        return c.finish()
    head, jk, rk, data, osize = target
    rpath = ents[rk]
    rdata = bytearray(open(rpath, "rb").read())
    payload = data[128:]
    header = bytearray(rdata[:128])
    header[48:56] = struct.pack("<Q", osize)
    header[56:64] = struct.pack("<Q", len(payload) - osize)
    open(rpath, "wb").write(bytes(header) + payload)
    rc, _, err = tool("reseal", rpath)
    c.check(rc == 0, "reseal: " + err)
    r = c.run(hello, cache=cache, env={"ECO_JIT_LINKER": "rtdyld"})
    ev = [(e["event"], e["reason"]) for e in r.events if e["key"] == rk]
    c.check(r.rc == 0 and filt_out(r.out) == "Hello from eco-run", f"rc {r.rc} out {filt_out(r.out)[:80]!r} err {r.err[-300:]!r}")
    c.check(ev and ev[0][0] == "hit" and any(x[0] == "load-failed" and "GOTTPOFF" in x[1] for x in ev)
            and ("linked", "miss") in ev, f"{head}: events {ev}")
    c.finish()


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


def speculation_warm():
    c = Case("speculation-warm")
    cache = c.path("c")
    a = W("CacheEditA.mlir")
    env = {"ECO_JIT_UNIT_MAX_OPS": "0"}
    c.run(a, cache=cache, spec="default", flags=["--speculate=plan", "--jit-threads=" + NPROC], env=env, guest=["a", "b"])
    c.settle(a, cache, env=env, guest=["a", "b"])
    ul = c.path("ul")
    r = c.run(a, cache=cache, spec="default", flags=["--speculate=plan", "--jit-threads=" + NPROC],
              env=dict(env, ECO_RUN_UNIT_LOG=ul), guest=["a", "b"])
    c.check(r.rc == 0 and filt_out(r.out) == "259 1002", f"rc {r.rc}")
    c.check(not r.ev("store"), f"{len(r.ev('store'))} stores")
    c.check(r.ev("linked") and all(e["reason"] == "hit" for e in r.ev("linked")), "a linked miss")
    spec_hits = [e for e in r.ev("hit") if e["why"] == "speculative"]
    c.check(spec_hits, "no speculative hit")
    rows, head = unit_log_rows(ul)
    spec_hit_heads = {e["head"] for e in spec_hits}
    bad = [x for x in rows if len(x) > 11 and x[1] == "spec" and x[11] == "held" and head(int(x[0])) in spec_hit_heads
           and x[10] != "hit"]
    c.check(not bad, f"spec rows of hits without cache=hit: {len(bad)}")
    c.finish()


def delete_input_on_hit():
    c = Case("delete-input-on-hit")
    cache = c.path("c")
    c.settle(W("HelloRun.mlir"), cache)
    inp = c.path("in.mlir")
    shutil.copy(W("HelloRun.mlir"), inp)
    r = c.run(inp, cache=cache, flags=["--delete-input"])
    c.same(r, c.reference(W("HelloRun.mlir")), "delete-input")
    c.check(not os.path.exists(inp) and r.ev("hit"), "the input stayed or nothing hit")
    c.finish()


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


def du(path):
    total = 0
    for d, _, files in os.walk(path):
        for f in files:
            try:
                total += os.lstat(os.path.join(d, f)).st_blocks * 512
            except OSError:
                pass
    return total


def eviction():
    c = Case("eviction")
    cache = c.path("c")
    env = {"ECO_RUN_CACHE_MAX_SIZE": "1M", "ECO_JIT_UNIT_MAX_OPS": "0"}
    evicted = False
    biggest = 0
    for rnd in range(2):
        for name in EVICT_INPUTS:
            for level in ("-O0", "-O2"):
                before = du(cache)
                r = c.run(W(name), cache=cache, env=env, flags=[level])
                ref_rc = 0
                c.check(r.rc == ref_rc, f"{name} {level}: rc {r.rc}")
                evicted |= bool(r.ev("evict"))
                biggest = max(biggest, du(cache) - before)
                time.sleep(0.3)
    total = du(os.path.join(cache, "v1"))
    c.check(evicted, "no evict line")
    c.check(total <= (1 << 20) + biggest + (64 << 10), f"{total} bytes after eviction (one run's growth {biggest})")
    c.finish()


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


def exit_not_delayed():
    c = Case("exit-not-delayed")
    with_cache, without = [], []
    for i in range(5):
        t = time.monotonic()
        c.run(W("HelloRun.mlir"), cache=c.path(f"c{i}"))
        with_cache.append(time.monotonic() - t)
        t = time.monotonic()
        c.run(W("HelloRun.mlir"), flags=["--no-cache"])
        without.append(time.monotonic() - t)
    a, b = statistics.median(with_cache), statistics.median(without)
    print(f"  exit-not-delayed: median {a * 1000:.1f} ms with a fresh cache, {b * 1000:.1f} ms without")
    c.check(a <= b + 0.020, f"{a * 1000:.1f} ms against {b * 1000:.1f} ms")
    c.finish()


def prefetch():
    c = Case("prefetch")
    cache = c.path("c")
    c.settle(W("HelloRun.mlir"), cache)
    time.sleep(0.2)
    last = os.path.join(cache, "v1", "last")
    recs = os.listdir(last)
    want = 0
    if recs:
        want = sum(1 for l in open(os.path.join(last, recs[0])) if re.match(r"^(code|data) [0-9a-f]{64} ", l))
    r = c.run(W("HelloRun.mlir"), cache=cache)
    p = r.ev("prefetch")
    c.check(recs and p and int(p[0]["reason"]) == want, f"record entries {want}, prefetch {p}")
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


def warm_prints_warnings():
    """A hit prints the warnings its unit's lowering printed (13 review K5)."""
    c = Case("warm-prints-warnings")
    cache = c.path("c")
    m = os.path.join(A.mlir, "lowering_warning.mlir")
    ref = c.reference(m)
    c.check(ref.rc == 37 and "eco-run cache fixture warning" in ref.err, f"reference: rc {ref.rc}, {ref.err[-300:]!r}")
    c.settle(m, cache)
    r = c.run(m, cache=cache)
    c.check(r.ev("hit") and not r.ev("miss"), f"warm run: {len(r.ev('miss'))} misses")
    c.same(r, ref, "warm")
    c.finish()


def slab_full_keeps_entries():
    """A link that fails because the code slab is full deletes no entry (13 review K6)."""
    c = Case("slab-full-keeps-entries")
    cache = c.path("c")
    m = os.path.join(A.mlir, "large_constant.mlir")
    c.settle(m, cache)
    before = set(entries(cache))
    r = c.run(m, cache=cache, env={"ECO_RUN_CODE_SLAB_MB": "1"})
    c.check(r.rc != 0 and "JIT code slab full" in r.err, f"1 MiB slab: rc {r.rc}, {r.err[-300:]!r}")
    c.check(r.ev("hit"), "1 MiB slab: nothing hit (the case shows nothing)")
    c.check(not r.ev("load-failed"), f"load-failed lines {r.ev('load-failed')[:2]}")
    c.check(before and set(entries(cache)) == before, "an entry was deleted")
    r2 = c.run(m, cache=cache)
    c.check(r2.rc == 37 and r2.ev("hit") and not r2.ev("miss"), f"next run: rc {r2.rc}, {len(r2.ev('miss'))} misses")
    c.finish()


CASES = [cold_then_warm, deterministic_keys, eager_and_lazy, edit_reuse, key_components, changed_settings,
         bypass, build_id, other_build_id, corrupt_entry, corrupt_header_truncated_empty, wrong_mode,
         symlinked_entry, verified_entry_fails_to_load, relink_after_failed_load, held_entry_fails_to_load,
         wrong_tls_mode_entry,
         speculation_store_after_link, speculation_warm, delete_input_on_hit, racing_processes,
         input_rewritten_during_runs, eviction, evict_while_running, file_size_limit, exit_not_delayed,
         prefetch, no_cache_dir, off_switch, warm_prints_warnings, slab_full_keeps_entries]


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
