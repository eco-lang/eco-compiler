#!/usr/bin/env python3
"""mk6.py: phase-6 tables. Full suite (N=1) against the phase-5 final tree; the 42 phase-6 rows (N=3, and N=5
where given) against phase6-baseline. Prints markdown to stdout."""
import json, sys, math
sys.path.insert(0, "/tmp/jvm5/bench")
from analyse import CATS, cat_of, gm

D = "/work/design_docs/jvm-backend/benchmarks-native-vs-jvm/"
S = "/tmp/jvm6/P6-05/"
F = {r["name"]: r for r in json.load(open(S + "full/results.json"))["workloads"]}
P5 = {r["name"]: r for r in json.load(open(D + "final-tree/results-native-sizes.json"))["workloads"]}
B6 = {r["name"]: r for r in json.load(open(D + "phase6-baseline/results.json"))["workloads"]}
R3 = {r["name"]: r for r in json.load(open(S + "rows3/results.json"))["workloads"]}
R5 = {}
for p in sys.argv[1:]:
    R5.update({r["name"]: r for r in json.load(open(p))["workloads"]})
LOW = 10
q = lambda a, b: None if a is None or b is None else max(a, 0.5) / max(b, 0.5)
fm = lambda x: "-" if x is None else (str(int(x)) if float(x).is_integer() else f"{x:.1f}")
names = list(F)
out = []
def P(s=""): out.append(s)

P("### Per-category geometric means (JVM / native, native sizes)")
P()
P("| category | n | steady: phase 5 final | **phase 6** | default: phase 5 final | **phase 6** | JVM MiB steady: phase 5 | **phase 6** |")
P("|---|---:|---:|---:|---:|---:|---:|---:|")
def row(label, rs):
    a = gm([q(P5[n]["ecoJvmSteady"], P5[n]["ecoNative"]) for n in rs])
    b = gm([q(F[n]["ecoJvmSteady"], F[n]["ecoNative"]) for n in rs])
    c = gm([q(P5[n]["ecoJvm"], P5[n]["ecoNative"]) for n in rs])
    d = gm([q(F[n]["ecoJvm"], F[n]["ecoNative"]) for n in rs])
    e = gm([P5[n]["ecoJvmSteadyPeakMiB"] for n in rs]); f = gm([F[n]["ecoJvmSteadyPeakMiB"] for n in rs])
    P(f"| {label} | {len(rs)} | {a:.2f} | **{b:.2f}** | {c:.2f} | **{d:.2f}** | {e:.0f} | **{f:.0f}** |")
for c, _ in CATS:
    row(c, [n for n in names if cat_of(n) == c])
row("**all**", names)
hi = [n for n in names if F[n]["ecoNative"] >= LOW]
row(f"native >= {LOW} ms", hi)
P()
rk = sorted((q(F[n]["ecoJvmSteady"], F[n]["ecoNative"]), n) for n in hi)
cnt = lambda lo, h: sum(1 for t in rk if lo <= t[0] < h)
P(f"Of the {len(rk)} workloads with a native median of at least {LOW} ms: {cnt(0, 0.8)} faster on the JVM (< 0.8), "
  f"{cnt(0.8, 1.25)} at parity (0.8-1.25), {cnt(1.25, 2)} 1.25-2x slower, {cnt(2, 5)} 2-5x slower and {cnt(5, 1e9)} 5x or more slower.")
P()
for title, sel in (("10 best", rk[:10]), ("10 worst", rk[::-1][:10])):
    P(f"#### {title} (steady, phase 6)"); P()
    P("| ratio | workload | native → JVM ms | phase 5 final ratio |"); P("|---:|---|---|---:|")
    for r, n in sel:
        P(f"| {r:.2f} | {n} | {fm(F[n]['ecoNative'])} → {fm(F[n]['ecoJvmSteady'])} | {q(P5[n]['ecoJvmSteady'], P5[n]['ecoNative']):.2f} |")
    P()

P("### The phase-6 rows (N = 3 processes; steady; min / median of process medians)"); P()
P("| row | native med (baseline) | JVM baseline min / med | **JVM phase 6 min / med** | process medians | med after/before | **ratio to native** | baseline ratio | peak MiB before → after |")
P("|---|---:|---:|---:|---|---:|---:|---:|---|")
for n, w in R3.items():
    b = B6.get(n)
    x = R5.get(n, w)
    meds = " / ".join(fm(p.get("medianMs")) for p in (x.get("ecoJvmSteadyProcesses") or []))
    tag = " (N=5)" if n in R5 else ""
    pk = lambda r: max((p.get("peakKiB") or 0) for p in (r.get("ecoJvmSteadyProcesses") or [{}])) / 1024
    nat = b["ecoNative"] if b else x["ecoNative"]
    P(f"| {n}{tag} | {fm(nat)} | {fm(b['ecoJvmSteadyMinMs'])} / {fm(b['ecoJvmSteady'])} | **{fm(x['ecoJvmSteadyMinMs'])} / {fm(x['ecoJvmSteady'])}** | {meds} | "
      f"{x['ecoJvmSteady'] / b['ecoJvmSteady']:.2f} | **{('%.2fx' % q(x['ecoJvmSteady'], nat)) if nat else '-'}** | {('%.2fx' % q(b['ecoJvmSteady'], nat)) if nat else '-'} | {pk(b):.0f} → {pk(x):.0f} |")
P()

P("### Slower than before by more than 10% (JVM steady median)"); P()
P("Full suite (N=1) against the phase-5 final tree (N=1), and the phase-6 rows (N=3) against phase6-baseline (N=3).")
P()
P("| workload | source | before → after ms | x | native before → after |"); P("|---|---|---|---:|---|")
slow = []
for n in names:
    if n in R3:
        continue
    a, b = P5[n]["ecoJvmSteady"], F[n]["ecoJvmSteady"]
    if a and b and b / max(a, 0.5) > 1.10 and b - a >= 2:
        slow.append((b / a, n, "full N=1 vs phase-5 final", a, b, P5[n]["ecoNative"], F[n]["ecoNative"]))
for n, w in R3.items():
    x = R5.get(n, w); a, b = B6[n]["ecoJvmSteady"], x["ecoJvmSteady"]
    if b / a > 1.10:
        slow.append((b / a, n, "rows N=%d vs baseline" % (5 if n in R5 else 3), a, b, B6[n]["ecoNative"], x["ecoNative"]))
for r, n, src, a, b, na, nb in sorted(slow, reverse=True):
    P(f"| {n} | {src} | {fm(a)} → {fm(b)} | {r:.2f} | {fm(na)} → {fm(nb)} |")
P()
open(S + "slow-rows.txt", "w").write("\n".join(n for _, n, *_ in sorted(slow, reverse=True)) + "\n")

P("### All workloads (phase 6, N = 1)"); P()
P("| category | workload | native ms | JVM default | JVM steady | steady/native | phase 5 final | default/native | JVM MiB |")
P("|---|---|---:|---:|---:|---:|---:|---:|---:|")
for c, _ in CATS:
    for n in names:
        if cat_of(n) != c:
            continue
        w = F[n]
        P(f"| {c} | {n} | {fm(w['ecoNative'])} | {fm(w['ecoJvm'])} | {fm(w['ecoJvmSteady'])} | {q(w['ecoJvmSteady'], w['ecoNative']):.2f} | "
          f"{q(P5[n]['ecoJvmSteady'], P5[n]['ecoNative']):.2f} | {q(w['ecoJvm'], w['ecoNative']):.2f} | {fm(w['ecoJvmSteadyPeakMiB'])} |")
print("\n".join(out))
