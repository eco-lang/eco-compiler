#!/usr/bin/env python3
"""spec-predict-summary.py <id> [dev|eval|all]: the tables of one spec-predict loop iteration
(benchmarks/spec-predict-loop.md section 6), each next to the baseline, and the verdict checks.

Reads the raw folder of <id> ($RAW_ROOT/<id>/; for 00-baseline the fixed baseline folder
$KEEP/baseline/, which holds the bound round's files and the figures measured at loop setup in
the same layout). Prints Markdown and writes it to benchmarks/spec-predict-loop/<id>/summary.md
(00-baseline: to 00-baseline/summary.md), with small raw files copied to .../<id>/raw/.

Exit status 0 even when a check fails: the verdict lines say PASS / FAIL / missing; the agent
writes the verdict into results.md.
"""
import csv, glob, importlib.util, json, math, os, re, shutil, statistics, sys

KEEP = "/home/dev/ecorun-keep/predloop-inputs"
RAW_ROOT = "/tmp/ecorun/predloop"
LOOP_DIR = "/work/benchmarks/spec-predict-loop"
HERE = os.path.dirname(os.path.abspath(__file__))
_s = importlib.util.spec_from_file_location("ulog", os.path.join(HERE, "spec-predict-ulog.py"))
ulog = importlib.util.module_from_spec(_s)
_s.loader.exec_module(ulog)

ID = sys.argv[1]
STAGE = sys.argv[2] if len(sys.argv) > 2 else "all"
BASE = f"{KEEP}/baseline"
RAW = BASE if ID == "00-baseline" else f"{RAW_ROOT}/{ID}"
# Verdict constants (spec-predict-loop.md section 5).
D1_BAR = 1.10
D3_FIRST_TOL, D3_EXIT_TOL = 1.10, 1.05
out = []
p = out.append

cat = {}
for line in open(f"{KEEP}/jit-core.txt"):
    if line.strip() and not line.startswith("#"):
        n, c = line.split()
        cat[n] = c
order = list(cat)
gm = lambda xs: math.exp(sum(map(math.log, xs)) / len(xs))


def jload(path):
    return {w["name"]: w for w in json.load(open(path))["workloads"]}


def d1_row(folder, variant):
    """Overall/category geomean of eco-run / AOT (the baseline's AOT row of the same variant)."""
    f = f"{folder}/peak-{variant}.json"
    if not os.path.exists(f):
        return None
    base = jload(f"{BASE}/aot-{variant}.json")
    e = jload(f)
    if any(n not in e for n in order):
        return None          # a subset row (ONLY=...): not a D1 result
    ok = all(e[n]["ok"] for n in order) and all(e[n]["size"] == base[n]["size"] for n in order)
    r = {n: e[n]["ecoNative"] / base[n]["ecoNative"] for n in order}
    cats = {c: gm([r[n] for n in order if cat[n] == c]) for c in ("alloc", "closure", "numeric", "kernel")}
    lo = gm([e[n].get("ecoNativeMinMs", e[n]["ecoNative"]) / base[n]["ecoNative"] for n in order])
    hi = gm([e[n].get("ecoNativeMaxMs", e[n]["ecoNative"]) / base[n]["ecoNative"] for n in order])
    return dict(overall=gm(list(r.values())), cats=cats, over=sum(x > 1.10 for x in r.values()), lo=lo, hi=hi,
                ok=ok, per=r)


def report_counters(err_path):
    """The --report-lowering rows of a stderr file: name -> (seconds, count)."""
    c = {}
    if not os.path.exists(err_path):
        return c
    unit = {"s": 1.0, "ms": 1e-3, "µs": 1e-6, "ns": 1e-9}
    for line in open(err_path, errors="replace"):
        m = re.match(r"^\s+(eco-run: [^0-9].*?)\s{2,}([0-9.]+) (s|ms|µs|ns)\s+\S+\s+(\d+)\s*$", line)
        if m:
            c[m.group(1).strip()] = (float(m.group(2)) * unit[m.group(3)], int(m.group(4)))
    return c


