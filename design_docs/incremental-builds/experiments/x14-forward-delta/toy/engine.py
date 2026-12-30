"""State, the clean compiler (a), the digest variant (b), and the forward-delta engine (c) with its naive settings (d).

The clean compiler is written separately from the delta engine: it uses round-robin (Jacobi) fixpoints, Kosaraju's
SCC and plain recomputation, and shares with the delta engine only the pure per-spec functions of lang.py.
"""
from collections import Counter, defaultdict
import os
from lang import *

PATH = "PATHER" in os.environ      # erasure decided by a path-dependent solver, as Eco's is, instead of a greatest fixpoint

STAGES = ("rec", "b1", "b2", "fl", "cg")          # per-spec tables; value = pure function of the facts read
BASE = STAGES + ("modh", "modf", "sig", "sigi", "cw", "cm", "co", "er", "scc", "cand", "L2", "rep", "cconv",
                 "conv", "ev", "sret", "split", "clay", "utext", "trailer")
INDEX = ("reads", "R", "pred1", "pred2", "smem", "sigr", "pw", "partners", "parents", "cls", "hold", "lcall",
         "sitein", "umem")


class Work:
    """Work counters. facts: table values read, written or compared. ints: steps on integer graphs."""

    def __init__(self):
        self.units, self.c = set(), Counter()

    def spec(self, stage, s):
        self.units.add(unit(s))
        self.c["do_" + stage] += 1

    def summary(self):
        d = {"units": len(self.units), "facts": self.c["facts"], "ints": self.c["ints"], "evals": self.c["evals"]}
        d.update({k: self.c["do_" + k] for k in STAGES})
        d["asm"] = self.c["asm"]
        d["asm_specs"] = self.c["asm_specs"]
        d.update({k: self.c[k] for k in ("ints_live", "ints_scc", "modhash", "trailer")})
        return d


class State:
    def __init__(self):
        for f in BASE:
            setattr(self, f, {})
        self.L2 = set()
        self.trailer = "; layouts "
        self.reads = {k: {} for k in STAGES}
        for f in INDEX[1:]:
            setattr(self, f, {})
        self.R = {k: {} for k in STAGES}

    def val(self, kind, key):
        """the value of a fact; None or False when there is none"""
        if kind in ("body", "annot", "type"):
            return self.modf.get(unit(key), {}).get((kind, key))
        if kind == "split":
            fl = self.fl.get(key)
            return tuple(i for i in fl["fit"] if self.split.get((key, i))) if fl else ()
        if kind in ("er", "cand", "sret"):
            return getattr(self, kind).get(key, False)
        return getattr(self, kind).get(key)

    def output(self):
        return "\n".join(self.utext[u] for u in sorted(self.utext)) + "\n" + self.trailer

    def dump(self):
        """the persisted state in canonical form, one string per table"""
        return {f: canon(getattr(self, f)) for f in BASE + INDEX}


def canon(x):
    if isinstance(x, dict):
        return "{" + ",".join(sorted(canon(k) + ":" + canon(v) for k, v in x.items())) + "}"
    if isinstance(x, (set, frozenset)):
        return "<" + ",".join(sorted(canon(v) for v in x)) + ">"
    if isinstance(x, (tuple, list)):
        return "(" + ",".join(canon(v) for v in x) + ")"
    return repr(x)


DEAD = {"wraps": {}, "structs": frozenset(), "meets": frozenset(), "obs": frozenset()}


def add(ix, k, v):
    ix.setdefault(k, set()).add(v)


def rem(ix, k, v):
    s = ix.get(k)
    if s is not None:
        s.discard(v)
        if not s:
            del ix[k]


def stage_fn(stage, s, st, P, rd):
    """run one per-spec stage; every input, the spec's own previous stage included, comes through rd"""
    if stage == "rec":
        return translate(s, P, rd)                       # here s is the key
    if stage == "b1":
        return represent(rd("rec", s), rd)
    if stage == "b2":
        return inline(rd("b1", s), rd)
    if stage == "fl":
        return flow(rd("b2", s), rd)
    return codegen(s, rd("b2", s), rd)


def unit_text(st, u, W):
    ss = sorted(st.umem.get(u, ()))
    W.c["asm"] += 1
    W.c["asm_specs"] += len(ss)
    return "; unit %s\n" % u + "\n".join(st.cg[s] for s in ss)


def is_cand(st, s, P):
    return st.b1[s]["cost"] <= INLINE_COST and s not in st.scc and s != P.main


