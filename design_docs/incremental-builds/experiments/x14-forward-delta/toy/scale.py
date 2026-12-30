"""Work after one-function edits as the program grows: scale.py MODULES [EDITS] [SEED]. Counts, not seconds."""
import os, sys, time, json, statistics, gc
from test import *

LIB, WIN = 2, 3


class At(Gen):
    """edits only inside one module"""
    at = None

    def pick(self, P):
        ds = [d for d in P.mods[self.at].funs if d not in (P.main, self.at + ".root")]
        return self.r.choice(ds)


    def types_of(self, P, upto):
        ms = list(P.mods)                                 # new code mentions types of the library and of its own module
        return [t for m in dict.fromkeys(ms[:LIB] + [ms[min(upto, len(ms) - 1)]]) for t in P.mods[m].types]


def window(P, names, i):
    ks = names[:LIB] + names[max(LIB, i - WIN): i + 1]
    return Program({k: P.mods[k] for k in dict.fromkeys(ks) if k in P.mods}, None)


def add_root(g, W, m):
    """root adds up a call of every function of the module"""
    e = ("int", 0)
    for d in list(W.mods[m].funs):
        e = ("add", e, g.callv(W, d))
    return g.with_fun(W, m + ".root", (((), INT), e))


def build(nmod, seed):
    g = At(seed)
    names = ["M%05d" % i for i in range(nmod)]
    P = Program({}, None)
    for i, m in enumerate(names):
        g.focus = g.r.random() < .5
        W = g.add_module(window(P, names, i), m, 8, 2)
        W = add_root(g, W, m)
        P.mods[m] = W.mods[m]
    level, k = [m + ".root" for m in names], 0            # a tree of sums, so that main stays small
    funs = {}
    while len(level) > 1:
        nxt = []
        for i in range(0, len(level), 10):
            d, k = "Z.t%d" % k, k + 1
            e = ("int", 0)
            for x in level[i:i + 10]:
                e = ("add", e, ("call", x, ()))
            funs[d] = (((), INT), e)
            nxt.append(d)
        level = nxt
    funs["Z.main"] = (((), INT), ("call", level[0], ()))
    P.mods["Z"] = Module({}, funs)
    P.main = "Z.main"
    return g, names, P


def main():
    nmod, edits, seed = int(sys.argv[1]), int(sys.argv[2]) if len(sys.argv) > 2 else 20, int(sys.argv[3]) if len(sys.argv) > 3 else 1
    gc.disable()
    t0 = time.time()
    g, names, P = build(nmod, seed)
    t1 = time.time()
    st, W = clean(P)
    nf = sum(len(m.funs) for m in P.mods.values())
    edges = sum(len(r["refs"]) for r in st.rec.values())
    print("modules %d, functions %d, live specs %d, edges %d, after inlining %d, emitted %d   [generate %.0f s, clean %.0f s]" % (
        len(P.mods), nf, len(st.rec), edges, len(st.L2), len(st.fl), t1 - t0, time.time() - t1), flush=True)
    print("(a) clean        ", json.dumps(W.summary()), flush=True)
    rows = []
    kinds = [("one function", ["const", "body", "cut", "lambda", "grow", "leaf"])] * edits + [("library function", ["const", "lambda", "cut"])] * 4 + [("a type", ["field"])] * 3
    first = True
    for i, (what, ks) in enumerate(kinds):
        j = g.r.randrange(LIB + 5, nmod) if what != "library function" else g.r.randrange(LIB)
        g.at = names[j]
        for _ in range(60):
            W0 = window(P, names, j)
            W0.main = names[j] + ".root"
            try:
                if what == "a type":
                    k, W1 = "field", type_edit(g, W0)
                else:
                    k, W1 = g.edit(W0, (), ks)
            except (GenFail, IndexError, CompileError, ValueError):
                continue
            if W1 is None or W1 is W0:
                continue
            Q = Program({**P.mods, **{m: x for m, x in W1.mods.items() if x is not W0.mods[m]}}, P.main)
            if sum(Q.mods[m] is not P.mods[m] for m in Q.mods) == 0:
                continue
            if Q.mods[names[j]].hash() != P.mods[names[j]].hash():
                break
        else:
            continue
        if first:
            _, Wb = clean(Q, st)
            print("(b) digest       ", json.dumps(Wb.summary()), flush=True)
            first = False
        t = time.time()
        backup = P
        try:
            st, Wc = Delta(st, **(VARIANTS[os.environ.get("VARIANT", "c-local")])).build(Q)
        except CompileError:                              # the edit does not compile: start again from the last program
            st, _ = clean(backup)
            continue
        s = Wc.summary()
        s["ms"] = round(1000 * (time.time() - t), 1)
        # what the same edit costs with a full mark and a full SCC: every live node and edge once each
        rows.append((what, k, s))
        P = Q
    ref, _ = clean(P)
    print("after %d edits on one cache, tables that differ from a clean build: %s" % (len(rows), diff(st, ref) or "none"), flush=True)
    for what in dict.fromkeys(w for w, _, _ in rows):
        rs = [s for w, _, s in rows if w == what]
        print("(c) %-16s n=%d " % (what, len(rs)), " ".join("%s %g/%g" % (f, statistics.median(r[f] for r in rs), max(r[f] for r in rs)) for f in rs[0]), flush=True)
    e2 = sum(len(st.b2[s]["refs"]) for s in st.L2)
    print("full mark twice + full SCC would be %d integer steps" % (sum(len(r["refs"]) for r in st.rec.values()) * 2 + e2))
    json.dump(rows, open("/tmp/ic/toy/trash/scale_%d_%d.json" % (nmod, seed), "w"))


def type_edit(g, W0):
    """add an Int field to a one-constructor type of the module, only if the module alone uses it"""
    m = g.at
    ts = [t for t in W0.mods[m].types if len(W0.typ(t)[1]) == 1]
    keep, g.types_of = g.types_of, lambda P, upto: ts
    try:
        return g.e_field(W0, ())                          # constructors used in other modules: the edit is thrown out as invalid
    finally:
        g.types_of = keep


if __name__ == "__main__":
    main()
