"""Does the path-dependent rule of engine.rounds matter? Compare it with the greatest fixpoint, and test monotonicity."""
import random
import engine
from test import *
r, c = random.Random(1), Counter()
for i in range(1500):
    g = Gen(i)
    P = g.program(3, 4, 3)
    engine.PATH = False
    a = valid(P)
    engine.PATH = True
    b = valid(P)
    if not a or not b:
        continue
    c["programs"] += 1
    c["rounds differ from the greatest fixpoint"] += a.er != b.er
    W, ts = Work(), sorted(b.pw)
    R = lambda s: engine.rounds(b.pw, b.co, b.partners, s, W)
    full = R(ts)
    c["a smaller start gives an answer that is not a subset"] += any(not R([t for t in ts if r.random() < .6]) <= full for _ in range(8))
print(dict(c))