# =================================================================== (a) clean and (b) digest comparison
def clean(P, old=None, W=None):
    """Recompute everything. With `old`: variant (b), a per-spec result is reused if every fact it read has the
    same value as in `old`. All decisions are still made from all contributions."""
    W = W or Work()
    st = State()

    def run(stage, s, key=None):
        if old is not None and s in getattr(old, stage):
            rs = old.reads[stage][s]
            W.c["facts"] += len(rs) + 1
            if all(st.val(*f) == old.val(*f) for f in rs):
                st.reads[stage][s] = rs
                getattr(st, stage)[s] = getattr(old, stage)[s]
                return
        rs = set()

        def rd(kind, k):
            rs.add((kind, k))
            W.c["facts"] += 1
            return st.val(kind, k)

        W.spec(stage, s)
        v = stage_fn(stage, key or s, st, P, rd)
        getattr(st, stage)[s] = v
        st.reads[stage][s] = frozenset(rs)
        W.c["facts"] += 1

    # source facts and signatures
    for m, mod in P.mods.items():
        st.modh[m], st.modf[m] = mod.hash(), mod.facts()
        W.units.add(m)
        W.c["facts"] += len(st.modf[m])
        for d in mod.funs:
            if has_sig(P, d):
                st.sigi[d] = sig_info(P, d)
                st.sig[d] = frozenset()
    jacobi(st.sig, lambda d, g: sig_eval(st.sigi[d][0], g), W)
    # monomorphization: reachability from main
    todo = [(P.main, ())]
    while todo:
        key = todo.pop()
        s = symbol(key, P.main)
        if s not in st.rec:
            run("rec", s, key)
            todo.extend(st.rec[s]["refs"].values())
    # unions, erasure (greatest fixpoint)
    for s, r in st.rec.items():
        for t in contrib_er(r):
            c = getattr(st, t[0])
            c[t[1]] = c.get(t[1], 0) + 1
            W.c["facts"] += 1
    pay = dict(st.cw.keys())
    part = defaultdict(set)
    for a, b in st.cm:
        part[a].add(b)
        part[b].add(a)
    st.er = {t: True for t in pay}
    jacobi(st.er, lambda t, g: t not in st.co and (pay[t] not in st.er or g(pay[t])) and all(g(q) for q in part[t]), W)
    if PATH:
        e = rounds(pay, st.co, part, pay, W)
        st.er = {t: t in e for t in pay}
    for s in st.rec:
        run("b1", s)
    st.scc = kosaraju({s: r["refs"] for s, r in st.rec.items()}, W)
    for s in st.rec:
        st.cand[s] = is_cand(st, s, P)
    for s in st.rec:
        run("b2", s)
    todo = [P.main]
    while todo:
        s = todo.pop()
        W.c["ints"] += 1
        if s not in st.L2:
            st.L2.add(s)
            todo.extend(st.b2[s]["refs"])
    # election 1: equal specs share the least symbol
    best = {}
    for s in st.L2:
        k = st.b2[s]["shape"]
        if s != P.main and (k not in best or s < best[k]):
            best[k] = s
    for s in st.L2:
        st.rep[s] = s if s == P.main else best[st.b2[s]["shape"]]
        W.c["facts"] += 1
    L3 = [s for s in st.L2 if st.rep[s] == s]
    for s in L3:
        run("fl", s)
    # union with "unknown", election 2
    for s in L3:
        for m, c in st.fl[s]["clos"]:
            d = st.cconv.setdefault(m, {})
            d[c] = d.get(c, 0) + 1
            st.ev[m] = min(st.ev.get(m, s), s)
        for l in st.fl[s]["lay"]:
            st.clay[l] = st.clay.get(l, 0) + 1
        W.c["facts"] += len(st.fl[s]["clos"]) + len(st.fl[s]["lay"])
    st.conv = {m: next(iter(d)) if len(d) == 1 else None for m, d in st.cconv.items()}
    # structured returns (greatest), split parameters (least, and antitone in the structured returns)
    st.sret = {s: True for s in L3 if st.fl[s]["ret"]}
    jacobi(st.sret, lambda s, g: all(g(t) for t in st.fl[s]["leaves"]), W)
    just = defaultdict(list)
    for s in L3:
        for t, j, src in st.fl[s]["sites"]:
            just[(t, j)].append((s, src))
    st.split = {(s, i): False for s in L3 for i in st.fl[s]["fit"]}
    jacobi(st.split, lambda v, g: split_eval(st, v, g, just.get(v, ())), W)
    for s in L3:
        run("cg", s)
    index(st)
    for u in st.umem:
        st.utext[u] = unit_text(st, u, W)
    st.trailer = "; layouts " + " ".join(sorted(st.clay))
    return st, W


