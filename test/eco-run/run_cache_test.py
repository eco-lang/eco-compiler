#!/usr/bin/env python3
"""run_cache_test.py: the eco-run object cache end to end (plans/eco-run-jit-13-warm-start-cache.md,
"E2E", JITC_001..003). Run by test/eco-run/run-eco-run-tests.sh.

usage: run_cache_test.py --eco-run <eco-run> --work <dir> --mlir <dir> --tool <eco-run-cache-tool>
                         [--tier-eco-run <eco-run-tiertest>]

--tier-eco-run names the test host of tiering: the tier-warm case then runs it in sync mode, so
every unit is tiered inside its first call and its tier-1 object is queued for storing early.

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
import argparse, glob, os, re, shutil, subprocess, sys, tempfile, threading, time

A = None
FAILURES = 0
NPROC = str(os.cpu_count() or 4)


class Run:
    def __init__(self, rc, out, err, events, report):
        self.rc, self.out, self.err, self.events, self.report = rc, out, err, events, report

    def ev(self, *names):
        return [e for e in self.events if e["event"] in names]

    def lookups(self):
        """The lookups of compiled units and of program items. Those of lowered fragments have no head to tell them
        apart by, and which there are depends on the program items; see `parts`."""
        return [e for e in self.ev("hit", "miss") if not e["kind"].startswith("part-")]

    def parts(self):
        """The lookups of lowered fragments, as a set of kind and key."""
        return {(e["kind"], e["key"]) for e in self.ev("hit", "miss") if e["kind"].startswith("part-")}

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
            preexec=None, exe=None, timeout=180, level="-O2"):
        self.n += 1
        report = self.path(f"r{self.n}.tsv")
        e = {k: v for k, v in os.environ.items() if not k.startswith("ECO_RUN_")}
        e["ECO_RUN_CACHE_REPORT"] = report
        e.update(env or {})
        # -O2 first: eco-run with no level is dev mode, which tiers from -O0 (user ruling U8,
        # 2026-12-20); these cases were written against plain -O2, and a level in `flags` comes
        # later, so it wins. `level=None` sends no level at all: dev mode itself.
        cmd = [exe or A.eco_run] + ([level] if level else [])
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
    c.check(a.parts() and a.parts() == b.parts() == t1.parts() == t8.parts(), "cold runs looked up different fragments")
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
        # Program items (tiering 12, A3) are stored by the serialiser and fragments after the start, not after a link.
        if e["event"] == "store" and not e["kind"].startswith(("program-", "part-")):
            c.check(e["key"] in seen_linked_miss, f"store of {e['head']} without an earlier linked miss")
    rows, head = unit_log_rows(ul)
    ran = {head(int(x[0])) for x in rows if len(x) > 1 and (x[1] == "start" or x[1].startswith("call:"))}
    spec_only = {head(int(x[0])) for x in rows if len(x) > 1 and x[1] == "spec"} - ran
    linked = {e["head"] for e in r.ev("linked") if e["kind"] == "code"}
    c.check(linked == ran, f"linked heads differ from called units: {sorted(linked ^ ran)[:5]}")
    stored = {e["head"] for e in r.ev("store") if not e["kind"].startswith(("program-", "part-"))}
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


# ---------- Tier-1 objects (plans/eco-run-tiering-07-cache.md) ----------

TIER_ENV = {"ECO_RUN_TIER": "on", "ECO_RUN_TIER_HOT_MS": "0"}


def tier_rows(prefix):
    """The unit log's `tier` rows as {head: (cache column, outcome)}."""
    rows, head = unit_log_rows(prefix)
    return {head(int(x[0])): (x[10], x[11]) for x in rows if len(x) > 11 and x[1] == "tier"}


def tier_store_after_publish():
    c = Case("tier-store-after-publish")
    m = W("TierCacheRun.mlir")
    off = c.run(m, flags=["-O0"])
    ul = c.path("ul")
    r = c.run(m, cache=c.path("c"), flags=["-O0"], env=dict(TIER_ENV, ECO_RUN_UNIT_LOG=ul))
    c.check(off.rc == 0 and r.rc == 0 and filt_out(r.out) == filt_out(off.out) and "done" in r.out,
            f"rc {off.rc} {r.rc} out {filt_out(r.out)[:80]!r} / {filt_out(off.out)[:80]!r}")
    linked_miss = set()
    for e in r.events:
        if e["kind"] != "hot":
            continue
        if e["event"] in ("hit", "miss", "linked", "load-failed"):
            c.check(e["why"] == "tier", f"{e['event']} of hot {e['head']} with why {e['why']}")
        if e["event"] == "linked" and e["reason"] == "miss":
            linked_miss.add(e["key"])
        if e["event"] == "store":
            c.check(e["key"] in linked_miss, f"store of hot {e['head']} without an earlier linked miss")
    c.check(not [e for e in r.events if e["kind"] != "hot" and e["why"] == "tier"], "a tier lookup of another kind")
    rows = tier_rows(ul)
    hot_linked = {e["head"] for e in r.ev("linked") if e["kind"] == "hot"}
    bad = sorted(h for h in hot_linked if rows.get(h, ("", ""))[1] != "hot")
    c.check(not bad, f"linked hot without a hot tier row: {bad[:5]}")
    c.check(hot_linked, "no tier-1 object was linked")
    bad = sorted(h for h, (col, _) in rows.items() if col not in ("none", "hit", "miss"))
    c.check(not bad, f"tier rows with another cache column: {bad[:5]}")
    print(f"  tier-store-after-publish: {len(hot_linked)} tier-ups, "
          f"{len([e for e in r.ev('store') if e['kind'] == 'hot'])} stored before the exit")
    c.finish()