def self_rows(folder):
    """label -> dict(wall, rss_kb, rc, mlir, counters) from self.log and self/<label>.err."""
    rows = {}
    path = f"{folder}/self.log"
    if not os.path.exists(path):
        return rows
    for line in open(path):
        m = re.match(r"^(?:\S+ )?(\S+) rc=(\S+) wall ([0-9.]+) rss_kb (\d+) load (\S+) -> (\S+) mlir (\S+)", line)
        if m:
            label = m.group(1)
            rows[label] = dict(rc=m.group(2), wall=float(m.group(3)), rss=int(m.group(4)), load=m.group(5),
                               mlir=m.group(7), c=report_counters(f"{folder}/self/{label}.err"))
    return rows


def startup_rows(folder):
    path = f"{folder}/startup.csv"
    if not os.path.exists(path):
        return {}
    return {f"{r['program']}/{r['probe']}:{r['mode']}": r for r in csv.DictReader(open(path))}


def fnum(x, f="{:.3f}"):
    try:
        return f.format(float(x))
    except (TypeError, ValueError):
        return "-"


def section_d1():
    p("### D1: jit-core short runs against AOT (26 workloads x 3 processes, median of process medians)\n")
    p("| row | alloc | closure | numeric | kernel | **overall** | > 1.10 | spread (min-max proc gm) | ok |")
    p("|---|---|---|---|---|---|---|---|---|")
    for folder, who in ((BASE, "baseline"), (RAW, ID)):
        if who == ID and ID == "00-baseline":
            continue
        for v in ("o2", "p4", "o0"):
            r = d1_row(folder, v)
            if r:
                p(f"| {who} {v} | " + " | ".join(f"{r['cats'][c]:.3f}" for c in ("alloc", "closure", "numeric", "kernel"))
                  + f" | **{r['overall']:.3f}** | {r['over']} | {r['lo']:.3f}-{r['hi']:.3f} | {r['ok']} |")
    if os.path.exists(f"{RAW}/aot-o2.json") and ID != "00-baseline":
        a = jload(f"{RAW}/aot-o2.json"); b = jload(f"{BASE}/aot-o2.json")
        p(f"\nAOT re-time (drift check, information): today's AOT / baseline AOT geomean "
          f"{gm([a[n]['ecoNative'] / b[n]['ecoNative'] for n in order]):.3f}")
    p("")


D2_ORDER = ["json-long", "json", "expr-parser", "word-freq", "string-search-split-rope", "bytes-dynamic",
            "dict", "hashed-spine", "list-prepend-append", "binary-trees", "mandelbrot"]


def d2_rows(folder):
    res = {}
    for L in D2_ORDER:
        pre = f"{folder}/probe/{L}"
        if not os.path.exists(pre + ".ulog.events.csv"):
            continue
        c = report_counters(pre + ".err")
        u = ulog.analyse(pre + ".ulog")
        res[L] = dict(c=c, u=u)
    return res


def section_d2():
    p("### D2: speculation accounting on Bench workloads (report counters; unit-log timing)\n")
    p("json-long = `json=25000 --warmup 262 --runs 10` (the bound round's probe); the others "
      "`--warmup 1 --runs 5` at D1 size. spec = speculative units lowered (report), used / unused (report), "
      "CPU-s = speculative CPU / unused CPU (report), pauses = lazy pauses (report), spec end = last speculative "
      "job lowered after main, warm-up end = the same before the first long gap in first calls (log).\n")
    p("| workload | row | plan units | first-called | run s | spec | used | unused | spec CPU-s | wasted CPU-s | pauses s (n) | spec end s | warm-up end s |")
    p("|---|---|---|---|---|---|---|---|---|---|---|---|---|")
    base = d2_rows(BASE)
    mine = d2_rows(RAW) if ID != "00-baseline" else {}
    for L in D2_ORDER:
        for who, rows in (("baseline", base), (ID, mine)):
            if L not in rows:
                continue
            c, u = rows[L]["c"], rows[L]["u"]
            g = lambda k, i: c.get(k, (None, None))[i]
            p(f"| {L} | {who} | {u['plan_units']} | {u['first_called']} | {u['run_s']:.2f} | "
              f"{g('eco-run: speculative units lowered', 1)} | {g('eco-run: speculative units used', 1)} | "
              f"{g('eco-run: speculative units unused', 1)} | {fnum(g('eco-run: speculative units lowered', 0), '{:.2f}')} | "
              f"{fnum(g('eco-run: speculative units unused', 0), '{:.2f}')} | "
              f"{fnum(g('eco-run: lazy pauses', 0), '{:.2f}')} ({g('eco-run: lazy pauses', 1)}) | "
              f"{u['spec_end_s']:.2f} | {u['spec_end_warm_s']:.2f} |")
    for who, rows in (("baseline", base), (ID, mine)):
        ks = [L for L in rows if L != "json-long"]
        if ks:
            tot = lambda k, i: sum(rows[L]["c"].get(k, (0, 0))[i] for L in ks)
            p(f"| **sum of the 10** | {who} | | | | {tot('eco-run: speculative units lowered', 1)} | "
              f"{tot('eco-run: speculative units used', 1)} | {tot('eco-run: speculative units unused', 1)} | "
              f"{tot('eco-run: speculative units lowered', 0):.2f} | {tot('eco-run: speculative units unused', 0):.2f} | "
              f"{tot('eco-run: lazy pauses', 0):.2f} | | |")
    p("")