def rounds(pw, co, partners, start, W):
    """Deterministic but NOT monotone: rounds of simultaneous removal, as in Eco's EraseWrappers.consistentWith. A round
    drops a type with a partner that is not erased, and drops both of a wrapper and its erased payload wrapper if the
    two together would come down to a raw Int. A smaller set can thus pass where a larger one does not."""
    e = {t for t in start if t not in co}

    def strip(t):
        while t in e:
            t = pw[t]
        return t
    while True:
        drop = set()
        for t in e:
            W.c["evals"] += 1
            if any(q not in e for q in partners.get(t, ())):
                drop.add(t)
            elif pw[t] in e and strip(t) == INT:
                drop |= {t, pw[t]}
        if not drop:
            return e
        e -= drop


def split_eval(st, v, g, just):
    s, i = v
    cased, fwd = st.fl[s]["fit"][i]
    return (not st.sret.get(s, False) and (cased or any(g(x) for x in fwd))
            and any(src == "con" or g((c, src)) for c, src in just))


def contrib_er(r):
    for x in r["wraps"].items():
        yield ("cw", x)
    for x in r["meets"]:
        yield ("cm", x)
    for x in r["obs"]:
        yield ("co", x)


def jacobi(val, ev, W):
    while True:
        prev = dict(val)
        for v in val:
            W.c["evals"] += 1
            val[v] = ev(v, lambda x: prev.get(x, False))
        if prev == val:
            return


def kosaraju(g, W):
    order, seen, back = [], set(), defaultdict(list)
    for r in g:
        if r in seen:
            continue
        seen.add(r)
        stack = [(r, iter(g[r]))]
        while stack:
            n, it = stack[-1]
            for t in it:
                W.c["ints"] += 1
                if t not in seen:
                    seen.add(t)
                    stack.append((t, iter(g[t])))
                    break
            else:
                stack.pop()
                order.append(n)
    for n in g:
        for t in g[n]:
            back[t].append(n)
    out, done = {}, set()
    for r in reversed(order):
        if r in done:
            continue
        comp, stack = [], [r]
        done.add(r)
        while stack:
            n = stack.pop()
            comp.append(n)
            for t in back[n]:
                W.c["ints"] += 1
                if t not in done:
                    done.add(t)
                    stack.append(t)
        if len(comp) > 1 or r in g[r]:
            m = min(comp)
            for n in comp:
                out[n] = m
    return out


def index(st):
    """every derived index, from the base tables; the delta engine has to maintain the same content"""
    for k in STAGES:
        for s, rs in st.reads[k].items():
            for f in rs:
                add(st.R[k], f, s)
    for s, r in st.rec.items():
        for t in r["refs"]:
            add(st.pred1, t, s)
    for s in st.L2:
        for t in st.b2[s]["refs"]:
            add(st.pred2, t, s)
        if s in st.rep:
            add(st.cls, st.b2[s]["shape"], s)
    for s, m in st.scc.items():
        add(st.smem, m, s)
    for d, (_, _, consulted) in st.sigi.items():
        for g in consulted:
            add(st.sigr, g, d)
    for t, p in st.cw:
        st.pw[t] = p
        add(st.parents, p, t)
    for a, b in st.cm:
        add(st.partners, a, b)
        add(st.partners, b, a)
    for s, f in st.fl.items():
        for m, _ in f["clos"]:
            add(st.hold, m, s)
        for t in f["leaves"]:
            add(st.lcall, t, s)
        for t, j, src in f["sites"]:
            add(st.sitein, (t, j), (s, src))
        add(st.umem, unit(s), s)


# =================================================================== (c) forward delta, (d) naive settings
def tarjan(roots, succ, W):
    """SCCs of the part reachable from roots, dependencies first"""
    num, low, onst, stack, out = {}, {}, set(), [], []
    for r in roots:
        if r in num:
            continue
        num[r] = low[r] = len(num)
        stack.append(r)
        onst.add(r)
        work = [(r, iter(succ(r)))]
        while work:
            n, it = work[-1]
            for t in it:
                W.c["ints"] += 1
                if t not in num:
                    num[t] = low[t] = len(num)
                    stack.append(t)
                    onst.add(t)
                    work.append((t, iter(succ(t))))
                    break
                if t in onst:
                    low[n] = min(low[n], num[t])
            else:
                work.pop()
                if work:
                    low[work[-1][0]] = min(low[work[-1][0]], low[n])
                if low[n] == num[n]:
                    comp = []
                    while True:
                        x = stack.pop()
                        onst.discard(x)
                        comp.append(x)
                        if x == n:
                            break
                    out.append(comp)
    return out