def tier_warm():
    c = Case("tier-warm")
    cache = c.path("c")
    m = W("TierCacheRun.mlir")
    exe = A.tier_eco_run or A.eco_run
    env = dict(TIER_ENV)
    if A.tier_eco_run:
        env["ECO_RUN_TIER_TEST_SYNC"] = "1"
    off = c.run(m, flags=["-O0"])
    stored_ever = False
    for k in range(1, 4):
        before = set(entries(cache))
        ul = c.path(f"ul{k}")
        r = c.run(m, cache=cache, flags=["-O0"], env=dict(env, ECO_RUN_UNIT_LOG=ul), exe=exe)
        c.check(r.rc == 0 and filt_out(r.out) == filt_out(off.out), f"run {k}: rc {r.rc} out {filt_out(r.out)[:80]!r}")
        rows = tier_rows(ul)
        hot = [e for e in r.lookups() if e["kind"] == "hot"]
        hits = [e for e in hot if e["event"] == "hit"]
        stored_ever = stored_ever or any(e["kind"] == "hot" for e in r.ev("store"))
        if k > 1:
            # Every tier-1 entry that was there before the run is found, linked for `tier`, and
            # its unit's tier row says so.
            missed = sorted(e["head"] for e in hot if e["event"] == "miss" and e["key"] in before)
            c.check(not missed, f"run {k}: stored tier-1 entries missed: {missed[:5]}")
            hit_keys = {e["key"] for e in hits}
            linked = {e["key"] for e in r.ev("linked") if e["kind"] == "hot" and e["why"] == "tier" and e["reason"] == "hit"}
            failed = {e["key"] for e in r.ev("load-failed")}
            c.check(hit_keys - failed <= linked or r.ev("exit"), f"run {k}: {len(hit_keys - failed - linked)} hits not linked")
            bad = sorted(e["head"] for e in hits if e["key"] in linked and rows.get(e["head"], ("",))[0] != "hit")
            c.check(not bad, f"run {k}: tier rows of hits without `hit`: {bad[:5]}")
            print(f"  tier-warm: {len(hits)} tier hits of {len(hot)} tier-ups in run {k}")
    if not stored_ever:
        print("  tier-warm: nothing stored")
    c.finish()


def count_keys_apart():
    """Keys only, so nothing depends on what a run managed to store. A run that tiers counts in
    its tier-0 code (CGEN_108), so its units have other keys than an untiered run's at the same
    level; `--optimize` is exactly `-O0 --tier=on` when it tiers and exactly `-O2` when
    tiering is off (plans/eco-run-tiering-10-switch-on.md); and a run with no level (dev mode,
    user ruling U8) is exactly `-O0 --tier=on` when it tiers and exactly `-O0 --tier=off` when
    tiering is off. So the first tiered dev-mode run over a cache filled by untiered dev-mode
    runs finds none of the counted units there."""
    c = Case("count-keys-apart")
    m = W("TierCacheRun.mlir")

    def heads(run):
        return {(e["kind"], e["head"]): e["key"] for e in run.lookups()}

    off0 = c.run(m, cache=c.path("off0"), flags=["-O0", "--tier=off"])
    on0 = c.run(m, cache=c.path("on0"), flags=["-O0", "--tier=on"])
    on0b = c.run(m, cache=c.path("on0b"), flags=["-O0", "--tier=on"])
    off2 = c.run(m, cache=c.path("off2"), flags=["-O2"])
    opt = c.run(m, cache=c.path("opt"), flags=["--optimize", "--verbose"])
    optoff = c.run(m, cache=c.path("optoff"), flags=["--optimize", "--tier=off"])
    dev = c.run(m, cache=c.path("dev"), flags=["--verbose"], level=None)
    devoff = c.run(m, cache=c.path("devoff"), flags=["--tier=off"], level=None)
    for name, r in (("-O0 off", off0), ("-O0 on", on0), ("-O2", off2), ("--optimize", opt), ("--optimize off", optoff),
                    ("no level", dev), ("no level off", devoff)):
        c.check(r.rc == 0 and "done" in r.out, f"{name}: rc {r.rc}")
    a, b = heads(off0), heads(on0)
    apart = [h for h in a if h in b and a[h] != b[h]]
    c.check(a and b and apart, "a counted run and an uncounted run looked up the same keys")
    c.check(heads(on0b) == b, "two counted runs looked up different keys")
    c.check(not (set(a.values()) & {b[h] for h in apart}), "a counted unit's key is also an uncounted unit's")
    c.check(heads(optoff) == heads(off2), "--optimize --tier=off does not look up -O2's keys")
    if "eco-run: tier: on " in opt.err:
        c.check(heads(opt) == b, "--optimize does not look up the keys of -O0 --tier=on")
    else:
        # A host on which tiering cannot run: --optimize is -O2 there.
        c.check(heads(opt) == heads(off2), "--optimize without tiering does not look up -O2's keys")
    c.check(heads(devoff) == a, "no level with --tier=off does not look up the keys of -O0 --tier=off")
    if "eco-run: tier: on " in dev.err:
        c.check(heads(dev) == b, "no level does not look up the keys of -O0 --tier=on")
    else:
        # A host on which tiering cannot run: dev mode is plain -O0 there.
        c.check(heads(dev) == a, "no level without tiering does not look up -O0's keys")
    print(f"  count-keys-apart: {len(apart)} of {len(a)} units keyed apart; --optimize "
          + ("tiers" if "eco-run: tier: on " in opt.err else "does not tier on this host") + "; no level "
          + ("tiers" if "eco-run: tier: on " in dev.err else "does not tier on this host"))
    c.finish()


