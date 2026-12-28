"""The toy language and every PURE per-spec function of the toy global phase.

Each per-spec function is a function of (its own input, the facts it asks for through `rd(kind, key)`).
`rd` records what was asked, so the dependency sets are found by running, not written down by hand.

Types   ("I",) Int | ("v",i) type variable | ("F",arg,ret,members) function with its lambda set | ("C",name,args)
Exprs   ("int",n) ("var",x) ("add",a,b) ("if",c,a,b) ("let",x,e,b) ("lam",x,T,b) ("app",f,a) ("call",def,args)
        ("con",tname,ctor,targs,args) ("case",e,((ctor,vars,body),..),default) ("kernel",k,e)
Decls   type: (nparams, ((ctorname,(fieldtype,..)),..))      function: ((paramtypes, ret), body); parameters are p0, p1, ..
"""
import hashlib

INT = ("I",)
INLINE_COST = 7
INLINE_FUEL = 24


class CompileError(Exception):
    pass


def h(x):
    return hashlib.blake2b(repr(x).encode(), digest_size=8).hexdigest()


class Module:
    __slots__ = ("types", "funs", "_h", "_f")

    def __init__(self, types, funs):
        self.types, self.funs, self._h, self._f = types, funs, None, None

    def facts(self):
        """fact -> hash, for every fact of the source that a translation can read"""
        if self._f is None:
            f = {}
            for t, d in self.types.items():
                f[("type", t)] = h(d)
            for n, (an, body) in self.funs.items():
                f[("annot", n)] = h(an)
                f[("body", n)] = h(body)
            self._f = f
        return self._f

    def hash(self):
        if self._h is None:
            self._h = h(sorted(self.facts().items()))
        return self._h


class Program:
    def __init__(self, mods, main):
        self.mods, self.main = mods, main

    def fun(self, d):
        m = self.mods.get(unit(d))
        r = m and m.funs.get(d)
        if not r:
            raise CompileError("no function " + d)
        return r

    def typ(self, t):
        m = self.mods.get(unit(t))
        r = m and m.types.get(t)
        if not r:
            raise CompileError("no type " + t)
        return r

    def with_mod(self, name, mod):
        mods = dict(self.mods)
        mods[name] = mod
        return Program(mods, self.main)


def unit(name):
    return name.split(".", 1)[0]


# ---------------------------------------------------------------- types
def subst(t, b):
    k = t[0]
    if k == "v":
        if t[1] not in b:
            raise CompileError("type variable not determined by the arguments")
        return b[t[1]]
    if k == "F":
        return ("F", subst(t[1], b), subst(t[2], b), t[3])
    if k == "C" and t[2]:
        return ("C", t[1], tuple(subst(a, b) for a in t[2]))
    return t


def join(a, b):
    if a == b:
        return a
    if a[0] != b[0] or (a[0] == "C" and a[1] != b[1]):
        raise CompileError("type clash %r %r" % (a, b))
    if a[0] == "F":
        return ("F", join(a[1], b[1]), join(a[2], b[2]), tuple(sorted(set(a[3]) | set(b[3]))))
    return ("C", a[1], tuple(join(x, y) for x, y in zip(a[2], b[2])))


def match(p, t, b):
    k = p[0]
    if k == "v":
        b[p[1]] = join(b[p[1]], t) if p[1] in b else t
    elif k != t[0] or (k == "C" and p[1] != t[1]):
        raise CompileError("mismatch %r %r" % (p, t))
    elif k == "F":
        match(p[1], t[1], b)
        match(p[2], t[2], b)
    elif k == "C":
        for x, y in zip(p[2], t[2]):
            match(x, y, b)


def symbol(key, main):
    return main if key[0] == main else key[0] + "$" + h(key)


def label(d, body):
    """number the lambdas of a definition, in source order: ("lam",x,T,b) -> ("lam",x,T,b,member)"""
    n = [0]

    def go(e):
        k = e[0]
        if k in ("int", "var"):
            return e
        if k == "lam":
            m = "%s/%d" % (d, n[0])
            n[0] += 1
            return ("lam", e[1], e[2], go(e[3]), m)
        if k == "let":
            return ("let", e[1], go(e[2]), go(e[3]))
        if k == "call":
            return ("call", e[1], tuple(go(a) for a in e[2]))
        if k == "con":
            return ("con", e[1], e[2], e[3], tuple(go(a) for a in e[4]))
        if k == "case":
            return ("case", go(e[1]), tuple((c, vs, go(b)) for c, vs, b in e[2]), go(e[3]))
        if k == "kernel":
            return ("kernel", e[1], go(e[2]))
        return (k,) + tuple(go(a) for a in e[1:])

    return go(body)


