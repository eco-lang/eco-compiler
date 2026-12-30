"""A model of Eco's EraseWrappers.consistentWith (EraseWrappers.elm:518-576): is its round monotone, and does the
result depend on the schedule? Types: V (variable, boxed), F (Float, raw), W1 t, W2 t (wrappers, payload t), L t (list).
Meets are pairs a/b where b is a with one part seen as a type variable: "one type can have a type variable where the
other has a concrete type" (RepresentationMeets.elm:14-17); interior, i.e. not root."""
import random, itertools
V, F = ("V",), ("F",)


def rnd(r, d):
    k = r.random()
    if d == 0 or k < .2:
        return r.choice([F, F, V])
    return (r.choice(["W1", "W2", "W1", "W2", "L"]), rnd(r, d - 1))


def parts(t):
    return [t] + (parts(t[1]) if len(t) > 1 else [])


def view(r, t):
    if len(t) == 1 or r.random() < .35:
        return V
    return (t[0], view(r, t[1]))


wrap = lambda t: t[0][0] == "W"


def erase(e, t):
    if wrap(t) and t in e:
        return erase(e, t[1])
    return t if len(t) == 1 else (t[0], erase(e, t[1]))


kind = lambda t: "raw" if t == F else "box"


def drops(cand, e, m):
    a, b = m
    if a in cand and b in cand and a[0] == b[0] and (a in e) != (b in e):
        return {x for x in m if x in e}
    if kind(erase(e, a)) != kind(erase(e, b)) and kind(a) == kind(b):
        return {p for t in m for p in parts(t) if p in e}
    return set()


def rounds(cand, start, ms):
    e = frozenset(start)
    while True:
        d = set().union(*(drops(cand, e, m) for m in ms)) if ms else set()
        if not d:
            return e
        e -= d


def chaotic(cand, ms, r):
    e = frozenset(cand)
    while True:
        act = [m for m in ms if drops(cand, e, m)]
        if not act:
            return e
        e -= drops(cand, e, r.choice(act))


def split(t, u):
    out = [(t, u)] if t != u else []
    return out + (split(t[1], u[1]) if t[0] == u[0] and len(t) > 1 else [])


r = random.Random(5)
N, nonmono, sched, cont, ex = 20000, 0, 0, 0, {}
for n in range(N):
    ts = [rnd(r, 3) for _ in range(r.randint(1, 3))]
    ms = sorted({m for t in ts for m in split(t, view(r, t))})
    cand = frozenset(p for t in ts + [x for m in ms for x in m] for p in parts(t) if wrap(p))
    size = lambda: len(ms) * 10 + len(cand)

    def note(k, *x):
        if k not in ex or ex[k][0] > size():
            ex[k] = (size(), ms, sorted(cand)) + x
    subs = [frozenset(c for c in cand if r.random() < .6) for _ in range(6)] + [cand]
    G = lambda e: e - set().union(*(drops(cand, e, m) for m in ms)) if ms else e
    bad = [(x, y) for x in subs for y in subs if x < y and not G(x) <= G(y)]
    if bad:
        nonmono += 1
        note("monotone", *map(sorted, bad[0]))
    full = rounds(cand, cand, ms)
    o = {chaotic(cand, ms, r) for _ in range(6)}
    if o != {full}:
        sched += 1
        note("schedule", sorted(full), [sorted(x) for x in o])
    if len(ms) > 1:                                            # add one meet to a solved system, continue from its solution
        prev = rounds(cand, cand, ms[:-1])
        if rounds(cand, prev, ms) != full:
            cont += 1
            note("continue", sorted(full), sorted(rounds(cand, prev, ms)))
print("instances %d: round not monotone in %d, result depends on the schedule in %d, continuing after one more meet differs in %d" % (N, nonmono, sched, cont))
for k, x in ex.items():
    print(k, "smallest case: meets", x[1], "candidates", x[2], "->", x[3:])