def profile_keys_apart():
    """The tier-0 target profile (CGEN_112, CGEN_113, plans/jit-runtime-opt-01-branch-hints-and-
    guarded-inlining.md P4), on by default in tiered runs since user ruling U20; keys only, on the
    test host. Profiled tier-0 objects carry a `profiling=targets` key line, so a run with the
    product switch ECO_RUN_TIER_PROFILE=off looks up none of a default run's tier-0 keys for the
    same unit; two default runs with the same behaviour look up the same tier-1 keys, so the second
    would hit the first's entries. A tier-1 request carries `feedback=<digest>` only when its unit
    has arms: sync mode tiers every unit inside its first call, from a profile of zeros, so here no
    unit has feedback and the tier-1 keys are the unprofiled run's (the feedback key itself is
    JitTierCache/FeedbackKeysApart's and JitProfile's). Until U20 this case ran the branch form."""
    c = Case("profile-keys-apart")
    if needs_test_host("profile-keys-apart"):
        return
    m = W("TierCacheRun.mlir")
    env = dict(TIER_ENV, ECO_RUN_TIER_TEST_SYNC="1", ECO_RUN_TIER_TEST_PROFILE_MIN="0")
    off = c.run(m, cache=c.path("off"), flags=["-O0", "--verbose"], env=dict(env, ECO_RUN_TIER_PROFILE="off"),
                exe=A.tier_eco_run)
    a = c.run(m, cache=c.path("a"), flags=["-O0", "--verbose"], env=env, exe=A.tier_eco_run)
    b = c.run(m, cache=c.path("b"), flags=["-O0"], env=env, exe=A.tier_eco_run)
    for name, r in (("off", off), ("profiled", a), ("profiled again", b)):
        c.check(r.rc == 0 and filt_out(r.out) == filt_out(off.out), f"{name}: rc {r.rc} out {filt_out(r.out)[:80]!r}")

    def heads(run, kind):
        return {e["head"]: e["key"] for e in run.lookups() if e["kind"] == kind}

    t0off, t0a = heads(off, "code"), heads(a, "code")
    common = [h for h in t0a if h in t0off]
    same = [h for h in common if t0a[h] == t0off[h]]
    c.check(re.search(r"^eco-run: tier: profile targets: [0-9]+ units profiled", a.err, re.M),
            "no profile line in the default run")
    c.check(not re.search(r"^eco-run: tier: profile", off.err, re.M), "a profile line with ECO_RUN_TIER_PROFILE=off")
    # Units that may tier are profiled (their keys differ); the others are not (equal keys).
    c.check(common and len(same) < len(common), "profiling changed no tier-0 key")
    c.check(not (set(t0off.values()) & {t0a[h] for h in common if t0a[h] != t0off[h]}),
            "a profiled unit's tier-0 key is also an unprofiled one's")
    ha, hb = heads(a, "hot"), heads(b, "hot")
    c.check(ha and ha == hb, f"two profiled runs looked up different tier-1 keys ({len(ha)}, {len(hb)})")
    hoff = heads(off, "hot")
    m_ = re.search(r"([0-9]+) units with feedback", a.err)
    with_fb = int(m_.group(1)) if m_ else -1
    apart = [h for h in ha if h in hoff and ha[h] != hoff[h]]
    c.check(with_fb == 0 and not apart and all(ha[h] == hoff[h] for h in ha if h in hoff),
            f"{with_fb} units with feedback, {len(apart)} tier-1 keys apart from off")
    print(f"  profile-keys-apart: {len(common) - len(same)} of {len(common)} tier-0 keys apart, "
          f"{len(ha)} tier-1 keys equal across two profiled runs and to off's, {with_fb} with feedback")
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
    r = c.run(W("HelloRun.mlir"), cache=cache, preexec=limit, flags=["--verbose"])
    c.check(r.rc == 0 and filt_out(r.out) == "Hello from eco-run", f"rc {r.rc} out {r.out[:80]!r}")
    # Counted on stderr, because the limit holds for the report as well and cuts it off.
    n = re.search(r"(\d+) store failures", r.err)
    c.check(n and int(n.group(1)) > 0, f"no store failed: {n and n.group(0)}")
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


# ========== The program cache (plans/eco-run-tiering-12-lazy-cached-startup.md, S4) ==========
#
# A shipped run never waits for its stores at exit (JITC_003), so every run below whose stores a
# later run needs runs on the test host with ECO_RUN_TIER_TEST_CACHE_SETTLE=1 (it waits for the
# program-item serialiser and the writer before it exits). Without the test host they are skipped.

PROG_LINE = re.compile(r"^eco-run: cache: program ([0-9a-f]{12}): (.*)$", re.M)
NOT_STORED = re.compile(r"^eco-run: cache: program: (\d+) of (\d+) items not stored at exit( \(serialiser parked\))?$", re.M)
ALL_HIT = "hit (module plan facts externs)"


def all_hit(line):
    """Every item of the set loaded (the manifest's part of the line varies)."""
    return bool(line) and line.startswith(ALL_HIT) and "missed" not in line


def prog_line(run):
    m = PROG_LINE.search(run.err)
    return (m.group(1), m.group(2)) if m else (None, None)


def prog_files(cache):
    """{key hex: {item: path}} of every program set under `cache`."""
    out = {}
    v1 = os.path.join(cache, "v1")
    if not os.path.isdir(v1):
        return out
    for bid in os.listdir(v1):
        pd = os.path.join(v1, bid, "prog")
        if not os.path.isdir(pd):
            continue
        for key in os.listdir(pd):
            items = {}
            for f in os.listdir(os.path.join(pd, key)):
                if f.endswith(".p"):
                    items[f[:-2]] = os.path.join(pd, key, f)
            out[key] = items
    return out