# ---------------------------------------------------------------- signatures: which lambdas a definition can return
def has_sig(P, d):
    return P.fun(d)[0][1][0] == "F"


def sig_info(P, d):
    """The equation of sig(d) as a flow tree, the signatures it reads, and the annotations it reads. Atoms: member name, or parameter index."""
    (pts, _), body = P.fun(d)
    env = {"p%d" % i: ("set", (i,)) for i, t in enumerate(pts) if t[0] == "F"}
    deps, consulted = set(), set()

    def go(e, env):
        k = e[0]
        if k == "call":
            consulted.add(e[1])
        if k == "lam":
            return ("set", (e[4],))
        if k == "var":
            return env.get(e[1], ("set", ()))
        if k == "let":
            return go(e[3], {**env, e[1]: go(e[2], env)})
        if k == "if":
            return ("or", go(e[2], env), go(e[3], env))
        if k == "case":
            return ("or",) + tuple(go(b, env) for _, _, b in e[2]) + (go(e[3], env),)
        if k == "call" and P.fun(e[1])[0][1][0] == "F":
            deps.add(e[1])
            return ("call", e[1], tuple(go(a, env) for a in e[2]))
        return ("set", ())

    return go(label(d, body), env), frozenset(deps), frozenset(consulted)


def sig_eval(tree, get):
    k = tree[0]
    if k == "set":
        return frozenset(tree[1])
    if k == "or":
        return frozenset().union(*(sig_eval(t, get) for t in tree[1:]))
    out = set()
    for a in get(tree[1]):
        out |= {a} if isinstance(a, str) else sig_eval(tree[2][a], get)
    return frozenset(out)