D3_KEYS = ["hello/run:dev", "hello/run:opt", "bench/list:dev", "bench/list:opt", "bench/ep1:dev", "bench/ep1:opt"]
E3_KEYS = ["compiler/make-bench:opt", "compiler/make-hello:opt"]


def section_startup(keys, title):
    p(title + "\n")
    p("| probe | row | to main s | first output s | exit s (median) | walls | RSS kB | spec units | unused | spec CPU-s | unused CPU-s | pauses s | exit wait s | first-called | out / file digest |")
    p("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|")
    b = startup_rows(BASE)
    m = startup_rows(RAW) if ID != "00-baseline" else {}
    for k in keys:
        for who, rows in (("baseline", b), (ID, m)):
            r = rows.get(k)
            if not r:
                continue
            p(f"| {k} | {who} | {fnum(r['to_main_s'])} | {fnum(r['first_output_s'])} | {fnum(r['exit_s'])} | {r['walls']} | "
              f"{r['rss_kb']} | {r['spec_units']} | {r['spec_unused']} | {fnum(r['spec_cpu_s'])} | {fnum(r['spec_unused_s'])} | "
              f"{fnum(r['pause_s'])} | {fnum(r['exit_wait_s'], '{:.4f}')} | {r.get('first_called') or '-'} | "
              f"{r['out_sha16']} / {r.get('file_sha16') or '-'} |")
    p("")


def section_self():
    p("### E1 / E2: the compiler's self-build under eco-run (E1 -O2, E2 -O0)\n")
    p("| row | run | wall s | peak RSS kB | spec units | used | unused | spec CPU-s | unused CPU-s | lazy pauses s | to main s | exit wait s | output |")
    p("|---|---|---|---|---|---|---|---|---|---|---|---|---|")
    for who, folder in (("baseline", BASE), (ID, RAW)):
        if who == ID and ID == "00-baseline":
            continue
        for label, r in sorted(self_rows(folder).items()):
            c = r["c"]
            g = lambda k, i: c.get(k, (None, None))[i]
            p(f"| {who} | {label} | {r['wall']:.2f} | {r['rss']} | {g('eco-run: speculative units lowered', 1)} | "
              f"{g('eco-run: speculative units used', 1)} | {g('eco-run: speculative units unused', 1)} | "
              f"{fnum(g('eco-run: speculative units lowered', 0), '{:.1f}')} | {fnum(g('eco-run: speculative units unused', 0), '{:.1f}')} | "
              f"{fnum(g('eco-run: lazy pauses', 0), '{:.1f}')} | {fnum(g('eco-run: process start to guest main', 0), '{:.2f}')} | "
              f"{fnum(g('eco-run: speculation exit wait', 0), '{:.4f}')} | {r['mlir']} |")
    p("")


