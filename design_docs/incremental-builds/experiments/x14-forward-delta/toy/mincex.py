"""Find a failing edit for a variant or fault and shrink it: mincex.py NAME KINDS(all|cut|growsrc: the source grew|grow: the source and the live set grew) SECONDS SEED [output|state]
The shrunk case is ONE edit on a fresh cache: clean(A) -> edit -> B."""
import sys, time
from test import *


def main():
    name, kinds, secs, seed = sys.argv[1], sys.argv[2], float(sys.argv[3]), int(sys.argv[4])
    want = sys.argv[5] if len(sys.argv) > 5 else "output"
    kw = VARIANTS.get(name) or dict(fault=name)
    ks = {"all": None, "grow": GROW, "growsrc": GROW, "cut": SHRINK, "merge": ["addfun", "leaf", "leaf", "revert", "cut"]}[kinds]

    def bad(A, B):
        ref, st = valid(B), valid(A)
        if not ref or not st:
            return False
        if kinds in ("grow", "growsrc") and not grows(A, B):
            return False
        if kinds == "grow" and not st.rec.keys() <= ref.rec.keys():
            return False
        try:
            st, _ = Delta(st, **kw).build(B)
        except (CompileError, KeyError):
            return False
        return st.output() != ref.output() if want == "output" else bool(diff(st, ref))

    t0, n, tried, best = time.time(), 0, 0, None
    while time.time() - t0 < secs:
        n += 1
        g = Gen(seed * 7919 + n)
        P = g.program(g.r.choice([1, 2, 3]), g.r.choice([3, 4, 5]), 2)
        hist = [P]
        if not valid(P):
            continue
        for _ in range(10):
            _, Q = g.edit(P, hist, ks)
            if not valid(Q):
                continue
            tried += 1
            if bad(P, Q):
                a, b = shrink_pair(P, Q, bad)
                sz = len(show(a)) + len(show(b))
                if best is None or sz < best[0]:
                    best = (sz, a, b)
                break
            P = Q
            hist.append(P)
        if best and time.time() - t0 > secs / 2:
            break
    print("== %s / %s edits / differs in %s: %d edits tried, seed %d" % (name, kinds, want, tried, seed))
    if not best:
        print("NONE FOUND")
        return
    _, A, B = best
    report(A, B, kw)


def grows(A, B):
    """a growth edit in the source: every definition of A is in B, unchanged or with something added around old parts"""
    def emb(x, y):
        if x == y:
            return True
        if isinstance(x, tuple) and isinstance(y, tuple):
            if any(emb(x, c) for _, c in (sub(y) if y and isinstance(y[0], str) else [])):
                return True
            return len(x) == len(y) and all(emb(p, q) for p, q in zip(x, y))
        return False
    for m, a in A.mods.items():
        b = B.mods.get(m)
        if not b or a.types != b.types:
            return False
        for d, f in a.funs.items():
            if d not in b.funs or b.funs[d][0] != f[0] or not emb(f[1], b.funs[d][1]):
                return False
    return True


def report(A, B, kw):
    print("--- program before\n" + show(A))
    sa, sb = show(A).split("\n"), show(B).split("\n")
    print("--- after the edit (changed lines only)\n" + "\n".join(["+ " + l for l in sb if l not in sa] + ["- " + l for l in sa if l not in sb]))
    ref, _ = clean(B)
    st, _ = Delta(clean(A)[0], **kw).build(B)
    print("--- tables that differ: " + " ".join(diff(st, ref)))
    for f in ("sig", "er", "rec", "L2", "cand", "sret", "split", "conv", "ev", "rep"):
        a, b, o = getattr(clean(A)[0], f), getattr(st, f), getattr(ref, f)
        if f in ("rec", "L2"):
            a, b, o = sorted(a), sorted(b), sorted(o)
        if canon(b) != canon(o):
            print("  %-5s before the edit %s\n        incremental     %s\n        clean           %s" % (f, a, b, o))
    x, y = st.output().split("\n"), ref.output().split("\n")
    for l in x:
        if l not in y:
            print("  incremental: " + l)
    for l in y:
        if l not in x:
            print("  clean:       " + l)


if __name__ == "__main__":
    main()