def settled(c, m, cache, env=None, flags=(), args=()):
    return c.run(m, cache=cache, exe=A.tier_eco_run, flags=["--verbose"] + list(flags), args=args,
                 env=dict(env or {}, ECO_RUN_TIER_TEST_CACHE_SETTLE="1"))


def warm(c, m, cache, flags=(), env=None):
    """A later run on the test host: the cache is keyed by the build ID (the engine key), so only a
    run of the same binary finds what a settled run stored."""
    return c.run(m, cache=cache, exe=A.tier_eco_run, flags=["--verbose"] + list(flags), env=env)


def needs_test_host(name):
    if A.tier_eco_run:
        return False
    print(f"SKIP eco-run/cache-{name}: no eco-run-tiertest (--tier-eco-run)")
    return True


def program_cold_warm():
    if needs_test_host("program-cold-warm"):
        return
    c = Case("program-cold-warm")
    cache, m = c.path("c"), W("HelloRun.mlir")
    ref = c.run(m)
    a = settled(c, m, cache)
    ka, la = prog_line(a)
    c.check(a.rc == 0 and filt_out(a.out) == filt_out(ref.out), f"fill: rc {a.rc}")
    c.check(la == "miss (stored after start)", f"fill line {la!r}")
    sets = prog_files(cache)
    c.check(len(sets) == 1 and set(next(iter(sets.values()))) == {"module", "plan", "facts", "externs", "manifest"},
            f"stored sets {sets}")
    b = warm(c, m, cache)
    kb, lb = prog_line(b)
    c.check(b.rc == 0 and filt_out(b.out) == filt_out(ref.out), f"warm: rc {b.rc} out {filt_out(b.out)[:80]!r}")
    c.check(kb == ka and all_hit(lb), f"warm line {kb} {lb!r}")
    c.finish()


def program_corrupt(item):
    name = f"program-corrupt-{item}"
    if needs_test_host(name):
        return
    c = Case(name)
    cache, m = c.path("c"), W("HelloRun.mlir")
    ref = c.run(m)
    settled(c, m, cache)
    sets = prog_files(cache)
    if not c.check(len(sets) == 1 and item in next(iter(sets.values())), f"not stored: {sets}"):
        return c.finish()
    path = next(iter(sets.values()))[item]
    with open(path, "r+b") as f:   # one payload byte: the payload digest no longer matches
        f.seek(-1, os.SEEK_END)
        b = f.read(1)
        f.seek(-1, os.SEEK_END)
        f.write(bytes([b[0] ^ 0xFF]))
    r = settled(c, m, cache)   # settled: it stores the item again
    _, line = prog_line(r)
    c.check(r.rc == 0 and filt_out(r.out) == filt_out(ref.out), f"corrupt run: rc {r.rc}")
    if item == "module":
        ok = line == "miss (stored after start)"
    else:
        head = "hit (module" + "".join(" " + i for i in ("plan", "facts", "externs") if i != item) + ")"
        ok = bool(line) and line.startswith(head) and line.endswith(f"; missed: {item} (stored after start)")
    c.check(ok, f"corrupt run line {line!r}")
    c.check(any(e["kind"] == f"program-{item}" for e in r.ev("miss", "load-failed")),
            f"no miss or load-failed event for program-{item}")
    w = warm(c, m, cache)
    c.check(w.rc == 0 and filt_out(w.out) == filt_out(ref.out) and all_hit(prog_line(w)[1]),
            f"after the re-store: rc {w.rc} line {prog_line(w)[1]!r}")
    c.finish()


def program_corrupt_module():
    program_corrupt("module")


def program_corrupt_plan():
    program_corrupt("plan")


def program_corrupt_facts():
    program_corrupt("facts")


def program_key_components():
    """Keys only: nothing here needs a run to have stored."""
    c = Case("program-key-components")
    cache, m = c.path("c"), os.path.join(A.mlir, "exit_code.mlir")
    base = prog_line(c.run(m, cache=cache, flags=["--verbose"]))[0]
    again = prog_line(c.run(m, cache=cache, flags=["--verbose"]))[0]
    fold = prog_line(c.run(m, cache=cache, flags=["--verbose"], env={"ECO_MLIR_FOLD": "0"}))[0]
    cap = prog_line(c.run(m, cache=cache, flags=["--verbose"], env={"ECO_JIT_UNIT_MAX_OPS": "1024"}))[0]
    log = prog_line(c.run(m, cache=cache, flags=["--verbose"], env={"ECO_RUN_UNIT_LOG": c.path("ul")}))[0]
    lvl = prog_line(c.run(m, cache=cache, flags=["--verbose", "-O0"]))[0]
    c.check(base and base == again == log, f"keys {base} {again} {log}")
    c.check(fold and fold != base, f"ECO_MLIR_FOLD=0 kept the key {fold}")
    c.check(cap and cap != base, f"ECO_JIT_UNIT_MAX_OPS=1024 kept the key {cap}")
    c.check(lvl and lvl != base, f"-O0 kept the key {lvl}")
    c.finish()


def program_input_deleted():
    if needs_test_host("program-input-deleted"):
        return
    c = Case("program-input-deleted")
    cache = c.path("c")
    ref = c.run(W("HelloRun.mlir"))
    settled(c, W("HelloRun.mlir"), cache)
    copy = c.path("in.mlir")
    shutil.copy(W("HelloRun.mlir"), copy)
    r = warm(c, copy, cache, flags=["--delete-input"])
    c.check(r.rc == 0 and filt_out(r.out) == filt_out(ref.out), f"rc {r.rc}")
    c.check(all_hit(prog_line(r)[1]), f"line {prog_line(r)[1]!r}")
    c.check(not os.path.exists(copy), "the input was not deleted")
    c.finish()


