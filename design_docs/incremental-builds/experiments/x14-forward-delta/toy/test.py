"""Random testing. Oracle: output AND every persisted table AND every derived index byte-identical to a clean build.
usage: test.py run SECONDS SEED [variant]   |  test.py faults SECONDS SEED"""
import sys, time, pickle, traceback, json
from collections import Counter
from lang import *
from engine import *
from gen import *
sys.setrecursionlimit(20000)

VARIANTS = {
    "c-local": dict(live="local", scc="local"),
    "c-mark": dict(live="mark", scc="full"),
    "c-shuffled": dict(order=12345),
    "refcount": dict(live="refcount"),
    "d-reeval": dict(cont=("live1", "live2", "sig", "er", "sret", "split")),
    "d-join": dict(cont=("live1", "live2", "sig", "er", "sret", "split"), acc=True),
}
for _p in ("live1", "live2", "sig", "er", "sret", "split"):
    VARIANTS["d-only-" + _p] = dict(cont=(_p,))


def diff(st, ref):
    """names of the tables that differ from the clean build's"""
    if st.output() != ref.output():
        out = ["OUTPUT"]
    else:
        out = []
    a, b = st.dump(), ref.dump()
    return out + [f for f in a if a[f] != b[f]]


def step(st, P, kw):
    return Delta(st, **kw).build(P)


def valid(P):
    try:
        st, _ = clean(P)
        return st if len(st.rec) < 1500 else None
    except CompileError:
        return None


KINDS = ("er", "cand", "sret", "split", "conv", "ev", "sig", "rep")


def coverage(a, b, stats):
    """which decisions exist in clean build b, and which existing ones changed since clean build a"""
    stats["has erased"] += any(b.er.values())
    stats["has kept wrapper"] += not all(b.er.values())
    stats["has sret"] += any(b.sret.values())
    stats["has failed sret"] += not all(b.sret.values())
    stats["has split"] += any(b.split.values())
    stats["has unknown convention"] += None in b.conv.values()
    stats["has merged"] += len(b.L2) > len(b.fl)
    stats["has mutual recursion"] += len(b.smem) < len(b.scc)
    stats["has inlined away"] += len(b.rec) > len(b.L2)
    if a:
        for k in KINDS:
            x, y = getattr(a, k), getattr(b, k)
            stats["moves " + k] += any(x[v] != y[v] for v in x if v in y)
        same = [s for s in a.b1 if s in b.b1 and a.rec[s] == b.rec[s] and a.b1[s] == b.b1[s]]
        up, down = [s for s in same if s in b.scc and s not in a.scc], [s for s in same if s in a.scc and s not in b.scc]
        stats["unchanged spec joins a cycle"] += bool(up)
        stats["unchanged spec leaves a cycle"] += bool(down)
        stats["... and stops being inlinable"] += any(a.cand[s] and not b.cand[s] for s in up)
        stats["... and becomes inlinable"] += any(b.cand[s] and not a.cand[s] for s in down)
        stats["moves live1"] += a.rec.keys() != b.rec.keys()
        stats["moves live2 only"] += a.rec.keys() == b.rec.keys() and a.L2 != b.L2


import os
BIG, EDITN = "BIG" in os.environ, int(os.environ.get("EDITN", 25))