def verdict():
    p("### Verdict checks (spec-predict-loop.md section 5)\n")
    if ID == "00-baseline":
        p("Baseline: no verdict.\n")
        return
    lines = []
    bs = self_rows(BASE); ms = self_rows(RAW)
    bw = [r["wall"] for k, r in bs.items() if k.startswith("o2-")]
    mw = [r["wall"] for k, r in ms.items() if k.startswith("o2-")]
    # Noise: the largest relative spread of the bound round's repeated self-build pairs (section 5).
    limit = statistics.mean(bw) * (1 + max(0.01, 2 * NOISE_REL)) if bw else None
    if mw and limit:
        mean = statistics.mean(mw)
        lines.append(f"- E1 wall: mean {mean:.2f} s over {len(mw)} runs; limit {limit:.2f} s "
                     f"(baseline mean {statistics.mean(bw):.2f} s + max(1 %, 2 x {NOISE_REL * 100:.2f} %)): "
                     f"**{'PASS' if mean <= limit else 'FAIL'}**")
        waste = [r["c"].get("eco-run: speculative units unused", (None,))[0] for k, r in ms.items() if k.startswith("o2-")]
        lines.append(f"- E1 wasted speculative CPU-s (ranking measure): {', '.join(fnum(x, '{:.1f}') for x in waste)} "
                     f"(baseline {', '.join(fnum(r['c'].get('eco-run: speculative units unused', (None,))[0], '{:.1f}') for k, r in bs.items() if k.startswith('o2-'))})")
    else:
        lines.append("- E1 wall: missing")
    bad = [k for k, r in ms.items() if r["rc"] != "0" or r["mlir"] != SELF_SHA16]
    lines.append(f"- E1/E2 outputs == compiler.mlir: {'PASS' if ms and not bad else ('FAIL ' + str(bad) if ms else 'missing')}")
    r = d1_row(RAW, "o2")
    lines.append(f"- D1 overall {r['overall']:.3f} <= {D1_BAR}: **{'PASS' if r['overall'] <= D1_BAR and r['ok'] else 'FAIL'}**"
                 if r else "- D1: missing")
    b = startup_rows(BASE); m = startup_rows(RAW)
    if all(k in m for k in D3_KEYS):
        regress = []
        for k in D3_KEYS:
            bw_ = [float(x) for x in b[k]["walls"].split()]
            lim_exit = max(max(bw_), D3_EXIT_TOL * float(b[k]["exit_s"]))
            lim_first = D3_FIRST_TOL * float(b[k]["first_output_s"])
            if float(m[k]["exit_s"]) > lim_exit or float(m[k]["first_output_s"]) > lim_first:
                regress.append(f"{k} (exit {float(m[k]['exit_s']):.3f} > {lim_exit:.3f} or first "
                               f"{float(m[k]['first_output_s']):.3f} > {lim_first:.3f})")
        lines.append(f"- D3 no regression: **{'PASS' if not regress else 'FAIL ' + '; '.join(regress)}**")
        bad = [k for k in D3_KEYS if m[k].get("check") not in ("ok", "recorded")]
        lines.append(f"- D3 outputs identical: {'PASS' if not bad else 'FAIL ' + str(bad)}")
    else:
        lines.append("- D3: missing")
    e3 = [k for k in E3_KEYS if k in m]
    if e3:
        bad = [k for k in e3 if m[k].get("check") != "ok"]
        lines.append(f"- E3 outputs identical: {'PASS' if not bad else 'FAIL ' + str(bad)}")
    p("\n".join(lines) + "\n")


SELF_SHA16 = next(l.split()[0][:16] for l in open(f"{KEEP}/SHA256SUMS") if l.split()[1] == "./compiler.mlir")
NOISE_REL = float(open(f"{KEEP}/noise.txt").read().split()[0])

p(f"## {ID}: summary ({STAGE})\n")
p(f"Raw folder: `{RAW}`\n")
if STAGE in ("dev", "all"):
    section_d1(); section_d2()
    section_startup(D3_KEYS, "### D3: start-up probes (lazy, median of 5 when under 10 s)")
if STAGE in ("eval", "all"):
    section_self()
    section_startup(E3_KEYS, "### E3: the compiler under eco-run on other jobs (`make --optimize` of Bench and of Hello; unit log)")
if STAGE == "all":
    verdict()
text = "\n".join(out)
print(text)
dest = f"{LOOP_DIR}/{ID}"
os.makedirs(dest, exist_ok=True)
if ID != "00-baseline":
    os.makedirs(f"{dest}/raw", exist_ok=True)
open(f"{dest}/summary{'' if STAGE == 'all' else '-' + STAGE}.md", "w").write(text + "\n")
for f in ("rows.log", "self.log", "startup.csv", "peak-o2.json", "peak-p4.json", "peak-o0.json", "aot-o2.json"):
    if os.path.exists(f"{RAW}/{f}") and ID != "00-baseline":
        shutil.copy(f"{RAW}/{f}", f"{dest}/raw/{f}")
