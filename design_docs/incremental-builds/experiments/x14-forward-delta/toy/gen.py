"""Random well-typed programs, random edits, and a shrinker for failing (program, edit) pairs.

Termination of the toy monomorphizer is kept by the discipline of `callees`: a definition calls lower-numbered
definitions freely, and definitions of its own rank or above only if their signature has no type variable, or with
its own parameters unchanged (self-recursion)."""
import random
from lang import *

F_II = ("F", INT, INT, ())
V0, V1 = ("v", 0), ("v", 1)


class GenFail(Exception):
    pass


def expand(p, limit=None):
    return [(m, d) for m in p.mods for d in p.mods[m].funs]


class Gen:
    def __init__(self, seed, size=4, fan=None, lib=0):
        self.r = random.Random(seed)
        self.size, self.fan, self.lib = size, fan, lib
        self.focus = self.r.random() < 0.5              # half of the programs are about structs handed up and down

    # ---- types
    def types_of(self, P, upto):
        return [t for m in list(P.mods)[: upto + 1] for t in P.mods[m].types]

    def closed(self, P, ts, d=2):
        """a random closed type"""
        r = self.r
        x = r.random()
        if d == 0 or x < 0.35 or not ts:
            return INT
        if x < 0.5:
            return F_II
        t = r.choice(ts)
        n = P.typ(t)[0]
        return ("C", t, tuple(self.closed(P, ts, d - 1) for _ in range(n)))

    def no_arrow(self, P, ts):
        t = self.closed(P, ts)
        return t if "'F'" not in repr(t) else INT

    def new_type(self, P, name, ts):
        r = self.r
        k = r.choice(["wrap", "wrap", "wrap", "struct", "struct", "union"])
        n = r.choice([0, 1])
        if self.focus and name.endswith("T0"):
            return (0, ((name + "c0", (INT, INT)),))
        el = lambda: r.choice(([V0] * 3 if n else []) + [INT] + [self.no_arrow(P, ts)])
        if n and k == "wrap" and ts and r.random() < 0.3:
            one = [t for t in ts if P.typ(t)[0] == 1]
            if one:
                return (1, ((name + "c0", (("C", r.choice(one), (V0,)),)),))
        if k == "wrap":
            return (n, ((name + "c0", (V0 if n else el(),)),))
        if k == "struct":
            return (n, ((name + "c0", tuple(([V0] if n else []) + [el() for _ in range(r.choice([1, 2]) + (1 - n))])),))
        rec = ("C", name, (V0,) if n else ())
        return (n, ((name + "c0", ()), (name + "c1", ((V0 if n else INT), rec)))) if r.random() < 0.6 else \
               (n, ((name + "c0", (el(),)), (name + "c1", ((V0 if n else INT),))))

    def annot(self, P, ts):
        r = self.r
        ones = [t for t in ts if P.typ(t)[0] == 1]
        S = self.no_arrow(P, ts)
        st = [t for t in ts if P.typ(t)[0] == 0 and len(P.typ(t)[1]) == 1 and len(P.typ(t)[1][0][1]) > 1]
        if self.focus and st and r.random() < 0.8:
            S = ("C", st[0], ())
            return r.choice([((S, INT), S), ((S,), S), ((INT, S), INT), ((INT,), S), ((S, S), S), ((S,), INT)])
        W = ("C", r.choice(ones), (V0,)) if ones else V0
        return r.choice([
            ((INT,), INT), ((INT, INT), INT), ((V0,), V0), ((V0, V0, INT), V0), ((V0,), INT),
            ((("F", V0, V1, ()), V0), V1), ((("F", V0, V1, ()), W), V1), ((V0,), W), ((W,), V0), ((W,), INT), ((W, INT), W),
            ((INT,), S), ((S,), INT), ((S, INT), S), ((S,), S), ((S, INT), S), ((S, INT), INT), ((INT,), S),
            ((INT,), F_II), ((F_II, INT), INT), ((F_II, INT), F_II), ((F_II,), F_II), ((INT, S), F_II)])

    # ---- expressions, directed by the wanted type
    def body(self, P, d, rank, want=None, size=None):
        """a body for definition d with its annotation in P; `want`: definitions to call if possible"""
        r = self.r
        (pts, ret), _ = P.fun(d)
        order = list(self.order(P))
        me = rank if rank is not None else order.index(d)
        ts = self.types_of(P, list(P.mods).index(unit(d)))
        self.n = 0
        want = list(want or [])
        low = order[: me]
        if self.fan:
            low = low[: self.lib] + low[max(self.lib, me - self.fan):]
        same = [g for g in P.mods[unit(d)].funs]

        def fresh():
            self.n += 1
            return "x%d" % self.n

        def usable(g, goal):
            gp, gr = P.fun(g)[0]
            b = {}
            try:
                match(gr, goal, b)
            except CompileError:
                return None
            if goal[0] == "F" and gr[0] != "F":
                return None
            return b

        def call(g, b, env, sz):
            gp, _ = P.fun(g)[0]
            if g not in low_set and "'v'" in repr(P.fun(g)[0]):
                if g != d:
                    raise GenFail()
                if any(b.get(i, ("v", i)) != ("v", i) for i in (0, 1)):
                    raise GenFail()
                b = {0: V0, 1: V1}
                return ("call", g, tuple(("var", "p%d" % i) if t[0] in "vF" or "'v'" in repr(t) else ex(t, env, sz - 1) for i, t in enumerate(gp)))
            for i in (0, 1):
                if i not in b:
                    b[i] = r.choice([INT, self.closed(P, ts), self.closed(P, ts)] + [t for t in env.values() if t[0] != "f"])
                    if b[i][0] == "arr":
                        b[i] = F_II
            return ("call", g, tuple(ex(subst(t, b), env, sz - 1) for t in gp))

        def con(t, env, sz):
            n, cs = P.typ(t[1])
            c, fs = r.choice(cs) if sz > 0 else cs[0]
            return ("con", t[1], c, t[2], tuple(ex(subst(f, dict(enumerate(t[2]))), env, sz - 1) for f in fs))

        def case(x, goal, env, sz):
            t = env[x]
            n, cs = P.typ(t[1])
            brs = []
            for c, fs in cs:
                if len(cs) > 1 and r.random() < 0.3:
                    continue
                vs = tuple(fresh() for _ in fs)
                e2 = {**env}
                for v, f in zip(vs, fs):
                    ft = subst(f, dict(enumerate(t[2])))
                    e2[v] = ft if ft[0] != "F" else ("arr",) + ft[1:]    # only `app` may use it
                brs.append((c, vs, ex(goal, e2, sz - 1)))
            dflt = ex(goal, env, 0)
            return ("case", ("var", x), tuple(brs), dflt)

        def ex(goal, env, sz):
            for _ in range(6):
                try:
                    return ex1(goal, env, sz)
                except GenFail:
                    pass
            return ex1(goal, env, -1)

        def ex1(goal, env, sz):
            vs = [x for x, t in env.items() if t == goal]
            if sz <= 0:
                if vs and (goal[0] != "I" or r.random() < 0.7):
                    return ("var", r.choice(vs))
                if goal[0] == "I":
                    return ("int", r.randrange(10))
                if goal[0] == "F":
                    x = fresh()
                    return ("lam", x, goal[1], ex(goal[2], {**env, x: goal[1]}, 0))
                if goal[0] == "C":
                    return con(goal, env, sz)
                for x, t in env.items():                            # a rigid variable: apply or unwrap
                    if t[0] == "F" and t[2] == goal and any(u == t[1] for u in env.values()):
                        return ("app", ("var", x), ("var", r.choice([y for y, u in env.items() if u == t[1]])))
                for x, t in env.items():
                    if t[0] == "C" and goal in t[2]:
                        n, cs = P.typ(t[1])
                        if all(any(f == goal for f in (subst(f, dict(enumerate(t[2]))) for f in fs)) for _, fs in cs[:1]) and len(cs) == 1:
                            fs = cs[0][1]
                            ns = tuple(fresh() for _ in fs)
                            j = [subst(f, dict(enumerate(t[2]))) for f in fs].index(goal)
                            return ("case", ("var", x), ((cs[0][0], ns, ("var", ns[j])),), ("var", ns[j])) if False else \
                                   ("case", ("var", x), ((cs[0][0], ns, ("var", ns[j])),), loop(goal, env))
                return loop(goal, env)
            c = r.random()
            cands = [g for g in want] or None
            if want and goal[0] != "v":
                for g in list(want):
                    b = usable(g, goal)
                    if b is not None:
                        want.remove(g)
                        return call(g, b, env, sz)
            if c < 0.45:
                pool = [g for g in (r.sample(low, min(12, len(low))) + same) if usable(g, goal) is not None]
                if pool:
                    g = r.choice(pool)
                    return call(g, usable(g, goal), env, sz)
            if c < 0.6:
                xs = [x for x, t in env.items() if t[0] == "C"]
                if xs:
                    return case(r.choice(xs), goal, env, sz)
            if c < 0.7:
                x, t = fresh(), self.closed(P, ts)
                e = ex(t, env, sz - 1)
                return ("let", x, e, ex(goal, {**env, x: t}, sz - 1))
            if c < 0.76:
                return ("if", ex(INT, env, 0), ex(goal, env, sz - 1), ex(goal, env, sz - 1))
            if c < 0.86:
                xs = [x for x, t in env.items() if t[0] in ("F", "arr") and t[2] == goal]
                if xs:
                    x = r.choice(xs)
                    return ("app", ("var", x), ex(env[x][1], env, sz - 1))
                if goal == INT:
                    return ("app", ex(F_II, env, sz - 1), ex(INT, env, 0))
            if goal == INT:
                if c < 0.92:
                    xs = [x for x, t in env.items() if t[0] in "vC"]
                    if xs and r.random() < 0.7:
                        return ("kernel", "k", ("var", r.choice(xs)))
                    return ("add", ex(INT, env, sz - 1), ex(INT, env, sz - 1))
                return ("add", ex(INT, env, sz - 1), ex(INT, env, 0))
            if goal[0] == "C":
                return con(goal, env, sz)
            return ex1(goal, env, 0)

        def loop(goal, env):
            """last resort for a rigid type: call ourselves with our own parameters, if the result fits"""
            if goal == ret:
                return ("call", d, tuple(("var", "p%d" % i) for i in range(len(pts))))
            raise GenFail()

        low_set = set(low)
        env = {"p%d" % i: t for i, t in enumerate(pts)}
        for _ in range(30):
            try:
                self.n = 0
                return ex1(ret, env, size if size is not None else r.choice([1, 2, self.size]))
            except GenFail:
                continue
        return loop(ret, env)

    def order(self, P):
        return [d for m in P.mods for d in P.mods[m].funs]

    # ---- programs
    def program(self, nmod=3, nfun=4, ntyp=2):
        P = Program({}, None)
        for i in range(nmod):
            P = self.add_module(P, "M%d" % i, nfun, ntyp)
        last = "M%d" % (nmod - 1)
        P = self.with_fun(P, "%s.main" % last, (((), INT), ("int", 0)))
        P.main = "%s.main" % last
        return self.e_main(P, ())

    def add_module(self, P, name, nfun, ntyp):
        P = P.with_mod(name, Module({}, {}))
        k = list(P.mods).index(name)
        for j in range(ntyp):
            t = "%s.T%d" % (name, j)
            ts = self.types_of(P, k)
            m = P.mods[name]
            P = P.with_mod(name, Module({**m.types, t: self.new_type(P, t, ts)}, m.funs))
        ts = self.types_of(P, k)
        for j in range(nfun):
            P = self.with_fun(P, "%s.f%d" % (name, j), (self.annot(P, ts), None))
        for j in range(nfun):
            P = self.rebody(P, "%s.f%d" % (name, j))
        return P

    def with_fun(self, P, d, f):
        m = P.mods[unit(d)]
        Q = P.with_mod(unit(d), Module(m.types, {**m.funs, d: f}))
        return Q

    def rebody(self, P, d, want=None, size=None):
        return self.with_fun(P, d, (P.fun(d)[0], self.body(P, d, None, want, size)))

    # ---- edits
    def callers(self, P, names):
        return [d for d in self.order(P) if P.fun(d)[1] and uses(P.fun(d)[1], names)]

    def edit(self, P, hist=(), kinds=None):
        """returns (name of the edit, new program)"""
        r = self.r
        for _ in range(50):
            k = r.choice(kinds or EDITS)
            try:
                Q = getattr(self, "e_" + k)(P, hist)
            except (GenFail, IndexError, CompileError, ValueError):
                continue
            if Q is not None:
                return k, Q
        return "none", P

    def pick(self, P):
        return self.r.choice(self.order(P))

    def e_body(self, P, hist):
        return self.rebody(P, self.pick(P))

    def e_main(self, P, hist):
        """main adds up a call of many of the functions, so that much of the program is live"""
        fs = self.order(P)[:-1]
        e = ("int", 0)
        for g in self.r.sample(fs, self.r.randint((len(fs) + 1) // 2, len(fs))):
            e = ("add", e, self.callv(P, g))
        return self.with_fun(P, P.main, (P.fun(P.main)[0], e))

    def meetv(self, P):
        """a closed Int expression in which two or three instances of one wrapper, with different lambda sets, flow together"""
        ws = [t for t in self.types_of(P, len(P.mods)) if P.typ(t)[0] == 1 and len(P.typ(t)[1]) == 1 and len(P.typ(t)[1][0][1]) == 1]
        t = ("C", self.r.choice(ws), (F_II,))
        us = [d for d in self.order(P)[:-1] if P.fun(d)[0][0] and P.fun(d)[0][0][0] == ("C", t[1], (V0,)) and P.fun(d)[0][1] == INT]
        n = self.r.choice([2, 3])
        self.k = getattr(self, "k", 0) + 1
        nm = ["w%d_%d_%d" % (self.k, self.r.randrange(1000), i) for i in range(n)]

        def look(x):
            k = self.r.random()
            if k < 0.35:
                return ("kernel", "k", ("var", x))
            if us and k < 0.6:
                g = self.r.choice(us)
                return ("call", g, (("var", x),) + tuple(self.value(P, a) for a in P.fun(g)[0][0][1:]))
            return ("int", 1)
        e = ("int", 0)
        for x in nm:
            e = ("add", e, look(x))
        for i in reversed(range(n)):
            v = self.value(P, t)
            e = ("let", nm[i], ("if", ("int", 1), ("var", nm[i - 1]), v) if i else v, e)
        return e

    def callv(self, P, g):
        """a closed Int expression that calls g with constant arguments"""
        if self.r.random() < 0.12:
            try:
                return self.meetv(P)
            except (IndexError, CompileError):
                pass
        gp, gr = P.fun(g)[0]
        ts = self.types_of(P, len(P.mods))
        b = {i: self.closed(P, ts) for i in (0, 1)}
        c = ("call", g, tuple(self.value(P, subst(t, b)) for t in gp))
        if gr == INT:
            return c
        if gr == F_II and self.r.random() < 0.7:
            return ("app", c, ("int", 1))
        if self.r.random() < 0.6:                                   # look at the result without a kernel seeing it
            t = subst(gr, b)
            if t[0] == "C":
                n, cs = P.typ(t[1])
                self.k = getattr(self, "k", 0) + 1
                vs = tuple("m%d_%d" % (self.k, i) for i in range(len(cs[0][1])))
                ft = [subst(f, dict(enumerate(t[2]))) for f in cs[0][1]]
                return ("case", c, ((cs[0][0], vs, ("var", vs[ft.index(INT)]) if INT in ft else ("int", 1)),), ("int", 0))
            return ("let", "m", c, ("int", 1))
        return ("kernel", "k", c)

    def e_const(self, P, hist):
        d = self.pick(P)
        ps = [p for p, e in paths(P.fun(d)[1]) if e[0] == "int"]
        return self.with_fun(P, d, (P.fun(d)[0], put(P.fun(d)[1], self.r.choice(ps), ("int", self.r.randrange(100)))))

    def e_cut(self, P, hist):
        """replace a call by a constant or a parameter of the same type: cuts edges, frees cycles"""
        d = self.pick(P)
        (pts, _), b = P.fun(d)
        cs = [(p, e) for p, e in paths(b) if e[0] == "call"]
        p, e = self.r.choice(cs)
        ret = P.fun(e[1])[0][1]
        opts = [("var", "p%d" % i) for i, t in enumerate(pts) if t == ret and "'v'" not in repr(t)]
        if ret == INT:
            opts.append(("int", self.r.randrange(10)))
        if ret == F_II:
            opts.append(("lam", "z", INT, ("var", "z")))
        return self.with_fun(P, d, (P.fun(d)[0], put(b, p, self.r.choice(opts))))

    def e_leaf(self, P, hist):
        """change one result position of a function that returns a struct, or one struct argument of a call"""
        ds = [d for d in self.order(P) if P.fun(d)[0][1][0] == "C" and not P.fun(d)[0][1][2]]
        d = self.r.choice(ds)
        (pts, S), b = P.fun(d)
        if self.r.random() < 0.3:
            cs = [(p + (2, i), P.fun(e[1])[0][0][i]) for p, e in paths(b) if e[0] == "call" for i in range(len(e[2]))]
            p, S = self.r.choice([(p, t) for p, t in cs if t[0] == "C" and not t[2]])
        else:
            p = self.r.choice(list(tails(b)))
        o = self.order(P)
        gs = [g for g in o if P.fun(g)[0][1] == S and "'v'" not in repr(P.fun(g)[0]) and (o.index(g) < o.index(d) or unit(g) == unit(d))]
        ps = [("var", "p%d" % i) for i, t in enumerate(pts) if t == S]
        val = lambda t: self.r.choice(ps) if t == S and ps and self.r.random() < 0.6 else self.value(P, t)
        k = self.r.random()
        if gs and k < 0.55:
            g = self.r.choice(gs)
            new = ("call", g, tuple(val(t) for t in P.fun(g)[0][0]))
        else:
            new = val(S) if k < 0.7 else self.value(P, S)
        if self.r.random() < 0.4:                                    # keep the old result as well
            old = b
            for x in p:
                old = old[x]
            new = ("if", ("int", 1), old, new)
        return self.with_fun(P, d, (P.fun(d)[0], put(b, p, new)))

    def e_observe(self, P, hist):
        """let a kernel see a let-bound value"""
        c = []
        for d in self.order(P):
            b = P.fun(d)[1]
            for p, e in paths(b):
                if e[0] == "let" and e[2][0] != "lam":
                    c += [(d, p + (3,) + q, e[1]) for q, x in paths(e[3]) if x[0] == "int"]
        d, p, x = self.r.choice(c)
        b = P.fun(d)[1]
        return self.with_fun(P, d, (P.fun(d)[0], put(b, p, ("kernel", "k", ("var", x)))))

    def e_unobserve(self, P, hist):
        d, p = self.r.choice([(d, p) for d in self.order(P) for p, e in paths(P.fun(d)[1]) if e[0] == "kernel"])
        return self.with_fun(P, d, (P.fun(d)[0], put(P.fun(d)[1], p, ("int", 1))))

    def e_grow(self, P, hist):
        """add a call (and with it instances) beside an integer expression; nothing is taken away"""
        d = self.pick(P)
        (pts, _), b = P.fun(d)
        ints = [(p, e) for p, e in paths(b) if e[0] in ("int", "add", "kernel")]
        p, e = self.r.choice(ints)
        g = self.r.choice(self.order(P)[: self.order(P).index(d)] +
                          [g for g in P.mods[unit(d)].funs if g != P.main and "'v'" not in repr(P.fun(g)[0])])
        return self.with_fun(P, d, (P.fun(d)[0], put(b, p, ("add", e, self.callv(P, g)))))

    def value(self, P, t, d=0):
        if t[0] == "I":
            return ("int", self.r.randrange(10))
        if t[0] == "F":
            v = "g%d" % self.r.randrange(10 ** 6)
            return ("lam", v, t[1], ("add", ("var", v), ("int", self.r.randrange(5))) if t[1:3] == (INT, INT) else self.value(P, t[2], d + 1))
        n, cs = P.typ(t[1])
        c, fs = cs[0] if d > 1 else self.r.choice(cs)
        return ("con", t[1], c, t[2], tuple(self.value(P, subst(f, dict(enumerate(t[2]))), d + 1) for f in fs))

    def e_lambda(self, P, hist):
        """a new lambda in front of the others: every later lambda of the definition gets a new number"""
        d = self.pick(P)
        b = P.fun(d)[1]
        v = "l%d" % self.r.randrange(10 ** 6)
        lam = ("lam", v, INT, ("add", ("var", v), ("int", self.r.randrange(9))))
        return self.with_fun(P, d, (P.fun(d)[0], ("let", v + "r", ("app", lam, ("int", 1)), b)))

    def e_addfun(self, P, hist):
        m = self.r.choice(list(P.mods))
        n = max([int(d.split(".f")[1]) for d in P.mods[m].funs if ".f" in d] + [0]) + 1
        d = "%s.f%d" % (m, n)
        ts = self.types_of(P, list(P.mods).index(m))
        Q = self.with_fun(P, d, (self.annot(P, ts), None))
        fs = dict(Q.mods[m].funs)
        if P.main in fs:                                            # main stays last
            fs[P.main] = fs.pop(P.main)
            Q = Q.with_mod(m, Module(Q.mods[m].types, fs))
        Q = self.rebody(Q, d)
        o = self.order(Q)
        c = self.r.choice(o[o.index(d) + 1:])
        return self.rebody(Q, c, [d])

    def e_delfun(self, P, hist):
        d = self.pick(P)
        if d == P.main:
            return None
        cs = self.callers(P, {d})
        m = P.mods[unit(d)]
        Q = P.with_mod(unit(d), Module(m.types, {n: f for n, f in m.funs.items() if n != d}))
        for c in cs:
            if c != d:
                Q = self.rebody(Q, c)
        return Q

    def e_annot(self, P, hist):
        d = self.pick(P)
        if d == P.main:
            return None
        ts = self.types_of(P, list(P.mods).index(unit(d)))
        Q = self.rebody(self.with_fun(P, d, (self.annot(P, ts), None)), d)
        for c in self.callers(P, {d}):
            if c != d:
                Q = self.rebody(Q, c, [d])
        return Q

    def e_general(self, P, hist):
        """change an annotation and nothing else: the callers' source stays as it is, their instances may not"""
        ds = [d for d in self.order(P) if d != P.main and ("'v'" in repr(P.fun(d)[0]) or "'F'" in repr(P.fun(d)[0]))]
        d = self.r.choice(ds)
        (pts, ret), b = P.fun(d)
        if "'v'" in repr(P.fun(d)[0]):
            t = {0: self.r.choice([F_II, INT]), 1: self.r.choice([F_II, INT])}
            f = lambda x: subst(x, t)
            b = rewrite(b, lambda e: e[:2] + (f(e[2]), e[3]) if e[0] == "lam" else
                        e[:3] + (tuple(map(f, e[3])), e[4]) if e[0] == "con" else e)
        else:
            f = lambda x: V0 if x == F_II else x
        return self.with_fun(P, d, ((tuple(map(f, pts)), f(ret)), b))

    def e_addctor(self, P, hist):
        t = self.r.choice(self.types_of(P, len(P.mods)))
        n, cs = P.typ(t)
        if len(cs) < 2:
            return None
        i = self.r.randrange(len(cs) + 1)
        c = "%sn%d" % (t, self.r.randrange(10 ** 6))
        return self.with_type(P, t, (n, cs[:i] + ((c, (INT,)),) + cs[i:]))

    def e_delctor(self, P, hist):
        t = self.r.choice(self.types_of(P, len(P.mods)))
        n, cs = P.typ(t)
        if len(cs) < 3:
            return None
        c = self.r.choice(cs[1:])[0]
        Q = self.with_type(P, t, (n, tuple(x for x in cs if x[0] != c)))
        for d in self.callers(P, {c}):
            Q = self.rebody(Q, d)
        return Q

    def e_field(self, P, hist):
        """add or remove a last Int field of a one-constructor type: turns wrappers into structs and back"""
        t = self.r.choice(self.types_of(P, len(P.mods)))
        n, cs = P.typ(t)
        if len(cs) > 1:
            return None
        c, fs = cs[0]
        grow = len(fs) == 1 or fs[-1] != INT or self.r.random() < 0.4
        Q = self.with_type(P, t, (n, ((c, fs + (INT,) if grow else fs[:-1]),)))

        def fix(e):
            if e[0] == "con" and e[2] == c:
                return e[:4] + ((e[4] + (("int", 7),)) if grow else e[4][:-1],)
            if e[0] == "case":
                out = []
                for k, vs, b in e[2]:
                    if k == c and grow:
                        vs = vs + ("y%d" % self.r.randrange(10 ** 6),)
                    elif k == c:
                        b, vs = ("let", vs[-1], ("int", 7), b), vs[:-1]
                    out.append((k, vs, b))
                return ("case", e[1], tuple(out), e[3])
            return e

        for d in self.callers(P, {c}):
            Q = self.with_fun(Q, d, (Q.fun(d)[0], rewrite(Q.fun(d)[1], fix)))
        return Q

    def with_type(self, P, t, decl):
        m = P.mods[unit(t)]
        return P.with_mod(unit(t), Module({**m.types, t: decl}, m.funs))

    def e_addmod(self, P, hist):
        if len(P.mods) > 6:
            return None
        n = "N%d" % self.r.randrange(10 ** 6)
        Q = self.add_module(P, n, 2, 1)
        mods = {n: Q.mods[n], **P.mods} if self.r.random() < 0.5 and not foreign(Q.mods[n], n) else None
        if mods is None:
            ms = list(P.mods.items())
            mods = dict(ms[:-1] + [(n, Q.mods[n])] + ms[-1:])
            Q = Program(mods, P.main)
            last = ms[-1][0]
            if last in foreign(Q.mods[n], n):
                return None
            return self.rebody(Q, P.main, list(Q.mods[n].funs)[:1])
        Q = Program(mods, P.main)
        return self.rebody(Q, P.main, list(Q.mods[n].funs)[:1])

    def e_revert(self, P, hist):
        return self.r.choice(hist) if hist else None

    def e_two(self, P, hist):
        ks = [k for k in EDITS if k != "two"]
        return self.edit(self.edit(P, hist, ks)[1], hist, ks)[1]


EDITS = ["observe", "observe", "unobserve", "unobserve", "unobserve", "leaf", "leaf", "leaf", "leaf", "body", "body", "main", "const", "cut", "cut", "cut", "grow", "grow", "lambda", "addfun", "delfun", "annot", "general", "general", "addctor",
         "delctor", "field", "field", "addmod", "revert", "revert", "two"]
GROW = ["grow", "observe"]
SHRINK = ["cut", "unobserve"]


def uses(e, names):
    if isinstance(e, str):
        return e in names
    return isinstance(e, tuple) and any(uses(x, names) for x in e)


def foreign(mod, me):
    out = set()

    def go(e):
        if isinstance(e, str):
            if "." in e and unit(e) != me:
                out.add(unit(e))
        elif isinstance(e, tuple):
            for x in e:
                go(x)
    for x in list(mod.types.values()) + list(mod.funs.values()):
        go(x)
    return out


def sub(e):
    """(path step, child expression)"""
    k = e[0]
    if k in ("int", "var"):
        return []
    if k == "let":
        return [((2,), e[2]), ((3,), e[3])]
    if k == "lam":
        return [((3,), e[3])]
    if k == "call":
        return [((2, i), a) for i, a in enumerate(e[2])]
    if k == "con":
        return [((4, i), a) for i, a in enumerate(e[4])]
    if k == "case":
        return [((1,), e[1])] + [((2, i, 2), b[2]) for i, b in enumerate(e[2])] + [((3,), e[3])]
    if k == "kernel":
        return [((2,), e[2])]
    return [((i,), e[i]) for i in range(1, len(e))]


def paths(e, p=()):
    yield p, e
    for s, c in sub(e):
        yield from paths(c, p + s)


def put(e, p, new):
    if not p:
        return new
    return e[: p[0]] + (put(e[p[0]], p[1:], new),) + e[p[0] + 1:]


def tails(e, p=()):
    k = e[0]
    if k == "let":
        yield from tails(e[3], p + (3,))
    elif k == "if":
        yield from tails(e[2], p + (2,))
        yield from tails(e[3], p + (3,))
    elif k == "case":
        for i, b in enumerate(e[2]):
            yield from tails(b[2], p + (2, i, 2))
        yield from tails(e[3], p + (3,))
    else:
        yield p


def rewrite(e, f):
    for s, c in sub(e):
        e = put(e, s, rewrite(c, f))
    return f(e)


# ---------------------------------------------------------------- shrinking a failing pair of programs
def shrink_pair(A, B, bad, budget=4000):
    """greedy: smallest pair (A,B) for which bad(A,B) still holds; bad must return False on invalid programs"""
    n = [0]

    def ok(a, b):
        n[0] += 1
        try:
            return n[0] < budget and bad(a, b)
        except (CompileError, KeyError, IndexError, ValueError, RecursionError, AssertionError):
            return False

    def variants(e, t0=None):
        for p, x in paths(e):
            for _, c in sub(x):
                yield put(e, p, c)
            if x[0] != "int":
                yield put(e, p, ("int", 0))
    G = Gen(0)
    progress = True
    while progress and n[0] < budget:
        progress = False
        for d in sorted(set(G.order(A)) | set(G.order(B))):
            if d == A.main:
                continue

            def without(P):
                m = P.mods.get(unit(d))
                return P if not m or d not in m.funs else P.with_mod(unit(d), Module(m.types, {k: v for k, v in m.funs.items() if k != d}))
            a, b = without(A), without(B)
            if ok(a, b):
                A, B, progress = a, b, True
        for m in list(A.mods):
            for t in list(A.mods[m].types):
                if m in B.mods and t in B.mods[m].types:
                    a, b = (P.with_mod(m, Module({k: v for k, v in P.mods[m].types.items() if k != t}, P.mods[m].funs)) for P in (A, B))
                    if ok(a, b):
                        A, B, progress = a, b, True
            if m in B.mods and not A.mods[m].funs and not B.mods[m].funs:
                a = Program({k: v for k, v in A.mods.items() if k != m}, A.main)
                b = Program({k: v for k, v in B.mods.items() if k != m}, B.main)
                if ok(a, b):
                    A, B, progress = a, b, True
        for d in sorted(set(G.order(A)) | set(G.order(B))):
            again = True
            while again and n[0] < budget:
                again = False
                fa = A.mods[unit(d)].funs.get(d) if unit(d) in A.mods else None
                fb = B.mods[unit(d)].funs.get(d) if unit(d) in B.mods else None
                same = fa == fb
                for v in variants((fa or fb)[1]):
                    a = G.with_fun(A, d, (fa[0], v)) if fa else A
                    b = G.with_fun(B, d, (fb[0], v)) if fb and (same or not fa) else B
                    if ok(a, b):
                        A, B, progress, again = a, b, True, True
                        break
                if again or same or not fb or not fa:
                    continue
                for v in variants(fb[1]):
                    b = G.with_fun(B, d, (fb[0], v))
                    if ok(A, b):
                        B, progress, again = b, True, True
                        break
    return A, B


def show(P):
    def t(x):
        return {"I": lambda: "Int", "v": lambda: "ab"[x[1]], "F": lambda: "(%s->%s)" % (t(x[1]), t(x[2])),
                "C": lambda: x[1] + "".join(" (%s)" % t(a) if a[0] == "C" and a[2] else " " + t(a) for a in x[2])}[x[0]]()

    def e(x):
        k = x[0]
        if k == "int":
            return str(x[1])
        if k == "var":
            return x[1]
        if k == "lam":
            return "(\\%s -> %s)" % (x[1], e(x[3]))
        if k == "let":
            return "(let %s = %s in %s)" % (x[1], e(x[2]), e(x[3]))
        if k == "call":
            return "%s(%s)" % (x[1], ", ".join(map(e, x[2])))
        if k == "con":
            return "%s{%s}" % (x[2], ", ".join(map(e, x[4])))
        if k == "app":
            return "(%s @ %s)" % (e(x[1]), e(x[2]))
        if k == "add":
            return "(%s + %s)" % (e(x[1]), e(x[2]))
        if k == "if":
            return "(if %s then %s else %s)" % tuple(map(e, x[1:]))
        if k == "kernel":
            return "KERNEL(%s)" % e(x[2])
        return "(case %s of %s; _ -> %s)" % (e(x[1]), "; ".join("%s %s -> %s" % (c, " ".join(vs), e(b)) for c, vs, b in x[2]), e(x[3]))
    out = []
    for m, mod in P.mods.items():
        for n, (k, cs) in mod.types.items():
            out.append("type %s%s = %s" % (n, " a" * k, " | ".join(c + "".join(" (%s)" % t(f) for f in fs) for c, fs in cs)))
        for d, ((ps, r), b) in mod.funs.items():
            out.append("%s : %s -> %s\n    %s(%s) = %s" % (d, ", ".join(map(t, ps)), t(r), d, ", ".join("p%d" % i for i in range(len(ps))), e(b)))
    return "\n".join(out)