class Delta:
    """cont: decisions continued from the old solution whatever the edit ("live1","live2","sig","er","sret","split").
    acc: continue by joining with the old value (values never go back) instead of re-evaluating.
    live: "mark" = full mark when an edge was lost; "local" = trial deletion in the cone of the lost targets;
          "refcount" = a deliberately wrong algorithm (a node dies when nothing refers to it).
    scc: "full" or "local". fault: name of one planted fault."""

    def __init__(self, st, live="local", scc="local", cont=(), acc=False, fault=None, order=None):
        import random
        self.rnd = random.Random(order) if order is not None else None    # random but fair schedule
        self.st, self.live, self.sccmode, self.cont, self.acc, self.fault = st, live, scc, cont, acc, fault

    # -- helpers
    def take(self, work):
        if self.rnd:
            i = self.rnd.randrange(len(work))
            work[i], work[-1] = work[-1], work[i]
        return work.pop()

    def rd(self, rs):
        def rd(kind, k):
            rs.add((kind, k))
            self.W.c["facts"] += 1
            return self.st.val(kind, k)
        return rd

    def store(self, stage, s, v, rs):
        st = self.st
        tab, reads, R = getattr(st, stage), st.reads[stage], st.R[stage]
        old = reads.get(s, frozenset())
        for f in old - rs:
            rem(R, f, s)
        for f in rs - old:
            add(R, f, s)
        reads[s] = frozenset(rs)
        ch = s not in tab or tab[s] != v
        tab[s] = v
        self.W.c["facts"] += 1
        if ch:
            self.chg.add((stage, s))
        return ch

    def drop(self, stage, s):
        st = self.st
        for f in st.reads[stage].pop(s):
            rem(st.R[stage], f, s)
        del getattr(st, stage)[s]

    def readers(self, stage):
        R, out = self.st.R[stage], set()
        for f in self.chg:
            self.W.c["facts"] += 1
            if self.fault == "read:%s:%s" % (stage, f[0]):
                continue
            out |= R.get(f, set())
        return out

    def run(self, stage, new=(), within=None):
        """rebuild `new` and the readers of changed facts; returns {spec: old value} of those whose value changed"""
        st, tab, out = self.st, getattr(self.st, stage), {}
        for s in sorted(self.readers(stage) | set(new)):
            if within is not None and s not in within:
                continue
            rs = set()
            self.W.spec(stage, s)
            old = tab.get(s)
            if self.store(stage, s, stage_fn(stage, s, st, self.P, self.rd(rs)), rs):
                out[s] = old
        return out

    def count(self, tab, k, n):
        """support count; returns True if the key came or went"""
        self.W.c["facts"] += 1
        c = tab.get(k, 0)
        if c + n:
            tab[k] = c + n
        else:
            del tab[k]
        return (c == 0) != (c + n == 0)

    def resolve(self, name, val, dirty, deps, rdeps, ev, start):
        """Re-solve a fixpoint after the equations of `dirty` changed. Correct mode: take the SCCs of the affected
        region, dependencies first; an SCC with a changed input is put back to `start` and solved again; if its
        values come out as they were, the change stops there. Returns the changed variables."""
        W, changed = self.W, set()
        dirty = [v for v in dirty if v in val or v in self.vars_new]
        if not dirty:
            return changed
        if self.fault == name + ":rdeps":
            rdeps = lambda v: ()
        get = lambda x: val.get(x, False)

        def evalv(v):
            W.c["evals"] += 1
            return ev(v, get)
        if name in self.cont:
            before = {v: None for v in dirty if v not in val}
            for v in before:                             # new unknowns begin at the start value
                val[v] = start
            work, n = sorted(dirty, key=repr), 0
            while work and n < 200000:
                v = work.pop()
                n += 1
                old = val[v]
                new = evalv(v)
                if self.acc:
                    new = (old and new) if start is True else (old | new if isinstance(start, frozenset) else old or new)
                if new != old:
                    before.setdefault(v, val.get(v))
                    val[v] = new
                    work.extend(rdeps(v))
            return {v for v, o in before.items() if o != val[v]}
        cone, todo = set(dirty), list(dirty)
        while todo:
            v = todo.pop()
            for w in rdeps(v):
                W.c["ints"] += 1
                if w not in cone:
                    cone.add(w)
                    todo.append(w)
        need = set(dirty)
        for comp in tarjan(sorted(cone, key=repr), lambda v: [d for d in deps(v) if d in cone], W):
            if not any(v in need for v in comp):
                continue
            old = {v: val.get(v) for v in comp}
            for v in comp:
                val[v] = start
            cs, work = set(comp), list(comp)
            while work:
                v = self.take(work)
                new = evalv(v)
                if new != val[v]:
                    val[v] = new
                    work.extend(w for w in rdeps(v) if w in cs)
            for v in comp:
                if old[v] != val[v]:
                    changed.add(v)
                    need.update(rdeps(v))
        return changed

    def shrink(self, name, live, lost, succ, pred, root):
        """the members of `live` that are no longer reachable, given the targets that lost a reference"""
        W = self.W
        lost = [t for t in lost if t in live]
        if not lost or name in self.cont:
            return set()
        if self.live == "refcount":
            dead, todo = set(), lost
            while todo:
                n = todo.pop()
                if n != root and n not in dead and not (pred.get(n, set()) - dead):
                    dead.add(n)
                    todo.extend(succ(n))
            return dead
        if self.live == "mark":
            seen, todo = {root}, [root]
            while todo:
                for t in succ(todo.pop()):
                    W.c["ints"] += 1
                    if t not in seen:
                        seen.add(t)
                        todo.append(t)
            return {s for s in live if s not in seen}
        cone, todo = set(lost), list(lost)
        while todo:
            for t in succ(todo.pop()):
                W.c["ints"] += 1
                if t not in cone:
                    cone.add(t)
                    todo.append(t)
        ok = set()
        for n in cone:
            if n == root:
                ok.add(n)
            for p in pred.get(n, ()):
                W.c["ints"] += 1
                if p not in cone:
                    ok.add(n)
                    break
        todo = list(ok)
        while todo:
            for t in succ(todo.pop()):
                W.c["ints"] += 1
                if t not in ok:
                    ok.add(t)
                    todo.append(t)
        return cone - ok

    # -- the build
    def build(self, P):
        self.W = W = Work()
        self.P, self.chg, self.vars_new = P, set(), set()
        st, chg, F = self.st, self.chg, self.fault
        # ---- 0 source facts: only modules whose hash differs are opened
        sigdirty = set()
        for m in set(st.modh) | set(P.mods):
            W.c["modhash"] += 1
            new = P.mods.get(m)
            if new and st.modh.get(m) == new.hash():
                continue
            W.units.add(m)
            a, b = st.modf.pop(m, {}), new.facts() if new else {}
            for f in set(a) | set(b):
                W.c["facts"] += 1
                if a.get(f) != b.get(f):
                    chg.add(f)
            if new:
                st.modh[m], st.modf[m] = new.hash(), b
            else:
                del st.modh[m]
        # ---- 0b signatures (least fixpoint over definitions)
        for kind, d in list(chg):
            if kind in ("body", "annot"):
                if d in st.sigi:
                    for g in st.sigi.pop(d)[2]:
                        rem(st.sigr, g, d)
                if st.modf.get(unit(d), {}).get(("annot", d)) and has_sig(P, d):
                    sigdirty.add(d)
                elif d in st.sig:
                    del st.sig[d]
                    chg.add(("sig", d))
                if kind == "annot" and F != "sig:annot":     # a caller's flow tree reads the annotation
                    sigdirty |= st.sigr.get(d, set())
        sigdirty = {d for d in sigdirty if st.modf.get(unit(d), {}).get(("annot", d)) and has_sig(P, d)}
        for d in sigdirty:
            if d in st.sigi:
                for g in st.sigi[d][2]:
                    rem(st.sigr, g, d)
            st.sigi[d] = sig_info(P, d)
            for g in st.sigi[d][2]:
                add(st.sigr, g, d)
        self.vars_new = sigdirty
        for d in self.resolve("sig", st.sig, sigdirty, lambda d: st.sigi[d][1], lambda d: [g for g in st.sigr.get(d, ()) if d in st.sigi[g][1]],
                              lambda d, g: sig_eval(st.sigi[d][0], g), frozenset()):
            chg.add(("sig", d))
        # ---- 1 monomorphization: growth first, then deletion
        old, lost, bad = {}, set(), {}
        todo = [(s, st.rec[s]["key"]) for s in self.readers("rec")]
        if P.main not in st.rec:
            todo.append((P.main, (P.main, ())))
        while todo:
            s, key = self.take(todo)
            if s in old:
                continue
            old[s] = o = st.rec.get(s)
            rs = set()
            W.spec("rec", s)
            try:
                v = translate(key, P, self.rd(rs))
            except CompileError as e:                    # allowed only if the spec turns out to be dead
                v, bad[s] = {**(o or DEAD), "refs": {}, "key": key}, e
            self.store("rec", s, v, rs)
            oref = o["refs"] if o else {}
            for t in oref:
                if t not in v["refs"]:
                    rem(st.pred1, t, s)
                    lost.add(t)
            for t, k in v["refs"].items():
                if t not in oref:
                    add(st.pred1, t, s)
                    if t not in st.rec and t not in old:
                        todo.append((t, k))
        i0 = W.c["ints"]
        dead1 = self.shrink("live1", st.rec, lost, lambda s: st.rec[s]["refs"], st.pred1, P.main)
        W.c["ints_live"] += W.c["ints"] - i0
        for s in bad:
            if s not in dead1:
                raise bad[s]
        for s in dead1:
            old.setdefault(s, st.rec[s])
        edges = {s for s, o in old.items() if o is None or s in dead1 or o["refs"].keys() != st.rec[s]["refs"].keys()}
        # ---- 2 unions with support counts, and the erasure (greatest fixpoint)
        dirty, gone = set(), set()
        for s, o in old.items():
            n = {} if s in dead1 else set(contrib_er(st.rec[s]))
            p = set(contrib_er(o)) if o else set()
            for sign, xs in ((-1, p - set(n)), (1, set(n) - p)):
                if sign < 0 and F == "dec:erase":
                    continue
                for tab, x in xs:
                    if self.count(getattr(st, tab), x, sign):
                        dirty.add((tab, x))
        touched = set()
        for tab, x in dirty:
            here = x in getattr(st, tab)
            if tab == "co":
                touched.add(x)
            elif tab == "cm":
                a, b = x
                (add if here else rem)(st.partners, a, b)
                (add if here else rem)(st.partners, b, a)
                touched |= {a, b}
            else:
                (add if here else rem)(st.parents, x[1], x[0])
                touched.add(x[0])
        for tab, x in dirty:
            if tab == "cw" and x not in st.cw and st.pw.get(x[0]) == x[1]:
                del st.pw[x[0]]
        for tab, x in dirty:
            if tab == "cw" and x in st.cw:
                st.pw[x[0]] = x[1]
        for t in list(touched):
            if t in st.er and t not in st.pw:
                del st.er[t]
                chg.add(("er", t))
            if (t in st.pw) != (t in st.er):
                touched |= st.parents.get(t, set()) | st.partners.get(t, set())
        for t in list(touched):
            if t not in st.pw:
                touched |= {q for q in st.parents.get(t, set()) | st.partners.get(t, set())}
        self.vars_new = {t for t in touched if t in st.pw}
        if F == "er:inputs":
            touched = {t for t in touched if t not in st.er}
        if PATH and dirty:                               # the inputs differ: solve from the start (else keep the answer)
            e = rounds(st.pw, st.co, st.partners, [t for t in st.pw if st.er.get(t, True)] if "er" in self.cont else st.pw, W)
            for t in st.pw:
                if st.er.get(t) != (t in e):
                    st.er[t] = t in e
                    chg.add(("er", t))
        adj = lambda t: [q for q in st.partners.get(t, ()) if q in st.pw]
        for t in self.resolve("er", st.er, () if PATH else {t for t in touched if t in st.pw},
                              lambda t: adj(t) + ([st.pw[t]] if st.pw[t] in st.pw else []),
                              lambda t: adj(t) + [q for q in st.parents.get(t, ())],
                              lambda t, g: t not in st.co and (st.pw[t] not in st.pw or g(st.pw[t])) and all(g(q) for q in adj(t)),
                              True):
            chg.add(("er", t))
        # ---- drop the dead
        for s in dead1:
            for t in st.rec[s]["refs"]:
                rem(st.pred1, t, s)
        lost2, b2old = set(), {}
        L2out = set()
        for s in dead1:
            if s in st.L2:
                self.leave2(s)
                L2out.add(s)
                lost2 |= st.b2[s]["refs"]
                b2old[s] = st.b2[s]
            for k in ("rec", "b1", "b2"):
                if s in getattr(st, k):
                    self.drop(k, s)
            st.cand.pop(s, None)
        new1 = {s for s, o in old.items() if o is None and s not in dead1}
        # ---- 3 representation
        b1c = self.run("b1", new1)
        # ---- 4a recursion (SCC) on the integer graph
        cyc = set()
        i0 = W.c["ints"]
        if edges and F != "scc":
            roots = set(edges)
            for s in edges:
                if s in st.scc:
                    roots |= st.smem[st.scc[s]]
            before = {s: st.scc.get(s) for s in roots}
            if self.sccmode == "full":
                before.update((s, st.scc.get(s)) for s in st.rec)
                roots = set(st.rec) | set(before)
            for s in before:
                self.setscc(s, None)
            for comp in tarjan(sorted(s for s in roots if s in st.rec), lambda s: st.rec[s]["refs"], W):
                m = min(comp) if len(comp) > 1 or comp[0] in st.rec[comp[0]]["refs"] else None
                for s in comp:
                    before.setdefault(s, st.scc.get(s))
                    self.setscc(s, m)
            cyc = {s for s, o in before.items() if s in st.rec and (o is None) != (st.scc.get(s) is None)}
        W.c["ints_scc"] += W.c["ints"] - i0
        if F in ("scc:opened", "scc:closed"):            # forget specs that were not translated again and left / joined a cycle
            cyc = {s for s in cyc if s in old or (s in st.scc) != (F == "scc:closed")}
        for s in set(b1c) | cyc:
            c = is_cand(st, s, P)
            W.c["facts"] += 1
            if st.cand.get(s) != c:
                st.cand[s] = c
                chg.add(("cand", s))
        # ---- 4b inlining
        b2c = self.run("b2", new1)
        # ---- 5 liveness after inlining
        i0 = W.c["ints"]
        added2, todo = set(), [] if P.main in st.L2 else [P.main]
        for s, o in b2c.items():
            if s in st.L2:
                n, p = st.b2[s]["refs"], o["refs"]
                for t in p - n:
                    rem(st.pred2, t, s)
                    lost2.add(t)
                for t in n - p:
                    add(st.pred2, t, s)
                    todo.append(t)
                b2old[s] = o
        while todo:
            s = self.take(todo)
            W.c["ints"] += 1
            if s in st.L2:
                continue
            st.L2.add(s)
            added2.add(s)
            for t in st.b2[s]["refs"]:
                add(st.pred2, t, s)
                todo.append(t)
        dead2 = self.shrink("live2", st.L2, lost2, lambda s: st.b2[s]["refs"], st.pred2, P.main)
        W.c["ints_live"] += W.c["ints"] - i0
        # ---- 6a election 1: equal specs
        shapes = set()
        for s, o in b2old.items():
            shapes.add(o["shape"])
            rem(st.cls, o["shape"], s)
            if s in st.L2 and s not in dead2:
                add(st.cls, st.b2[s]["shape"], s)
                shapes.add(st.b2[s]["shape"])
        for s in added2 - dead2:
            add(st.cls, st.b2[s]["shape"], s)
            shapes.add(st.b2[s]["shape"])
        for s in dead2:
            self.leave2(s)
            st.L2.discard(s)
            shapes.add(st.b2[s]["shape"])
            rem(st.cls, st.b2[s]["shape"], s)
            L2out.add(s)
        for k in shapes:
            mem = st.cls.get(k, set())
            r = min((s for s in mem if s != P.main), default=None)
            if F == "elect":
                r = min((s for s in mem if s != P.main and st.rep.get(s) == s), default=r)
            for s in mem:
                W.c["facts"] += 1
                v = s if s == P.main else r
                if st.rep.get(s) != v:
                    st.rep[s] = v
                    chg.add(("rep", s))
        # ---- 6b contributions of the emitted specs
        flold = {}
        cand3 = {s for k in shapes for s in st.cls.get(k, ())} | L2out
        new3 = set()
        for s in cand3:
            isin = st.rep.get(s) == s and s in st.L2
            if s in st.fl and not isin:
                flold[s] = st.fl[s]
                self.drop("fl", s)
                self.drop("cg", s)
                rem(st.umem, unit(s), s)
                chg.add(("umem", unit(s)))
            elif isin and s not in st.fl:
                new3.add(s)
                add(st.umem, unit(s), s)
                chg.add(("umem", unit(s)))
        flold.update(self.run("fl", new3))
        # ---- 7 conventions (union with "unknown"), election 2 (evaluators), layouts
        mem, trailer = set(), False
        for s, o in flold.items():
            n = st.fl.get(s) or {"clos": frozenset(), "lay": frozenset()}
            p = o or {"clos": frozenset(), "lay": frozenset()}
            for m, c in p["clos"] - n["clos"]:
                rem(st.hold, m, s)
                mem.add(m)
                if F != "dec:conv":
                    self.count(st.cconv[m], c, -1)
            for m, c in n["clos"] - p["clos"]:
                mem.add(m)
                self.count(st.cconv.setdefault(m, {}), c, 1)
            for m, _ in n["clos"]:
                add(st.hold, m, s)
            for l in p["lay"] - n["lay"]:
                if F != "dec:lay":
                    trailer |= self.count(st.clay, l, -1)
            for l in n["lay"] - p["lay"]:
                trailer |= self.count(st.clay, l, 1)
        for m in mem:
            d = st.cconv.get(m)
            if not d:
                st.cconv.pop(m, None)
            c = next(iter(d)) if d and len(d) == 1 else None
            if (c != st.conv.get(m)) or bool(d) != (m in st.conv):
                chg.add(("conv", m))
            if d:
                st.conv[m] = c
            else:
                st.conv.pop(m, None)
            e = min(st.hold.get(m, ()), default=None)
            W.c["facts"] += 2 + len(st.hold.get(m, ()))
            if F == "elect2" and st.ev.get(m) in st.hold.get(m, ()):
                e = st.ev[m]
            if st.ev.get(m) != e:
                chg.add(("ev", m))
                if e is None:
                    del st.ev[m]
                else:
                    st.ev[m] = e
        # ---- 8a structured returns (greatest fixpoint)
        dirty, dsplit = set(), set()
        none = {"ret": None, "leaves": frozenset(), "sites": frozenset(), "fit": {}}
        for s, o in flold.items():
            n, p = st.fl.get(s) or none, o or none
            for t in p["leaves"] - n["leaves"]:
                rem(st.lcall, t, s)
            for t in n["leaves"] - p["leaves"]:
                add(st.lcall, t, s)
            for t, j, src in p["sites"] - n["sites"]:
                rem(st.sitein, (t, j), (s, src))
            for t, j, src in n["sites"] - p["sites"]:
                add(st.sitein, (t, j), (s, src))
            if F != "split:sites":
                dsplit |= {(t, j) for t, j, _ in p["sites"] | n["sites"]}
            for i in p["fit"]:
                if i not in n["fit"] and (s, i) in st.split:
                    del st.split[(s, i)]
                    dsplit |= self.split_r(s, i)
            dsplit |= {(s, i) for i in n["fit"]}
            if p["fit"] != n["fit"]:
                chg.add(("split", s))
            if n["ret"]:
                dirty.add(s)
            elif s in st.sret:
                if st.sret.pop(s):
                    chg.add(("sret", s))
            if bool(n["ret"]) != bool(p["ret"]):
                dirty |= st.lcall.get(s, set())
        isv = lambda s: s in st.fl and st.fl[s]["ret"]
        self.vars_new = {s for s in dirty if isv(s)}
        for s in self.resolve("sret", st.sret, self.vars_new, lambda s: st.fl[s]["leaves"],
                              lambda s: [c for c in st.lcall.get(s, ()) if isv(c)],
                              lambda s, g: all(g(t) for t in st.fl[s]["leaves"]), True):
            chg.add(("sret", s))
        # ---- 8b split parameters (least fixpoint; antitone in 8a, so it runs after 8a is final)
        if F != "split:sret":
            for kind, s in chg:
                if kind == "sret" and s in st.fl:
                    dsplit |= {(s, i) for i in st.fl[s]["fit"]}
        isp = lambda v: v[0] in st.fl and v[1] in st.fl[v[0]]["fit"]
        self.vars_new = {v for v in dsplit if isp(v)}
        for v in self.resolve("split", st.split, self.vars_new,
                              lambda v: list(st.fl[v[0]]["fit"][v[1]][1]) + [(c, x) for c, x in st.sitein.get(v, ()) if x != "con"],
                              lambda v: [w for w in self.split_r(*v) if isp(w)],
                              lambda v, g: split_eval(st, v, g, st.sitein.get(v, ())), False):
            chg.add(("split", v[0]))
        # ---- 9 code, units, output
        for s in self.run("cg", new3):
            chg.add(("umem", unit(s)))
        for kind, u in chg:
            if kind == "umem" and F != "asm":
                if u in st.umem:
                    st.utext[u] = unit_text(st, u, W)
                else:
                    st.utext.pop(u, None)
        if trailer:
            W.c["trailer"] += len(st.clay)
            st.trailer = "; layouts " + " ".join(sorted(st.clay))
        return st, W

    def split_r(self, s, i):
        """variables whose equation reads split(s,i): those that hand a parameter to it, and those it justifies"""
        st = self.st
        out = {(c, x) for c, x in st.sitein.get((s, i), ()) if x != "con"}
        if s in st.fl:
            out |= {(t, j) for t, j, x in st.fl[s]["sites"] if x == i}
        return out

    def leave2(self, s):
        """s leaves the set that is live after inlining"""
        st = self.st
        st.L2.discard(s)
        for t in st.b2[s]["refs"]:
            rem(st.pred2, t, s)
        st.rep.pop(s, None)

    def setscc(self, s, m):
        st = self.st
        o = st.scc.get(s)
        if o == m:
            return
        if o is not None:
            rem(st.smem, o, s)
            del st.scc[s]
        if m is not None:
            st.scc[s] = m
            add(st.smem, m, s)