def program_off_switch():
    """Absence holds whatever the timing."""
    c = Case("program-off-switch")
    cache = c.path("c")
    r = c.run(W("HelloRun.mlir"), cache=cache, flags=["--verbose"], env={"ECO_RUN_CACHE_PROGRAM": "0"})
    c.check(r.rc == 0 and prog_line(r) == (None, None), f"rc {r.rc} line {prog_line(r)}")
    c.check(r.lookups(), "no unit was looked up: the unit level is off too")
    c.check(not any(e["kind"].startswith("program-") for e in r.events), "a program item event")
    c.check(not prog_files(cache), f"program files {prog_files(cache)}")
    c.finish()


def program_short_run():
    if needs_test_host("program-short-run"):
        return
    c = Case("program-short-run")
    cache, m = c.path("c"), os.path.join(A.mlir, "exit_code.mlir")
    r = c.run(m, cache=cache, flags=["--verbose"])   # the shipped host: never waits
    n = NOT_STORED.search(r.err)
    c.check(r.rc == 37 and n and n.group(2) == "4" and not n.group(3), f"rc {r.rc} line {n and n.group(0)}")
    s = settled(c, m, cache)
    w = warm(c, m, cache)
    c.check(s.rc == 37 and w.rc == 37 and all_hit(prog_line(w)[1]), f"after a settled run: {prog_line(w)[1]!r}")
    c.finish()


def program_concurrent():
    if needs_test_host("program-concurrent"):
        return
    c = Case("program-concurrent")
    cache, m = c.path("c"), W("HelloRun.mlir")
    ref = c.run(m)
    res = [None, None]
    def one(i):
        res[i] = settled(c, m, cache)
    ts = [threading.Thread(target=one, args=(i,)) for i in range(2)]
    for t in ts:
        t.start()
    for t in ts:
        t.join()
    for i, r in enumerate(res):
        c.check(r.rc == 0 and filt_out(r.out) == filt_out(ref.out), f"run {i}: rc {r.rc}")
    w = warm(c, m, cache)
    c.check(w.rc == 0 and filt_out(w.out) == filt_out(ref.out), f"third run rc {w.rc}")
    c.check(all_hit(prog_line(w)[1]), f"third run line {prog_line(w)[1]!r}")
    c.check(len(prog_files(cache)) == 1, f"sets {list(prog_files(cache))}")
    c.finish()


def program_exit(hold, runs=20):
    """06's exit tests for the serialiser (U15): held inside the module item's write (exit waits
    for the write, then stores nothing), or after the module item (exit waits for nothing)."""
    name = f"program-exit-{hold}"
    if needs_test_host(name):
        return
    c = Case(name)
    m = W("HelloRun.mlir")
    ref = c.run(m)
    want = {"serialise": "4", "serialise-between": "3"}[hold]
    for k in range(runs):
        r = c.run(m, cache=c.path(f"c{k}"), exe=A.tier_eco_run, flags=["--verbose"],
                  env={"ECO_RUN_TIER_TEST_HOLD": hold})
        n = NOT_STORED.search(r.err)
        if not c.check(r.rc == 0 and filt_out(r.out) == filt_out(ref.out) and n and n.group(1) == want,
                       f"run {k}: rc {r.rc} line {n and n.group(0)}"):
            break
    c.finish()


def program_exit_serialise():
    program_exit("serialise")


def program_exit_serialise_between():
    program_exit("serialise-between")


def program_serialiser_fatal():
    """A3 (1): an LLVM bad-alloc report on the serialiser parks it; the run is unharmed and stores
    no program item."""
    if needs_test_host("program-serialiser-fatal"):
        return
    c = Case("program-serialiser-fatal")
    cache, m = c.path("c"), W("HelloRun.mlir")
    ref = c.run(m)
    r = c.run(m, cache=cache, exe=A.tier_eco_run, flags=["--verbose"],
              env={"ECO_RUN_TIER_TEST_HOLD": "serialise-fatal", "ECO_RUN_TIER_TEST_CACHE_SETTLE": "1"})
    n = NOT_STORED.search(r.err)
    c.check(r.rc == 0 and filt_out(r.out) == filt_out(ref.out), f"rc {r.rc} err {r.err[-300:]!r}")
    c.check(n and n.group(1) == "4" and n.group(3), f"line {n and n.group(0)}")
    c.check(not any(prog_files(cache).values()), f"program files {prog_files(cache)}")
    c.finish()


# ========== The manifest (plans/eco-run-tiering-12-lazy-cached-startup.md, S5) ==========

MANIFEST = re.compile(r"^eco-run: cache: manifest: (\d+) hits, (\d+) misses \((\d+) keys reused, "
                      r"(\d+) checked, (\d+) differ\), (\d+) entries$", re.M)
UNIT_COUNTS = re.compile(r"^eco-run: cache: (\d+) hits .*?, (\d+) misses,", re.M)


def manifest_counts(run):
    m = MANIFEST.search(run.err)
    # (hits, misses, entries, keys reused, keys checked, keys that differ)
    return tuple(int(m.group(i)) for i in (1, 2, 6, 3, 4, 5)) if m else None


def stats_rows(path):
    rows = {}
    if os.path.exists(path):
        for line in open(path):
            p = line.rstrip("\n").split(",")
            if len(p) >= 4 and p[0] == "phase":
                rows[p[1]] = (float(p[2]), int(p[3]))
    return rows


