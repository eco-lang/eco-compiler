"""Hand-made edits for situations that random programs reach seldom. Each case: (name, A, B, what must go wrong with which setting)."""
from test import *
from mincex import report

S, SI = ("C", "M.S", ()), ("I",)
i = lambda n: ("int", n)
v = lambda x: ("var", x)
call = lambda f, *a: ("call", "M." + f, a)
s = lambda a, b: ("con", "M.S", "S", (), (a, b))
plus = lambda *a: a[0] if len(a) == 1 else ("add", a[0], plus(*a[1:]))
TYPES = {"M.S": (0, (("S", (SI, SI)),)), "M.B": (1, (("B", (V0,)),))}
box = lambda e: ("con", "M.B", "B", (SI,), (e,))
big = lambda x: plus(*[x] * 8)


def prog(**fs):
    return Program({"M": Module(TYPES, {"M." + k: f for k, f in fs.items()})}, "M.main")


def main(e):
    return (((), SI), e)


# f(p, n) splits p; it calls itself with p, so once split it can justify itself. The only outside evidence is the
# struct that h builds, visible to main after inlining h. h is small only while the wrapper B Int is erased.
f_ = ((((S, SI)), SI), ("case", v("p0"), (("S", ("a", "b"), ("if", v("p1"), call("f", v("p0"), v("a")), big(v("b")))),), i(0)))
h_ = (((SI,), S), s(("case", box(v("p0")), (("B", ("y",), v("y")),), big(v("p0"))), i(1)))
g_ = (((SI,), SI), plus(("kernel", "k", box(v("p0"))), big(v("p0"))))
grow_A = prog(f=f_, h=h_, g=g_, main=main(call("f", call("h", i(3)), i(1))))
grow_B = prog(f=f_, h=h_, g=g_, main=main(("add", call("f", call("h", i(3)), i(1)), call("g", i(5)))))

# a new function equal to t, with a smaller name, becomes the representative; the structured return of c depends on it
t_ = (((SI,), S), s(big(v("p0")), i(1)))
c_ = (((SI,), S), ("if", big(v("p0")), call("t", v("p0")), call("t", i(2))))
look = lambda e: ("case", e, (("S", ("a", "b"), v("a")),), i(0))
rep_A = prog(t=t_, c=c_, main=main(look(call("c", i(1)))))
rep_B = prog(a=t_, t=t_, c=c_, main=main(("add", look(call("c", i(1))), look(call("a", i(4))))))

# g stops returning a fresh struct; f, which returns g's result, stops too, and only then may f's parameter be split
def ss(gbody):
    return prog(g=(((S, SI), S), gbody), f=(((S,), S), ("case", v("p0"), (("S", ("a", "b"), call("g", s(big(v("a")), v("b")), v("b"))),), s(i(0), i(0)))),
                main=main(look(call("f", s(i(1), i(2))))))
ss_A = ss(("if", big(v("p1")), s(i(1), i(2)), s(i(3), i(4))))
ss_B = ss(("if", big(v("p1")), s(i(1), i(2)), v("p0")))

CASES = [("pure growth, split parameters continued", grow_A, grow_B, dict(cont=("split",))),
         ("pure growth, every decision continued", grow_A, grow_B, VARIANTS["d-reeval"]),
         ("election moves under a structured return", rep_A, rep_B, dict(fault="read:fl:rep")),
         ("later stage not told of the earlier one", ss_A, ss_B, dict(fault="split:sret"))]

if __name__ == "__main__":
    for name, A, B, kw in CASES:
        ref, a = clean(B)[0], clean(A)[0]
        for v_ in ("c-local", "c-mark"):
            st, _ = Delta(clean(A)[0], **VARIANTS[v_]).build(B)
            assert not diff(st, ref), (name, v_, diff(st, ref))
        old = [x for x in a.rec if a.rec[x] == ref.rec.get(x)]
        print("=== %s: %s. Correct engines agree with clean. Old records unchanged: %d of %d; old live set kept: %s" % (
            name, kw, len(old), len(a.rec), a.rec.keys() <= ref.rec.keys()))
        report(A, B, kw)