# ---------------------------------------------------------------- stage 1: translation of one (definition, type) key
def translate(key, P, rd):
    d, args = key
    rd("annot", d)
    rd("body", d)
    (pts, rett), body = P.fun(d)
    bind = {}
    if len(pts) != len(args):                            # a stale key, asked for before we know it is dead
        raise CompileError("arity of " + d)
    for p, a in zip(pts, args):
        match(p, a, bind)
    wraps, structs, meets, obs, refs, noted = {}, set(), set(), set(), {}, set()

    def decl(name):
        rd("type", name)
        return P.typ(name)

    def note(t):
        if t in noted:
            return
        noted.add(t)
        if t[0] == "F":
            note(t[1])
            note(t[2])
        elif t[0] == "C":
            n, cs = decl(t[1])
            for a in t[2]:
                note(a)
            if len(cs) == 1:
                fs = [subst(f, dict(enumerate(t[2]))) for f in cs[0][1]]
                if len(fs) == 1:
                    wraps[t] = fs[0]
                    note(fs[0])
                elif len(fs) > 1:
                    structs.add(t)

    def meet(a, b):
        if a == b:
            return
        note(a)
        note(b)
        if a[0] == "F":
            meet(a[1], b[1])
            meet(a[2], b[2])
        elif a[0] == "C":
            if a in wraps:
                meets.add((a, b) if a < b else (b, a))
            for x, y in zip(a[2], b[2]):
                meet(x, y)

    def observe(t):
        if t in obs:
            return
        if t[0] == "C":
            obs.add(t)
            note(t)
            for _, fs in decl(t[1])[1]:
                for f in fs:
                    observe(subst(f, dict(enumerate(t[2]))))
        elif t[0] == "F":
            observe(t[1])
            observe(t[2])

    def merge(ts):
        t = ts[0]
        for x in ts[1:]:
            t = join(t, x)
        for x in ts:
            meet(x, t)
        return t

    def tr(e, env):
        k = e[0]
        if k == "int":
            return e, INT
        if k == "var":
            return e, env[e[1]]
        if k == "add":
            return ("add", tr(e[1], env)[0], tr(e[2], env)[0]), INT
        if k == "let":
            a, at = tr(e[2], env)
            b, bt = tr(e[3], {**env, e[1]: at})
            return ("let", e[1], a, b), bt
        if k == "if":
            c, _ = tr(e[1], env)
            a, at = tr(e[2], env)
            b, bt = tr(e[3], env)
            return ("if", c, a, b), merge([at, bt])
        if k == "lam":
            pt = subst(e[2], bind)
            b, bt = tr(e[3], {**env, e[1]: pt})
            note(pt)
            note(bt)
            return ("lam", e[4], e[1], pt, bt, b), ("F", pt, bt, (e[4],))
        if k == "app":
            f, ft = tr(e[1], env)
            a, at = tr(e[2], env)
            if ft[0] != "F":
                raise CompileError("not a function")
            j = join(ft[1], at)
            meet(at, j)
            meet(ft[1], j)
            note(ft[1])
            note(ft[2])
            return ("app", f, a, ft[3], ft[1], ft[2]), ft[2]
        if k == "call":
            g = e[1]
            rd("annot", g)
            gp, gr = P.fun(g)[0]
            irs, ats, b = [], [], {}
            for a, p in zip(e[2], gp):
                i, t = tr(a, env)
                irs.append(i)
                ats.append(t)
                match(p, t, b)
            kt = tuple(join(subst(p, b), t) for p, t in zip(gp, ats))
            for t, u in zip(ats, kt):
                meet(t, u)
            r = subst(gr, b)
            if gr[0] == "F":
                s = set()
                for a in rd("sig", g):
                    s |= {a} if isinstance(a, str) else set(kt[a][3])
                r = ("F", r[1], r[2], tuple(sorted(s)))
            gk = (g, kt)
            sym = symbol(gk, P.main)
            refs[sym] = gk
            return ("call", sym, tuple(irs)), r
        if k == "con":
            _, cs = decl(e[1])
            idx = [c for c, _ in cs].index(e[2])
            fts = cs[idx][1]
            b = {i: subst(t, bind) for i, t in enumerate(e[3])}
            irs, ats = [], []
            for a, ft in zip(e[4], fts):
                i, t = tr(a, env)
                irs.append(i)
                ats.append(t)
                match(ft, t, b)
            t = ("C", e[1], tuple(b[i] for i in range(len(e[3]))))
            note(t)
            fi = tuple(subst(f, b) for f in fts)
            for x, y in zip(ats, fi):
                meet(x, y)
                note(y)
            return ("con", t, idx, fi, tuple(irs)), t
        if k == "case":
            s, t = tr(e[1], env)
            if t[0] != "C":
                raise CompileError("not a custom type")
            _, cs = decl(t[1])
            names = [c for c, _ in cs]
            b = dict(enumerate(t[2]))
            note(t)
            brs, ts = [], []
            for c, vs, body in e[2]:
                idx = names.index(c)
                i, bt = tr(body, {**env, **{v: subst(f, b) for v, f in zip(vs, cs[idx][1])}})
                brs.append((idx, vs, i))
                ts.append(bt)
            i, bt = tr(e[3], env)
            return ("case", t, s, tuple(brs), i), merge(ts + [bt])
        if k == "kernel":
            a, t = tr(e[2], env)
            observe(t)
            note(t)
            return ("kernel", e[1], a, t), INT
        raise AssertionError(k)

    ir, bt = tr(label(d, body), {"p%d" % i: a for i, a in enumerate(args)})
    rt = subst(rett, bind)
    rt = join(bt, rt)
    for t in args + (rt, bt):
        note(t)
    meet(bt, rt)
    return {"key": key, "ir": ir, "ret": rt, "refs": dict(sorted(refs.items())), "wraps": wraps,
            "structs": frozenset(structs), "meets": frozenset(meets), "obs": frozenset(obs)}