def manifest_warm():
    if needs_test_host("manifest-warm"):
        return
    c = Case("manifest-warm")
    cache, m = c.path("c"), W("HelloRun.mlir")
    ref = c.run(m)
    key = prog_line(settled(c, m, cache))[0]
    # The last-run record names the set, so prefetch reads its files too (A4).
    recs = glob.glob(os.path.join(cache, "v1", "last", "*.run"))
    named = [r for r in recs if any(l.startswith("program " + (key or "-")) for l in open(r))]
    c.check(key and named, f"no record names program {key}: {recs}")
    st = c.path("stats.csv")
    w = warm(c, m, cache, flags=["--report-lowering"], env={"ECO_LOWERING_STATS_CSV": st})
    pf = w.ev("prefetch")
    c.check(pf and int(pf[0]["reason"]) >= 5, f"prefetch {pf}")
    mc, u = manifest_counts(w), UNIT_COUNTS.search(w.err)
    c.check(w.rc == 0 and filt_out(w.out) == filt_out(ref.out), f"rc {w.rc}")
    c.check(mc and mc[0] > 0 and mc[1] == 0, f"manifest {mc}")
    c.check(u and int(u.group(1)) > 0 and int(u.group(2)) == 0, f"unit counts {u and u.group(0)}")
    rows = stats_rows(st)
    digest = [r for r in rows if r.strip().startswith("cache digest")]
    c.check(rows and not digest, f"digest rows on a warm manifest run: {digest}")
    c.finish()


def manifest_request_differs():
    if needs_test_host("manifest-request-differs"):
        return
    c = Case("manifest-request-differs")
    cache, m = c.path("c"), W("TierCacheRun.mlir")
    ref = c.run(m, flags=["-O0"])
    # Sync mode: every eligible unit runs tier-1 code from its first call (the tier legs' check).
    sync = dict(TIER_ENV, ECO_RUN_TIER_TEST_SYNC="1")
    s = settled(c, m, cache, flags=["-O0"], env=dict(sync, ECO_RUN_TIER_TEST_DETECT="sample"))
    w = warm(c, m, cache, flags=["-O0"], env=dict(sync, ECO_RUN_TIER_TEST_DETECT="count-loops"))
    mc = manifest_counts(w)
    e = re.search(r"(\d+) first calls into tier-1 code", w.err)
    c.check(s.rc == 0 and w.rc == 0 and filt_out(w.out) == filt_out(ref.out), f"rc {s.rc} {w.rc}")
    c.check(mc and mc[1] >= 1, f"manifest {mc}: no counted unit missed its entry")
    c.check(e and int(e.group(1)) >= 1, f"tier entries {e and e.group(0)}")
    c.finish()


def manifest_stale_entry():
    if needs_test_host("manifest-stale-entry"):
        return
    c = Case("manifest-stale-entry")
    cache, m = c.path("c"), W("HelloRun.mlir")
    ref = c.run(m)
    settled(c, m, cache)

    def drop():
        gone = entries(cache)
        for f in gone.values():
            os.remove(f)
        return len(gone)

    # R-B37's check: each manifest key whose entry is gone is recomputed, and equals the digest.
    n = drop()
    v = settled(c, m, cache, env={"ECO_RUN_TIER_TEST_MANIFEST_VERIFY": "1"})
    mv = manifest_counts(v)
    c.check(n and v.rc == 0 and filt_out(v.out) == filt_out(ref.out), f"verify run rc {v.rc}, {n} entries")
    c.check(mv and mv[0] == 0 and mv[1] > 0 and mv[4] == mv[1] and mv[5] == 0 and mv[3] == 0,
            f"verify run manifest {mv}")
    # The reuse: no key computed, the objects stored under the manifest's keys.
    n = drop()
    st = c.path("stats.csv")
    w = settled(c, m, cache, flags=["--report-lowering"], env={"ECO_LOWERING_STATS_CSV": st})
    mc = manifest_counts(w)
    c.check(n and w.rc == 0 and filt_out(w.out) == filt_out(ref.out), f"rc {w.rc}, {n} entries")
    c.check(mc and mc[0] == 0 and mc[1] > 0 and mc[3] == mc[1] and mc[4] == 0, f"manifest {mc}")
    digest = [r for r in stats_rows(st) if r.strip().startswith("cache digest")]
    c.check(not digest, f"keys computed: {digest}")
    a = warm(c, m, cache)
    ma, u = manifest_counts(a), UNIT_COUNTS.search(a.err)
    c.check(a.rc == 0 and ma and ma[1] == 0 and u and int(u.group(2)) == 0,
            f"after the reuse: manifest {ma}, {u and u.group(0)}")
    c.finish()


def manifest_wrong_set():
    if needs_test_host("manifest-wrong-set"):
        return
    c = Case("manifest-wrong-set")
    cache, a, b = c.path("c"), W("HelloRun.mlir"), W("ArgsRun.mlir")
    ref = c.run(a)
    ka = prog_line(settled(c, a, cache))[0]
    kb = prog_line(settled(c, b, cache))[0]
    sets = prog_files(cache)
    fa = [v for k, v in sets.items() if k.startswith(ka)]
    fb = [v for k, v in sets.items() if k.startswith(kb)]
    if not c.check(ka != kb and fa and fb and "manifest" in fa[0] and "manifest" in fb[0], f"sets {sets}"):
        return c.finish()
    shutil.copy(fb[0]["manifest"], fa[0]["manifest"])
    w = warm(c, a, cache)
    _, line = prog_line(w)
    c.check(w.rc == 0 and filt_out(w.out) == filt_out(ref.out), f"rc {w.rc}")
    c.check(line and line.startswith(ALL_HIT) and ", no manifest" in line, f"line {line!r}")
    c.check(any(e["kind"] == "program-manifest" for e in w.ev("miss", "load-failed")), "no manifest miss event")
    settled(c, a, cache)
    w2 = warm(c, a, cache)
    c.check("manifest of" in (prog_line(w2)[1] or ""), f"after a settled run: {prog_line(w2)[1]!r}")
    c.finish()