def sequence(seed, edits, kw, stats, kinds=None, digest=False, small=False, oracle=None):
    """one cache taken through `edits` edits; returns None or (step, edit, tables, A, B)"""
    g = Gen(seed)
    r = g.r
    P = g.program(6, 8, 3) if BIG else g.program(r.choice([1, 2] if small else [2, 3, 4]), r.choice([2, 3] if small else [3, 4, 6]), r.choice([1, 2, 3]))
    ref = valid(P)
    if not ref:
        stats["invalid programs"] += 1
        return None
    st, _ = Delta(State(), **kw).build(P)            # the first build is the engine's too: growth from nothing
    d = diff(st, ref)
    if d:
        return 0, "initial", d, None, P
    dg = last = ref
    hist = [P]
    for i in range(1, edits + 1):
        name, Q = g.edit(P, hist, kinds)
        ref = valid(Q)
        if not ref:
            stats["invalid edits"] += 1
            continue
        st = pickle.loads(pickle.dumps(st))          # what a later process would read from disk
        try:
            st, W = step(st, Q, kw)
            d = diff(st, ref)
        except (KeyError, CompileError, AssertionError, TypeError, IndexError) as e:
            d = ["CRASH " + repr(e)[:80]]
            stats["crash"] += 1
            if "-v" in sys.argv:
                traceback.print_exc()
        stats["builds"] += 1
        stats["edit " + name] += 1
        stats["specs"] += len(ref.rec)
        coverage(last, ref, stats)
        last = ref
        if oracle == "output":
            d = [x for x in d if x == "OUTPUT" or x.startswith("CRASH")]
        if d:
            return i, name, d, P, Q
        if digest:
            dg, _ = clean(Q, dg)
            d = diff(dg, ref)
            if d:
                return i, name, ["DIGEST"] + d, P, Q
        P = Q
        hist.append(P)
    stats["sequences"] += 1
    return None


FAULTS = ["read:rec:body", "read:rec:annot", "read:rec:sig", "read:rec:type", "read:b1:rec", "read:b1:er",
          "read:b2:b1", "read:b2:cand", "read:fl:b2", "read:fl:rep", "read:cg:b2", "read:cg:rep", "read:cg:sret",
          "read:cg:split", "read:cg:conv", "read:cg:ev", "sig:annot", "sig:rdeps", "er:inputs", "er:rdeps", "sret:rdeps",
          "split:rdeps", "split:sites", "split:sret", "dec:erase", "dec:conv", "dec:lay", "scc", "scc:opened", "scc:closed", "elect", "elect2", "asm"]


def hunt(job):
    """builds until the harness sees the fault: by any table, and by the output alone"""
    name, kw, secs, seed, kinds = job
    row = [name]
    for oracle in (None, "output"):
        t0, stats, n, hit = time.time(), Counter(), 0, None
        while time.time() - t0 < secs and not hit:
            hit = sequence(seed * 1000003 + n, 25, kw, stats, kinds=kinds, oracle=oracle)
            n += 1
        row.append((stats["builds"], (hit[1], hit[2][:3]) if hit else None))
    return row


if __name__ == "__main__":
    mode, secs, seed = sys.argv[1], float(sys.argv[2]), int(sys.argv[3])
    t0, stats = time.time(), Counter()
    if mode == "run":
        name = sys.argv[4]
        kw, n = VARIANTS[name], 0
        while time.time() - t0 < secs:
            s = seed * 1000003 + n
            n += 1
            f = sequence(s, EDITN, kw, stats, digest=name == "c-local")
            if f:
                stats["FAILED"] += 1
                stats["fail in " + f[2][0].split()[0]] += 1
                if stats["FAILED"] <= 5:
                    print("FAIL seed", s, "step", f[0], f[1], f[2], flush=True)
                if name.startswith("c") and stats["FAILED"] > 5:
                    break
        print(name, json.dumps(dict(sorted(stats.items()))))
    if mode in ("faults", "naive"):
        from multiprocessing import Pool
        jobs = [(f, dict(fault=f), secs, seed, None) for f in (sys.argv[4:] or FAULTS)] if mode == "faults" else \
               [(v + suffix, VARIANTS[v], secs, seed, kinds) for v in VARIANTS if v[0] != "c"
                for suffix, kinds in (("", None), (" growth edits only", GROW), (" cuts only", SHRINK))]
        with Pool(4) as pool:
            for name, a, o in pool.imap(hunt, jobs):
                show_ = lambda x: ("caught after %5d builds, by %s" % (x[0], x[1])) if x[1] else "NOT CAUGHT in %d builds" % x[0]
                print("%-32s state: %-75s\n%-32s output: %s" % (name, show_(a), "", show_(o)), flush=True)