# ---------------------------------------------------------------- stage 3: representation (consults the erasure)
def represent(rec, rd):
    wraps = rec["wraps"]

    def strip(t):
        while t in wraps and rd("er", t):
            t = wraps[t]
        return t

    def kind(t):
        return "i" if strip(t) == INT else "b"

    n = [0]

    def go(e):
        n[0] += 1
        k = e[0]
        if k in ("int", "var"):
            return e
        if k == "let":
            return ("let", e[1], go(e[2]), go(e[3]))
        if k == "lam":
            return ("lam", e[1], e[2], kind(e[3]) + kind(e[4]), go(e[5]))
        if k == "app":
            return ("app", go(e[1]), go(e[2]), e[3], kind(e[4]) + kind(e[5]))
        if k == "call":
            return ("call", e[1], tuple(go(a) for a in e[2]))
        if k == "con":
            if e[1] in wraps and rd("er", e[1]):
                return go(e[4][0])
            return ("con", "%s#%d:%s" % (e[1][1], e[2], "".join(map(kind, e[3]))), e[2], tuple(go(a) for a in e[4]))
        if k == "case":
            s = go(e[2])
            if e[1] in wraps and rd("er", e[1]):
                if e[3]:
                    return ("let", e[3][0][1][0], s, go(e[3][0][2]))
                return ("let", "_", s, go(e[4]))
            return ("case", s, tuple((t, vs, go(b)) for t, vs, b in e[3]), go(e[4]))
        if k == "kernel":
            return ("kernel", e[1], go(e[2]), kind(e[3]))
        return (k,) + tuple(go(a) for a in e[1:])

    def struct(t):
        t = strip(t)
        return t[1] if t in rec["structs"] else None

    ir = go(rec["ir"])
    args = rec["key"][1]
    return {"ir": ir, "cost": n[0], "kinds": "".join(map(kind, args)) + ">" + kind(rec["ret"]),
            "ret": struct(rec["ret"]), "ps": tuple(struct(a) for a in args)}


# ---------------------------------------------------------------- stage 4: inlining (copies bodies of other specs)
def inline(b1, rd):
    fresh, fuel = [0], [INLINE_FUEL]

    def new():
        fresh[0] += 1
        return "i%d" % fresh[0]

    def bind(x, a, ren, copied):
        """bind x to a: (what x becomes, the let to wrap)"""
        if a[0] in ("var", "int"):
            return a, None
        y = new() if copied else x
        return ("var", y), (y, a)

    def wrap(lets, e):
        for y, a in reversed(lets):
            e = ("let", y, a, e)
        return e

    def go(e, ren, c):
        k = e[0]
        if k == "int":
            return e
        if k == "var":
            return ren.get(e[1], e)
        if k == "let":
            a = go(e[2], ren, c)
            v, l = bind(e[1], a, ren, c)
            return wrap([l] if l else [], go(e[3], {**ren, e[1]: v}, c))
        if k == "lam":
            x = new() if c else e[2]
            return ("lam", e[1], x, e[3], go(e[4], {**ren, e[2]: ("var", x)}, c))
        if k == "app":
            f, a = go(e[1], ren, c), go(e[2], ren, c)
            if f[0] == "lam":
                return ("let", f[2], a, f[4])
            return ("app", f, a, e[3], e[4])
        if k == "call":
            args = tuple(go(a, ren, c) for a in e[2])
            if fuel[0] > 0 and rd("cand", e[1]):
                fuel[0] -= 1
                body = rd("b1", e[1])["ir"]
                r, lets = {}, []
                for i, a in enumerate(args):
                    v, l = bind("p%d" % i, a, r, True)
                    r["p%d" % i] = v
                    if l:
                        lets.append(l)
                return wrap(lets, go(body, r, True))
            return ("call", e[1], args)
        if k == "con":
            return ("con", e[1], e[2], tuple(go(a, ren, c) for a in e[3]))
        if k == "case":
            s = go(e[1], ren, c)
            if s[0] == "con":
                for t, vs, b in e[2]:
                    if t == s[2]:
                        r, lets = dict(ren), []
                        for v, a in zip(vs, s[3]):
                            r[v], l = bind(v, a, r, c)
                            if l:
                                lets.append(l)
                        return wrap(lets, go(b, r, c))
                return go(e[3], ren, c)
            out = []
            for t, vs, b in e[2]:
                ns = tuple(new() for _ in vs) if c else vs
                out.append((t, ns, go(b, {**ren, **{v: ("var", n) for v, n in zip(vs, ns)}}, c)))
            return ("case", s, tuple(out), go(e[3], ren, c))
        if k == "kernel":
            return ("kernel", e[1], go(e[2], ren, c), e[3])
        return (k,) + tuple(go(a, ren, c) for a in e[1:])

    ir = go(b1["ir"], {}, False)
    refs = set()
    calls(ir, refs)
    out = {"ir": ir, "kinds": b1["kinds"], "ret": b1["ret"], "ps": b1["ps"]}
    out["shape"] = h(sorted(out.items(), key=lambda kv: kv[0]))
    out["refs"] = frozenset(refs)
    return out