# ========== The module loaded in the background (plan S7, A5) ==========

MODULE_LOAD = re.compile(r"^eco-run: cache: program module: (.+?) in the background \(([0-9.]+) s\), "
                         r"(\d+) waits, ([0-9.]+) s waiting$", re.M)


def module_load(run):
    """(state, waits) of the background module load's exit line, or None."""
    m = MODULE_LOAD.search(run.err)
    return (m.group(1), int(m.group(3))) if m else None


def module_load_miss_waits():
    """A warm run whose units all miss (entries deleted) waits on the module's latch and is
    right; the set and its manifest came from the cache, so the module loads in the background."""
    if needs_test_host("module-load-miss-waits"):
        return
    c = Case("module-load-miss-waits")
    cache, m = c.path("c"), W("HelloRun.mlir")
    ref = c.run(m)
    settled(c, m, cache)
    for f in entries(cache).values():
        os.remove(f)
    w = warm(c, m, cache)
    ml, line = module_load(w), prog_line(w)[1] or ""
    c.check(w.rc == 0 and filt_out(w.out) == filt_out(ref.out), f"rc {w.rc}")
    c.check("module loaded in the background" in line, f"line {line!r}")
    c.check(ml and ml[0] == "loaded" and ml[1] >= 1, f"module load {ml}")
    c.finish()


def module_load_held_until_main():
    """The load held until main has started (ECO_RUN_TIER_TEST_HOLD=module-load), every start-up
    unit a manifest hit: the run reaches main and ends right, so nothing before main waited on the
    module (a wait before main would never end: the case would time out)."""
    if needs_test_host("module-load-held-until-main"):
        return
    c = Case("module-load-held-until-main")
    cache, m = c.path("c"), W("HelloRun.mlir")
    ref = c.run(m)
    settled(c, m, cache)
    w = warm(c, m, cache, env={"ECO_RUN_TIER_TEST_HOLD": "module-load"})
    ml, mc = module_load(w), manifest_counts(w)
    c.check(w.rc == 0 and filt_out(w.out) == filt_out(ref.out), f"rc {w.rc}")
    c.check(ml and ml[0] == "loaded" and ml[1] == 0, f"module load {ml}")
    c.check(mc and mc[0] > 0 and mc[1] == 0, f"manifest {mc}")
    c.finish()


def module_load_exit_held():
    """An exit while the load is held (ECO_RUN_TIER_TEST_HOLD=module-load-exit): the load never
    runs, and the status and output are right."""
    if needs_test_host("module-load-exit-held"):
        return
    c = Case("module-load-exit-held")
    cache, m = c.path("c"), W("HelloRun.mlir")
    ref = c.run(m)
    settled(c, m, cache)
    w = warm(c, m, cache, env={"ECO_RUN_TIER_TEST_HOLD": "module-load-exit"})
    ml = module_load(w)
    c.check(w.rc == ref.rc == 0 and filt_out(w.out) == filt_out(ref.out), f"rc {w.rc}")
    c.check(ml and ml[0] == "not loaded (exit)" and ml[1] == 0, f"module load {ml}")
    c.finish()


def module_load_fallback():
    """R-B38: the background parse fails (ECO_RUN_TIER_TEST_MODULE_LOAD=fail-parse) on a warm run
    whose units all miss: the loader takes the cold path on the kept input, binds the cached facts
    to its module, and the misses succeed with the output unchanged; the module item is reported
    and removed, so the next run takes the cold path."""
    if needs_test_host("module-load-fallback"):
        return
    c = Case("module-load-fallback")
    cache, m = c.path("c"), W("HelloRun.mlir")
    ref = c.run(m)
    settled(c, m, cache)
    for f in entries(cache).values():
        os.remove(f)
    w = warm(c, m, cache, env={"ECO_RUN_TIER_TEST_MODULE_LOAD": "fail-parse"})
    ml = module_load(w)
    c.check(w.rc == 0 and filt_out(w.out) == filt_out(ref.out), f"rc {w.rc}")
    c.check(ml and ml[0] == "loaded (fallback)" and ml[1] >= 1, f"module load {ml}")
    c.check(any(e["kind"] == "program-module" for e in w.ev("load-failed")), "the module item was not reported")
    n = warm(c, m, cache)
    c.check(n.rc == 0 and filt_out(n.out) == filt_out(ref.out) and prog_line(n)[1] == "miss (stored after start)",
            f"next run rc {n.rc} line {prog_line(n)[1]!r}")
    c.finish()


# ========== The external-name check, warm (plan S10, B4) ==========

EXTERN_MSG = ("eco-run: Failed to register runtime symbols: Symbols not found in the JIT symbol table: "
              "[ eco_run_test_missing_a eco_run_test_missing_b eco_run_test_missing_c eco_run_test_missing_d ]")


def extern_warm():
    """B4 with the program cache. A program naming missing symbols fails start the same way on
    every run (the message of before, byte for byte) and never stores a set, since a set is stored
    only after a working start; a program with none runs from its set, where the check job reads
    the `externs` item instead of walking the module, also with the job held until every other
    start-up stage ended (ECO_RUN_TIER_TEST_HOLD=extern-check)."""
    if needs_test_host("extern-warm"):
        return
    c = Case("extern-warm")
    cache = c.path("c")
    bad, good = os.path.join(A.mlir, "undefined_symbols_many.mlir"), os.path.join(A.mlir, "exit_code.mlir")
    for k in range(2):
        r = settled(c, bad, cache)
        # --verbose adds its own lines; the failure is the one line of the message of before.
        lines = [l for l in r.err.splitlines() if "Symbols not found" in l or "Failed to" in l]
        c.check(r.rc == 125 and lines == [EXTERN_MSG] and not r.out.strip(), f"run {k}: rc {r.rc} lines {lines}")
    c.check(not prog_files(cache), f"a set was stored for a program that failed start: {prog_files(cache)}")
    s = settled(c, good, cache)
    for env in ({}, {"ECO_RUN_TIER_TEST_HOLD": "extern-check"}):
        w = warm(c, good, cache, env=env)
        c.check(s.rc == 37 and w.rc == 37 and all_hit(prog_line(w)[1]), f"{env}: rc {s.rc} {w.rc} line {prog_line(w)[1]!r}")
    c.finish()


# ========== Cached tier facts (plan S9, A5) ==========

TIER_FACTS = re.compile(r"^eco-run: tier: .* s facts \((\w+) in [0-9.]+ s\), ", re.M)


def object_hashes(prefix, kind):
    """{unit: sha256} of the unit log's objects of `kind` (the last of each unit)."""
    out = {}
    for i, l in enumerate(open(prefix + ".objects.csv")):
        f = l.rstrip("\n").split(",")
        if i and len(f) > 7 and f[0] == kind and f[7]:
            out[f[1]] = f[7]
    return out


def tier_facts_cached():
    """The tier split facts a settled run built are stored as the set's `tierfacts` item; a later
    run's first tier-up decodes them instead of building (the tier line says `loaded`), and the
    tier-1 objects lowered with them are the built facts' objects, byte for byte (the unit entries
    are removed in between, so the warm run lowers them again). A bad item is reported, removed
    and the facts are built."""
    if needs_test_host("tier-facts-cached"):
        return
    c = Case("tier-facts-cached")
    cache, m = c.path("c"), W("TierCacheRun.mlir")
    ref = c.run(m, flags=["-O0"])
    sync = dict(TIER_ENV, ECO_RUN_TIER_TEST_SYNC="1")
    ul1, ul2, ul3 = c.path("ul1"), c.path("ul2"), c.path("ul3")
    s = settled(c, m, cache, flags=["-O0"], env=dict(sync, ECO_RUN_UNIT_LOG=ul1))
    src = TIER_FACTS.search(s.err)
    sets = prog_files(cache)
    c.check(s.rc == 0 and src and src.group(1) == "built", f"fill: rc {s.rc} facts {src and src.group(1)}")
    c.check(len(sets) == 1 and all("tierfacts" in v for v in sets.values()), f"no tierfacts item: {sets}")
    for f in entries(cache).values():
        os.remove(f)
    w = warm(c, m, cache, flags=["-O0"], env=dict(sync, ECO_RUN_UNIT_LOG=ul2))
    wsrc = TIER_FACTS.search(w.err)
    c.check(w.rc == 0 and filt_out(w.out) == filt_out(ref.out) and wsrc and wsrc.group(1) == "loaded",
            f"warm: rc {w.rc} facts {wsrc and wsrc.group(1)}")
    a, b = object_hashes(ul1, "hot"), object_hashes(ul2, "hot")
    common = set(a) & set(b)
    differ = sorted(u for u in common if a[u] != b[u])
    c.check(common and not differ, f"tier-1 objects: {len(common)} common, differ {differ[:5]}")
    # A bad item: replaced by bytes that decode as no facts.
    for v in prog_files(cache).values():
        with open(v["tierfacts"], "r+b") as f:
            f.seek(0, 2)
            n = f.tell()
            f.seek(max(0, n - 64))
            f.write(b"\xff" * min(64, n))
    for f in entries(cache).values():
        os.remove(f)
    x = warm(c, m, cache, flags=["-O0"], env=dict(sync, ECO_RUN_UNIT_LOG=ul3))
    xsrc = TIER_FACTS.search(x.err)
    c.check(x.rc == 0 and filt_out(x.out) == filt_out(ref.out) and xsrc and xsrc.group(1) == "built",
            f"bad item: rc {x.rc} facts {xsrc and xsrc.group(1)}")
    cc = object_hashes(ul3, "hot")
    differ = sorted(u for u in set(a) & set(cc) if a[u] != cc[u])
    c.check(not differ, f"bad item: tier-1 objects differ {differ[:5]}")
    print(f"  tier-facts-cached: {len(common)} tier-1 objects compared")
    c.finish()


CASES = [deterministic_keys, bypass, build_id, speculation_store_after_link, racing_processes,
         input_rewritten_during_runs, evict_while_running, file_size_limit, no_cache_dir, off_switch,
         tier_store_after_publish, tier_warm, count_keys_apart, profile_keys_apart,
         program_cold_warm, program_corrupt_module, program_corrupt_plan, program_corrupt_facts,
         program_key_components, program_input_deleted, program_off_switch, program_short_run,
         program_concurrent, program_exit_serialise, program_exit_serialise_between,
         program_serialiser_fatal, manifest_warm, manifest_request_differs, manifest_stale_entry,
         manifest_wrong_set, module_load_miss_waits, module_load_held_until_main,
         module_load_exit_held, module_load_fallback, extern_warm,
         tier_facts_cached]


def main():
    global A
    ap = argparse.ArgumentParser()
    ap.add_argument("--eco-run", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("--mlir", required=True)
    ap.add_argument("--tool", required=True)
    ap.add_argument("--tier-eco-run", default="")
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