def kids(e):
    k = e[0]
    if k in ("int", "var"):
        return ()
    if k == "let":
        return e[2:4]
    if k == "lam":
        return (e[4],)
    if k == "app":
        return e[1:3]
    if k == "call":
        return e[2]
    if k == "con":
        return e[3]
    if k == "case":
        return (e[1],) + tuple(b for _, _, b in e[2]) + (e[3],)
    if k == "kernel":
        return (e[2],)
    return e[1:]


def calls(e, out):
    if e[0] == "call":
        out.add(e[1])
    for x in kids(e):
        calls(x, out)


# ---------------------------------------------------------------- stage 6: what one emitted spec adds to the later decisions
def flow(b2, rd):
    leaves, sites, uses, clos, lay = set(), set(), {}, set(), set()
    ps = {"p%d" % i: i for i, t in enumerate(b2["ps"]) if t}

    def use(i, u):
        uses.setdefault(i, set()).add(u)

    def go(e, tail):
        k = e[0]
        if k == "var":
            if e[1] in ps:
                use(ps[e[1]], "whole")
            if tail:
                leaves.add("bad")
            return
        if k == "call":
            t = rd("rep", e[1])
            if tail:
                leaves.add(("call", t))
            for j, a in enumerate(e[2]):
                if a[0] == "var" and a[1] in ps:
                    use(ps[a[1]], (t, j))
                    sites.add((t, j, ps[a[1]]))
                else:
                    if a[0] == "con":
                        sites.add((t, j, "con"))
                    go(a, False)
            return
        if k == "case":
            if e[1][0] == "var" and e[1][1] in ps:
                use(ps[e[1][1]], "cased")
            else:
                go(e[1], False)
            for _, _, b in e[2]:
                go(b, tail)
            go(e[3], tail)
            return
        if k == "let":
            go(e[2], False)
            go(e[3], tail)
            return
        if k == "if":
            go(e[1], False)
            go(e[2], tail)
            go(e[3], tail)
            return
        if k == "lam":
            clos.add((e[1], e[3]))
        if k == "con":
            lay.add(e[1])
        if tail:
            leaves.add("con" if k == "con" else "bad")
        for x in kids(e):
            go(x, False)

    go(b2["ir"], True)
    # a parameter can be split if it is never used whole, and is cased or handed on to a split position
    fit = {i: (("cased" in u), frozenset(x for x in u if isinstance(x, tuple))) for i, u in uses.items() if "whole" not in u}
    return {"ret": b2["ret"] if "bad" not in leaves else None,
            "leaves": frozenset(x[1] for x in leaves if isinstance(x, tuple)),
            "sites": frozenset(sites), "fit": dict(sorted(fit.items())), "clos": frozenset(clos), "lay": frozenset(lay)}


# ---------------------------------------------------------------- stage 9: code of one spec
def codegen(sym, b2, rd):
    def mark(s):
        sp = rd("split", s)
        return ("$sret" if rd("sret", s) else "") + ("$ps" + "".join(map(str, sp)) if sp else "")

    def go(e):
        k = e[0]
        if k == "int":
            return str(e[1])
        if k == "var":
            return e[1]
        if k == "let":
            return "(let %s %s %s)" % (e[1], go(e[2]), go(e[3]))
        if k == "lam":
            return "(closure %s:%s %s %s)" % (e[1], rd("conv", e[1]) or "generic", e[2], go(e[4]))
        if k == "app":
            f, a = go(e[1]), go(e[2])
            if len(e[3]) == 1 and rd("conv", e[3][0]):
                return "(fast %s@%s %s %s)" % (rd("ev", e[3][0]), e[3][0], f, a)
            return "(apply/%d:%s %s %s)" % (min(len(e[3]), 2), e[4], f, a)
        if k == "call":
            t = rd("rep", e[1])
            return "(%s%s%s)" % (t, mark(t), "".join(" " + go(a) for a in e[2]))
        if k == "con":
            return "(new %s%s)" % (e[1], "".join(" " + go(a) for a in e[3]))
        if k == "case":
            return "(case %s%s | _ %s)" % (go(e[1]), "".join(" | %d %s -> %s" % (t, ",".join(vs), go(b)) for t, vs, b in e[2]), go(e[3]))
        if k == "kernel":
            return "(kernel.%s:%s %s)" % (e[1], e[3], go(e[2]))
        return "(%s %s)" % (k, " ".join(go(a) for a in e[1:]))

    return "func %s%s %s = %s" % (sym, mark(sym), b2["kinds"], go(b2["ir"]))
