#!/usr/bin/env python3
"""detect-analyse.py: the figures of the detector comparison
(plans/eco-run-tiering-06x5-counting-detector.md, Design 5, 8 and 9) from the rows detect-run.py
took.

    detect-analyse.py [--root DIR] calibrate          N_cal, W6c and W6d from the `cal` rows
    detect-analyse.py [--root DIR] neq                N_eq from W1's rows
    detect-analyse.py [--root DIR] tables             every table of the record, as markdown
    detect-analyse.py [--root DIR] arms               one table per workload over every arm taken,
                                                      each arm read against `sample` by the same rule
                                                      (the either-detector follow-up: both, both-loops)
    detect-analyse.py [--root DIR] csv [--label-prefix P]   the rows as lines of runs.csv
    detect-analyse.py selftest                        the metric computations on synthetic logs

Definitions (the plan's): a unit is picked when `over_s` is set in hot.csv; the oracle of W1 and
W2 is step 00's hot list (valid only when the run's plan hash is 00's), elsewhere the units with
`cpu_s >= theta` in the workload's sample-only rows (the sampler's own measure); precision and
recall by unit, recall by hot-time weight, wasted tier work (tier lowering time of the picks
outside the oracle over that of all picks). A difference between two arms counts only above
n = max(1 %, 2 x the larger spread), spread = (max - min) / median.

Standard library only. Reads <root>/rows.jsonl and the kept unit-log files; writes nothing.
"""
import argparse, json, os, statistics, sys, tempfile

DEFAULT_ROOT = "/tmp/ecorun/tier-build/step06x5/meas"
KEEP00 = "/tmp/ecorun/tier-build/keep/tier00"
GRID = [50 * 2 ** k for k in range(12)]
THETA_S = 0.010
PLAN_HASH = {"W1": "9d342357ad7f58ca", "W2": "c95fe05563edc055"}
HOTLIST = {"W1": "hotlist-opt-a.csv", "W2": "hotlist-dev-a.csv"}
PRIMARY = ["W1", "W3", "W4", "W5"]


# ---- reading ----------------------------------------------------------------------------------

def read_hot(path):
    """hot.csv: (header pairs, {unit: dict(cpu_s, state, over_s, calls)})."""
    L = open(path).read().split("\n")
    head = dict(w.split("=", 1) for w in L[0].split() if "=" in w)
    cols = L[1].split(",")
    units = {}
    for l in L[2:]:
        if not l:
            continue
        c = l.split(",")
        if len(c) != len(cols):
            continue
        r = dict(zip(cols, c))
        units[int(r["unit"])] = dict(cpu_s=float(r["cpu_s"]), state=r["state"],
                                     over_s=float(r["over_s"]) if r["over_s"] else None,
                                     calls=int(r["calls"]) if r.get("calls") else 0,
                                     by=r.get("by", ""))
    return head, units


def read_events(path):
    """events.csv: (header pairs, rows as lists)."""
    L = open(path).read().split("\n")
    head = dict(w.split("=", 1) for w in L[0].split() if "=" in w)
    return head, [l.split(",") for l in L[2:] if l]


def unit_heads(path):
    """functions.csv -> {unit: head name} (the first function of each unit in file order is not
    always the head, so the plan's members column is used when present)."""
    heads = {}
    for l in open(path).read().split("\n")[1:]:
        c = l.split(",")
        if len(c) >= 3 and c[2] != "":
            heads.setdefault(int(c[2]), c[1])
    return heads


def rows_of(root):
    p = os.path.join(root, "rows.jsonl")
    return [json.loads(l) for l in open(p)] if os.path.exists(p) else []


def row_dir(root, rec):
    w = rec["workload"].replace(":", "_")
    cpus = rec.get("cpus")
    suffix = f"-c{cpus}" if cpus and cpus != os.cpu_count() else ""
    return os.path.join(root, w + suffix, f"{rec['label']}-{rec['row']}")


# ---- the metrics ------------------------------------------------------------------------------

def spread(v):
    return (max(v) - min(v)) / statistics.median(v) if len(v) > 1 and statistics.median(v) else 0.0


def noise(a, b):
    """n = max(1 %, 2 x the larger spread)."""
    return max(0.01, 2 * max(spread(a), spread(b)))


def reading(count, sample):
    """(d, n, word) of `count` against `sample` (lists of runs; lower is better)."""
    d = statistics.median(count) / statistics.median(sample) - 1
    n = noise(count, sample)
    return d, n, "better" if d < -n else "worse" if d > n else "no different"


def the_word(readings):
    """The plan's rule over the readings of W1, W3, W4, W5 (a dict workload -> word)."""
    better = [w for w in PRIMARY if readings.get(w) == "better"]
    worse = [w for w in PRIMARY if readings.get(w) == "worse"]
    if any(w in ("W1", "W3") for w in better) and not worse:
        return "better"
    if worse and not better:
        return "worse"
    if better and worse:
        return "mixed"
    return "no different"


def scores(picks, oracle, weight, tier_s=None):
    """Precision and recall by unit, recall by weight, wasted tier work. `picks` and `oracle` are
    sets; `weight` maps the oracle's members to their weight; `tier_s` maps picks to their tier
    work seconds (None: wasted work is not computed)."""
    hit = picks & oracle
    out = dict(picks=len(picks), oracle=len(oracle), hits=len(hit),
               precision=len(hit) / len(picks) if picks else None,
               recall=len(hit) / len(oracle) if oracle else None,
               recall_weight=sum(weight[u] for u in hit) / sum(weight[u] for u in oracle) if oracle and sum(weight[u] for u in oracle) else None)
    if tier_s is not None:
        total = sum(tier_s.get(u, 0.0) for u in picks)
        out["wasted_tier"] = sum(tier_s.get(u, 0.0) for u in picks - oracle) / total if total else None
    return out


def picks_at(units, n):
    """Counting's offline picks at threshold n from final counts."""
    return {u for u, r in units.items() if r["calls"] >= n}


def sampler_set(units, theta=THETA_S):
    return {u for u, r in units.items() if r["state"] != "ineligible" and r["cpu_s"] >= theta}


def calibrate_n(pairs):
    """pairs: [(sample-only units, count-only units)] per workload. Returns (N_cal, table) with
    table[N] = (sum of C_w(N), sum of S_w); the grid value minimising the difference, a tie
    taking the larger N."""
    s = sum(len(sampler_set(su)) for su, _ in pairs)
    table = {n: (sum(len(picks_at(cu, n)) for _, cu in pairs), s) for n in GRID}
    best = min(GRID, key=lambda n: (abs(table[n][0] - s), -n))
    return best, table


# ---- commands ---------------------------------------------------------------------------------

def cal_rows(root):
    by = {}
    for r in rows_of(root):
        if r["label"] == "cal":
            by.setdefault(r["workload"], {})[r["row"]] = r
    return by


def cmd_calibrate(a):
    by = cal_rows(a.root)
    pairs, per = [], {}
    for w, rr in sorted(by.items()):
        if "sample-only" not in rr or "count-only" not in rr:
            sys.exit(f"{w}: missing a calibration row")
        _, su = read_hot(os.path.join(row_dir(a.root, rr["sample-only"]), "u.hot.csv"))
        _, cu = read_hot(os.path.join(row_dir(a.root, rr["count-only"]), "u.hot.csv"))
        pairs.append((su, cu))
        per[w] = (su, cu)
    n_cal, table = calibrate_n(pairs)
    print("| N | sum C_w(N) | sum S_w | difference |\n|---|---|---|---|")
    for n in GRID:
        c, s = table[n]
        print(f"| {n} | {c} | {s} | {abs(c - s)} |" + (" <- N_cal" if n == n_cal else ""))
    print(f"\nN_cal = {n_cal}\n")
    print("| workload | S_w | C_w(N_cal) | both | CPU share below N_cal | units >= N_cal with CPU < theta |\n|---|---|---|---|---|---|")
    pick_c, pick_d = None, None
    for w, (su, cu) in sorted(per.items()):
        S, C = sampler_set(su), picks_at(cu, n_cal)
        total = sum(r["cpu_s"] for r in su.values())
        below = sum(r["cpu_s"] for u, r in su.items() if cu.get(u, {"calls": 0})["calls"] < n_cal and r["state"] != "ineligible")
        share = below / total if total else 0.0
        cold_hot = len([u for u in C if su.get(u, {"cpu_s": 0.0})["cpu_s"] < THETA_S])
        print(f"| {w} | {len(S)} | {len(C)} | {len(S & C)} | {share:.3f} | {cold_hot} |")
        if w.startswith("B:"):
            if pick_c is None or share > pick_c[1]:
                pick_c = (w[2:], share)
            if pick_d is None or cold_hot > pick_d[1]:
                pick_d = (w[2:], cold_hot)
    print(f"\nW6c = {pick_c[0]} (share {pick_c[1]:.3f})\nW6d = {pick_d[0]} ({pick_d[1]} units)")
    if a.write:
        p = os.path.join(a.root, "workloads.json")
        wl = json.load(open(p))
        wl.update(N_cal=n_cal, W6c=dict(bench=pick_c[0]), W6d=dict(bench=pick_d[0]))
        open(p, "w").write(json.dumps(wl, indent=1))


def cmd_neq(a):
    """N_eq: the grid value whose pick count on W1's count-only run(s) is nearest to the number of
    units W1's `sample` rows queued (the median over the rows taken so far); a tie takes the
    larger N. In-sample by construction."""
    rows = [r for r in rows_of(a.root) if r["workload"] == "W1" and r["label"].startswith("p") and int(r.get("cpus") or 12) == os.cpu_count()]
    queued = [sum(r.get("tier_rows", {}).values()) for r in rows if r["row"] == "sample"]
    only = [r for r in rows if r["row"] == "count-only"]
    if not queued or not only:
        sys.exit("N_eq needs a sample row and a count-only row of W1")
    target = statistics.median(queued)
    _, cu = read_hot(os.path.join(row_dir(a.root, only[0]), "u.hot.csv"))
    best = min(GRID, key=lambda n: (abs(len(picks_at(cu, n)) - target), -n))
    print(f"N_eq = {best}: the sample rows queued {queued} units; count-only picks at N_eq: {len(picks_at(cu, best))}; "
          + ", ".join(f"{n}:{len(picks_at(cu, n))}" for n in GRID))
    if a.write:
        p = os.path.join(a.root, "workloads.json")
        wl = json.load(open(p))
        wl["N_eq"] = best
        open(p, "w").write(json.dumps(wl, indent=1))


def med(v):
    v = [x for x in v if x is not None]
    return statistics.median(v) if v else None


def fmt(x, nd=2):
    return "-" if x is None else f"{x:.{nd}f}" if isinstance(x, float) else str(x)


def pct(x):
    return "-" if x is None else f"{100 * x:+.1f} %"


def grouped(root):
    """{(workload, cpus): {row: [records of the passes p1.., in pass order]}} and the other rows."""
    g, other = {}, []
    for r in rows_of(root):
        cpus = int(r.get("cpus") or os.cpu_count())
        if r["label"][0] == "p" and r["label"][1:].isdigit():
            g.setdefault((r["workload"], cpus), {}).setdefault(r["row"], []).append(r)
        else:
            other.append(r)
    return g, other


def logs_of(root, r):
    """The unit logs of a row as {part: prefix}: one ("") for a single process; for W4 one per
    jit-core workload, the first of its three processes (by pid)."""
    d = row_dir(root, r)
    if r["workload"] != "W4":
        return {"": os.path.join(d, "u")}
    out = {}
    for f in sorted(os.listdir(os.path.join(d, "ulog"))):
        if f.endswith(".hot.csv") and not f.startswith("--"):
            out.setdefault(f[:-len(".hot.csv")].rsplit("-", 1)[0], os.path.join(d, "ulog", f[:-len(".hot.csv")]))
    return out


def hot_of(root, r):
    """{(part, unit): row of hot.csv} over the row's unit logs."""
    out = {}
    for part, prefix in logs_of(root, r).items():
        if os.path.exists(prefix + ".hot.csv"):
            for u, x in read_hot(prefix + ".hot.csv")[1].items():
                out[(part, u)] = x
    return out


def oracle_of(root, w, rows, recs):
    """(oracle set, weights, label) for workload w: step 00's hot list when the plan hash is 00's,
    else the units with cpu_s >= theta in any sample-only pass (weight: the median cpu_s)."""
    if w in PLAN_HASH and all(r.get("plan_hash") == PLAN_HASH[w] for r in recs):
        weight = {}
        L = open(os.path.join(KEEP00, HOTLIST[w])).read().split("\n")
        cols = L[0].split(",")
        for l in L[1:]:
            c = l.split(",")
            if len(c) == len(cols):
                weight[("", int(c[cols.index("unit")]))] = float(c[cols.index("t0_s")])
        return set(weight), weight, "step 00 hot list"
    cpu = {}
    for r in rows.get("sample-only", []):
        for u, x in hot_of(root, r).items():
            if x["state"] != "ineligible":
                cpu.setdefault(u, []).append(x["cpu_s"])
    n = max(1, len(rows.get("sample-only", [])))
    weight = {u: statistics.median(v + [0.0] * (n - len(v))) for u, v in cpu.items()}
    weight = {u: x for u, x in weight.items() if x >= THETA_S}
    return set(weight), weight, "sample-only reference" + (" (plan hash differs)" if w in PLAN_HASH else "")


def tier_work(root, r):
    """{unit: lowering seconds of its tier job} of a row."""
    out = {}
    for part, prefix in logs_of(root, r).items():
        if not os.path.exists(prefix + ".events.csv"):
            continue
        for e in read_events(prefix + ".events.csv")[1]:
            if e[1] == "tier" and e[4] and e[5]:
                out[(part, int(e[0]))] = float(e[5]) - float(e[4])
    return out


def cmd_tables(a):
    g, other = grouped(a.root)
    wl = json.load(open(os.path.join(a.root, "workloads.json")))
    n_cal = wl.get("N_cal")
    order = ["W1", "W2", "W3", "W4", "W5", "W6a", "W6b", "W6c", "W6d"]
    fig = lambda rs: [r["figure"] for r in rs if r.get("figure") is not None]
    print(f"N_cal = {n_cal}, N_eq = {wl.get('N_eq')}, W6c = {wl.get('W6c')}, W6d = {wl.get('W6d')}\n")

    print("## Primary table\n")
    print("| workload | figure | off-O0 | off-O2 | sample | count | d = count/sample - 1 | n | reading |\n|---|---|---|---|---|---|---|---|---|")
    readings = {}
    for w in order[:5]:
        rows = g.get((w, os.cpu_count()), {})
        if not all(k in rows for k in ("sample", "count")):
            continue
        d, n, word = reading(fig(rows["count"]), fig(rows["sample"]))
        readings[w] = word
        unit = rows["sample"][0].get("figure_unit")
        print(f"| {w} | {unit} | " + " | ".join(fmt(med(fig(rows.get(k, [])))) for k in ("off-O0", "off-O2", "sample", "count"))
              + f" | {pct(d)} | {100 * n:.1f} % | {word} |")
    print(f"\nThe word by the rule (W1, W3, W4, W5): **{the_word(readings)}**\n")

    print("## Every arm\n")
    print("| workload | cpus | row | runs | median | spread | user+sys s | peak RSS MiB | picked | tiered | tier lowering s | facts s | first publish s after main | loads |\n|---|---|---|---|---|---|---|---|---|---|---|---|---|---|")
    for (w, cpus), rows in sorted(g.items(), key=lambda kv: (order.index(kv[0][0]) if kv[0][0] in order else 99, -kv[0][1])):
        for row, rs in rows.items():
            f = fig(rs)
            print(f"| {w} | {cpus} | {row} | {', '.join(fmt(x) for x in f)} | {fmt(med(f))} | {100 * spread(f):.1f} % | "
                  f"{fmt(med([r.get('cpu_s') for r in rs]))} | {fmt(med([r.get('max_rss_kb') for r in rs]) / 1024, 0)} | "
                  f"{fmt(med([r.get('units_picked') for r in rs]))} | {fmt(med([r.get('units_tiered') for r in rs]))} | "
                  f"{fmt(med([r.get('tier_lower_s') for r in rs]))} | {fmt(med([r.get('tier_facts_s') for r in rs]))} | "
                  f"{fmt(med([r.get('first_publish_s') for r in rs]))} | {', '.join(fmt(r['load_1m']) for r in rs)} |")

    print("\n## Readings of every pair (d against the first arm; n = max(1 %, 2 x the larger spread))\n")
    print("| workload | cpus | pair | d (figure) | n | reading | d (wall) | d (user+sys) |\n|---|---|---|---|---|---|---|---|")
    pairs = [("count", "sample"), ("sample-only", "off-O0"), ("count-only", "off-O0"), ("count-only", "sample-only"),
             ("sample", "off-O0"), ("count", "off-O0"), ("sample", "off-O2"), ("count", "off-O2"), ("count-eq", "sample"),
             ("count-loops", "sample"), ("count-loops", "count"), ("count-loops-only", "off-O0"), ("count-loops-only", "count-only")]
    flags = {}
    for (w, cpus), rows in sorted(g.items(), key=lambda kv: (order.index(kv[0][0]) if kv[0][0] in order else 99, -kv[0][1])):
        for x, y in pairs:
            if x in rows and y in rows:
                d, n, word = reading(fig(rows[x]), fig(rows[y]))
                flags[(w, cpus, x, y)] = word
                dw = med([r["wall_s"] for r in rows[x]]) / med([r["wall_s"] for r in rows[y]]) - 1
                dc = med([r["cpu_s"] for r in rows[x]]) / med([r["cpu_s"] for r in rows[y]]) - 1
                print(f"| {w} | {cpus} | {x} / {y} | {pct(d)} | {100 * n:.1f} % | {word} | {pct(dw)} | {pct(dc)} |")
    full = os.cpu_count()
    long_missed = any(flags.get((w, full, "count", "sample")) == "worse" and flags.get((w, full, "count-loops", "sample")) != "worse"
                      for w in ("W6a", "W6c"))
    if any((w, full, "count-loops", "sample") in flags for w in ("W6a", "W6c")):
        print(f"\nEntry counts miss long calls: **{'yes' if long_missed else 'no'}**")

    print("\n## Wrong picks and misses\n")
    print("| workload | row | from | oracle | picks | oracle size | hits | precision | recall | recall by hot time | wasted tier work |\n|---|---|---|---|---|---|---|---|---|---|---|")
    for (w, cpus), rows in sorted(g.items(), key=lambda kv: (order.index(kv[0][0]) if kv[0][0] in order else 99)):
        if cpus != full:
            continue
        recs = [r for rs in rows.values() for r in rs]
        O, weight, label = oracle_of(a.root, w, rows, recs)
        def line(row, origin, P, tw):
            s = scores(P, O, weight, tw)
            print(f"| {w} | {row} | {origin} | {label} | {s['picks']} | {s['oracle']} | {s['hits']} | {fmt(s['precision'], 3)} | "
                  f"{fmt(s['recall'], 3)} | {fmt(s['recall_weight'], 3)} | {fmt(s.get('wasted_tier'), 3)} |")
        for row in ("sample", "count", "count-eq", "count-loops", "both", "both-loops"):
            for r in rows.get(row, [])[:1]:      # the first pass's run
                hu = hot_of(a.root, r)
                line(row, f"tiered run {r['label']}", {u for u, x in hu.items() if x["over_s"] is not None}, tier_work(a.root, r))
        for r in rows.get("sample-only", [])[:1]:
            hu = hot_of(a.root, r)
            line("sample", "offline, sample-only " + r["label"], sampler_set(hu), None)
        for row in ("count-only", "count-loops-only"):
            for r in rows.get(row, [])[:1]:
                hu = hot_of(a.root, r)
                for n in ([n_cal] if n_cal else []) + ([wl["N_eq"]] if w == "W1" and wl.get("N_eq") and wl["N_eq"] != n_cal else []):
                    line(row.replace("-only", ""), f"offline, {row} {r['label']}, N={n}", picks_at(hu, n), None)

    print("\n## Offline sweep of counting's threshold (from the count-only row of pass 1)\n")
    print("| workload | " + " | ".join(str(n) for n in GRID) + " |\n|---|" + "---|" * len(GRID))
    for (w, cpus), rows in sorted(g.items(), key=lambda kv: (order.index(kv[0][0]) if kv[0][0] in order else 99)):
        if cpus != full or "count-only" not in rows:
            continue
        recs = [r for rs in rows.values() for r in rs]
        O, weight, _ = oracle_of(a.root, w, rows, recs)
        hu = hot_of(a.root, rows["count-only"][0])
        cells = []
        for n in GRID:
            s = scores(picks_at(hu, n), O, weight)
            cells.append(f"{s['picks']} / {fmt(s['precision'], 2)} / {fmt(s['recall'], 2)} / {fmt(s['recall_weight'], 2)}")
        print(f"| {w} (picks / precision / recall / weighted recall) | " + " | ".join(cells) + " |")

    print("\n## Detection lag (seconds; median over the passes of each quantile)\n")
    print("| workload | row | verdict lag p50 | p90 | max | tier-1 lag p50 | p90 | max | publish latency p50 | units before main | last publish s |\n|---|---|---|---|---|---|---|---|---|---|---|")
    for (w, cpus), rows in sorted(g.items(), key=lambda kv: (order.index(kv[0][0]) if kv[0][0] in order else 99)):
        if cpus != full or w == "W4":
            continue
        for row in ("sample", "count", "count-eq", "count-loops"):
            rs = [r for r in rows.get(row, []) if r.get("verdict_lag_s")]
            if rs:
                q = lambda key, p: fmt(med([r[key][p] for r in rs]), 3)
                print(f"| {w} | {row} | {q('verdict_lag_s', 'p50')} | {q('verdict_lag_s', 'p90')} | {q('verdict_lag_s', 'max')} | "
                      f"{q('tier1_lag_s', 'p50')} | {q('tier1_lag_s', 'p90')} | {q('tier1_lag_s', 'max')} | {q('publish_latency_s', 'p50')} | "
                      f"{fmt(med([r.get('units_before_main') for r in rs]))} | {fmt(med([r.get('last_publish_s') for r in rs]))} |")

    print("\n## Code size (objects.csv of pass 1: objects, code bytes, data bytes by kind)\n")
    print("| workload | row | " + "kinds |\n|---|---|---|")
    for (w, cpus), rows in sorted(g.items(), key=lambda kv: (order.index(kv[0][0]) if kv[0][0] in order else 99)):
        if cpus != full or w == "W4":
            continue
        for row, rs in rows.items():
            ob = rs[0].get("objects")
            if ob:
                print(f"| {w} | {row} | " + "; ".join(f"{k}: {v['n']} objects, {v['code']} code, {v['data']} data" for k, v in sorted(ob.items())) + " |")

    print("\n## Other rows (single runs: sweep, calibration, controls; not decision-grade)\n")
    print("| workload | row | label | cpus | figure | wall s | user+sys s | peak RSS MiB | picked | tiered | tier lowering s | first publish s | load | setting |\n|---|---|---|---|---|---|---|---|---|---|---|---|---|---|")
    for r in other:
        print(f"| {r['workload']} | {r['row']} | {r['label']} | {r.get('cpus')} | {fmt(r.get('figure'))} | {fmt(r.get('wall_s'))} | {fmt(r.get('cpu_s'))} | "
              f"{fmt((r.get('max_rss_kb') or 0) / 1024, 0)} | {fmt(r.get('units_picked'))} | {fmt(r.get('units_tiered'))} | {fmt(r.get('tier_lower_s'))} | "
              f"{fmt(r.get('first_publish_s'))} | {fmt(r['load_1m'])} | {' '.join(f'{k}={v}' for k, v in r.get('env', {}).items())} |")

    # do the picks of a deterministic program repeat between runs (W5, labels rep*)
    reps = {}
    for r in other:
        if r["label"].startswith("rep"):
            hu = hot_of(a.root, r)
            reps.setdefault(r["row"], []).append(frozenset(u for u, x in hu.items() if x["over_s"] is not None))
    if reps:
        print("\n## Do the picks repeat between runs (W5)\n")
        for row, sets in reps.items():
            print(f"- {row}: {len(sets)} runs, pick counts {[len(x) for x in sets]}, in every run {len(frozenset.intersection(*sets))}, "
                  f"in any run {len(frozenset.union(*sets))}, identical sets: {'yes' if len(set(sets)) == 1 else 'no'}")


# ---- the either-detector follow-up: every arm against `sample` ---------------------------------

ARMS = ["sample", "count", "count-loops", "both", "both-loops"]
ARM_ORDER = ["off-O0", "off-O2"] + ARMS + ["sample-only", "count-only", "count-loops-only", "both-only", "both-loops-only"]
WORKLOAD_NAME = {"W1": "optimized self-compile", "W2": "dev self-compile", "W3": "Hello build",
                 "W4": "Bench jit-core", "W5": "json-long", "W6a": "LongCalls", "W6b": "ShortCalls",
                 "W6c": "list-fold", "W6d": "kernel-callbacks"}


def cmd_arms(a):
    g, other = grouped(a.root)
    order = ["W1", "W2", "W3", "W4", "W5", "W6a", "W6b", "W6c", "W6d"]
    full = os.cpu_count()
    fig = lambda rs: [r["figure"] for r in rs if r.get("figure") is not None]
    words = {arm: {} for arm in ARMS}
    for w in order:
        rows = g.get((w, full))
        if not rows:
            continue
        unit = next(iter(rows.values()))[0].get("figure_unit")
        print(f"## {w} {WORKLOAD_NAME.get(w, '')} ({unit}; {max(len(v) for v in rows.values())} passes)\n")
        w4 = w == "W4"
        print("| arm | runs | median | spread | against | d | n | reading | " + ("whole list ms | tuning half ms | " if w4 else "")
              + "wall s | user+sys s | peak RSS MiB | picked | by sample / by count | tiered | tier lowering s | first publication s | loads |")
        print("|---|---|---|---|---|---|---|---|" + ("---|---|" if w4 else "") + "---|---|---|---|---|---|---|---|---|")
        for row in [r for r in ARM_ORDER if r in rows] + [r for r in rows if r not in ARM_ORDER]:
            rs = rows[row]
            f = fig(rs)
            base = "off-O0" if row.endswith("-only") else "sample" if row in ARMS and row != "sample" else None
            if base and base in rows:
                d, n, word = reading(f, fig(rows[base]))
                if min(len(f), len(fig(rows[base]))) < 3:   # the rule reads only 3 passes or more
                    word = "not read (under 3 passes)"
                cmp_cells = f"{base} | {pct(d)} | {100 * n:.1f} % | {word}"
                if row in ARMS:
                    words[row][w] = word
            else:
                cmp_cells = "- | - | - | -"
            rss = med([r.get("peak_mib_geomean") for r in rs]) if w4 else med([r.get("max_rss_kb") for r in rs]) / 1024
            bys = med([r.get("picked_by_sample") for r in rs])
            print(f"| {row} | {', '.join(fmt(x) for x in f)} | {fmt(med(f))} | {100 * spread(f):.1f} % | {cmp_cells} | "
                  + (f"{fmt(med([r.get('geomean_all') for r in rs]))} | {fmt(med([r.get('geomean_T') for r in rs]))} | " if w4 else "")
                  + f"{fmt(med([r.get('wall_s') for r in rs]))} | {fmt(med([r.get('cpu_s') for r in rs]))} | {fmt(rss, 0 if not w4 else 1)} | "
                  f"{fmt(med([r.get('units_picked') for r in rs]))} | "
                  + (f"{fmt(bys)} / {fmt(med([r.get('picked_by_count') for r in rs]))}" if bys is not None else "-")
                  + f" | {fmt(med([r.get('units_tiered') for r in rs]))} | {fmt(med([r.get('tier_lower_s') for r in rs]))} | "
                  f"{fmt(med([r.get('first_publish_s') for r in rs]))} | {', '.join(fmt(r['load_1m']) for r in rs)} |")
        if w4:
            print("\nThe figure is the geomean of the held-out half; W4's peak RSS is the geomean over the 26 workloads; "
                  "picked, tiered and tier lowering are sums over the 26 workloads of the per-workload medians; "
                  "first publication is the median over the workloads that tiered.")
            for label, key in (("whole list", "geomean_all"), ("tuning half", "geomean_T")):
                cells = []
                for arm in ARMS[1:]:
                    if arm in rows and "sample" in rows:
                        d, n, word = reading([r[key] for r in rows[arm]], [r[key] for r in rows["sample"]])
                        if min(len(rows[arm]), len(rows["sample"])) < 3:
                            cells.append(f"{arm} {pct(d)} (not read)")
                        else:
                            cells.append(f"{arm} {pct(d)} (n {100 * n:.1f} %: {word})")
                print(f"\n{label} against sample: " + "; ".join(cells))
            # per workload: each arm's median against sample's
            if "sample" in rows:
                names = sorted(rows["sample"][0].get("medians", {}))
                print("\n| jit-core workload | " + " | ".join(arm for arm in ARMS if arm in rows) + " |\n|---|" + "---|" * len([x for x in ARMS if x in rows]))
                for nme in names:
                    print(f"| {nme} | " + " | ".join(fmt(med([r['medians'][nme] for r in rows[arm] if r.get('medians')])) for arm in ARMS if arm in rows) + " |")
        print()
    print("## The rule's word for each arm against sample\n")
    print("The 6.5 rule over the optimized-mode workloads taken here with at least 3 passes (W5 json-long was not retaken; "
          "a workload that is not read counts as neither better nor worse): better if better on W1 or W3 and worse on none; worse if worse on any "
          "and better on none; mixed if both; else no different.\n")
    print("| arm | W1 | W2 (not in the rule) | W3 | W4 held-out | W6a | W6b | word |\n|---|---|---|---|---|---|---|---|")
    for arm in ARMS[1:]:
        rd = words[arm]
        print(f"| {arm} | " + " | ".join(rd.get(w, "-") for w in ("W1", "W2", "W3", "W4", "W6a", "W6b")) + f" | **{the_word(rd)}** |")

    print("\n## Wrong picks and misses against step 00's hot lists (W1, W2)\n")
    print("| workload | arm | pass | picks | oracle | hits | precision | recall | recall by hot time | wasted tier work | "
          "picks by sample: n, precision | picks by count: n, precision | hot-list units only this source found |\n"
          "|---|---|---|---|---|---|---|---|---|---|---|---|---|")
    for w in ("W1", "W2"):
        rows = g.get((w, full))
        if not rows:
            continue
        recs = [r for rs in rows.values() for r in rs]
        O, weight, label = oracle_of(a.root, w, rows, recs)
        if label != "step 00 hot list":
            print(f"| {w} | - | - | not evaluated ({label}) |")
            continue
        for arm in ARMS:
            for r in rows.get(arm, []):
                hu = hot_of(a.root, r)
                P = {u for u, x in hu.items() if x["over_s"] is not None}
                s = scores(P, O, weight, tier_work(a.root, r))
                split = "- | - | -"
                if any(x.get("by") for x in hu.values()):
                    ps = {u for u in P if hu[u]["by"] == "sample"}
                    pc = {u for u in P if hu[u]["by"] == "count"}
                    prec = lambda q: fmt(len(q & O) / len(q), 3) if q else "-"
                    # of the hot-list hits: those whose sampled CPU alone never reached theta, and
                    # those whose count alone never reached the threshold, in this run
                    hot_ns = float(dict(w_.split("=", 1) for w_ in open(os.path.join(row_dir(a.root, r), "u.hot.csv")).readline().split() if "=" in w_).get("theta_ms", 10)) / 1e3
                    n_calls = int(r.get("env", {}).get("ECO_RUN_TIER_TEST_HOT_CALLS", json.load(open(os.path.join(a.root, "workloads.json"))).get("N_cal", 0)))
                    only_s = len([u for u in ps & O if hu[u]["calls"] < n_calls])
                    only_c = len([u for u in pc & O if hu[u]["cpu_s"] < hot_ns])
                    split = f"{len(ps)}, {prec(ps)} | {len(pc)}, {prec(pc)} | sample {only_s}, count {only_c}"
                print(f"| {w} | {arm} | {r['label']} | {s['picks']} | {s['oracle']} | {s['hits']} | {fmt(s['precision'], 3)} | "
                      f"{fmt(s['recall'], 3)} | {fmt(s['recall_weight'], 3)} | {fmt(s.get('wasted_tier'), 3)} | {split} |")

    print("\n## Detection lag (seconds from a unit's first call; median over the passes of each quantile)\n")
    print("| workload | arm | verdict lag p50 | p90 | tier-1 lag p50 | p90 | first publication s | last publication s |\n|---|---|---|---|---|---|---|---|")
    for w in order:
        rows = g.get((w, full))
        if not rows or w == "W4":
            continue
        for arm in ARMS:
            rs = [r for r in rows.get(arm, []) if r.get("verdict_lag_s")]
            if rs:
                q = lambda key, p: fmt(med([r[key][p] for r in rs]), 3)
                print(f"| {w} | {arm} | {q('verdict_lag_s', 'p50')} | {q('verdict_lag_s', 'p90')} | {q('tier1_lag_s', 'p50')} | "
                      f"{q('tier1_lag_s', 'p90')} | {fmt(med([r.get('first_publish_s') for r in rs]))} | {fmt(med([r.get('last_publish_s') for r in rs]))} |")

    if other:
        print("\n## Single runs (the sweep; not decision-grade)\n")
        print("| workload | row | label | figure | wall s | user+sys s | peak RSS MiB | picked | by sample / by count | tiered | tier lowering s | first publication s | load | setting |\n|---|---|---|---|---|---|---|---|---|---|---|---|---|---|")
        for r in other:
            bys = r.get("picked_by_sample")
            print(f"| {r['workload']} | {r['row']} | {r['label']} | {fmt(r.get('figure'))} | {fmt(r.get('wall_s'))} | {fmt(r.get('cpu_s'))} | "
                  f"{fmt((r.get('max_rss_kb') or 0) / 1024, 0)} | {fmt(r.get('units_picked'))} | "
                  + (f"{bys} / {r.get('picked_by_count')}" if bys is not None else "-")
                  + f" | {fmt(r.get('units_tiered'))} | {fmt(r.get('tier_lower_s'))} | {fmt(r.get('first_publish_s'))} | {fmt(r['load_1m'])} | "
                  f"{' '.join(f'{k}={v}' for k, v in r.get('env', {}).items())} |")


def cmd_csv(a):
    """The rows as lines of runs.csv (no header), the label prefixed."""
    for r in rows_of(a.root):
        cells = [r.get("time_utc"), r["workload"], r["row"], a.label_prefix + r["label"], r.get("cpus"), r.get("load_1m"),
                 r.get("figure"), r.get("figure_unit"), r.get("wall_s"), r.get("user_s"), r.get("sys_s"), r.get("max_rss_kb"),
                 r.get("units_picked"), r.get("units_tiered"), r.get("tier_lower_s"), r.get("tier_facts_s"),
                 r.get("first_publish_s"), r.get("plan_hash"), (r.get("binary_sha256") or "")[:16], r.get("ok"),
                 r.get("geomean_T"), r.get("geomean_H"), r.get("geomean_all"),
                 " ".join(f"{k}={v}" for k, v in r.get("env", {}).items())]
        print(",".join("" if c is None else str(c) for c in cells))


def selftest():
    bad = []

    def check(what, got, want):
        if got != want:
            bad.append(f"{what}: got {got!r}, want {want!r}")
    with tempfile.TemporaryDirectory() as d:
        p = os.path.join(d, "s.hot.csv")
        open(p, "w").write("# eco-run hot samples v1 period_ns=1000000 samples=9 theta_ms=10\n"
                           "unit,samples,cpu_s,state,over_s\n1,5,0.020000,hot,0.500000\n2,2,0.008000,cold,\n"
                           "3,2,0.050000,ineligible,\n")
        head, su = read_hot(p)
        check("header", head["theta_ms"], "10")
        check("sampler set", sampler_set(su), {1})
        check("over", su[1]["over_s"], 0.5)
        q = os.path.join(d, "c.hot.csv")
        open(q, "w").write("# eco-run hot samples v1 samples=0 detect=count hot_calls=100 counted=3 scans=2\n"
                           "unit,samples,cpu_s,state,over_s,calls\n1,0,0.000000,cold,,40\n2,0,0.000000,hot,0.1,400\n"
                           "4,0,0.000000,cold,,100\n")
        _, cu = read_hot(q)
        check("picks at 100", picks_at(cu, 100), {2, 4})
        check("picks at 50", picks_at(cu, 50), {2, 4})
        check("picks at 800", picks_at(cu, 800), set())
        n, table = calibrate_n([(su, cu)])
        # one sampled unit; C(N) is 2 up to 100, 1 at 200 and 400, 0 from 800: the tie takes 400
        check("N_cal", n, 400)
        check("table 50", table[50], (2, 1))
    s = scores({1, 2, 3}, {2, 3, 4, 5}, {2: 1.0, 3: 3.0, 4: 4.0, 5: 2.0}, {1: 0.5, 2: 1.0, 3: 0.5})
    check("precision", round(s["precision"], 4), 0.6667)
    check("recall", s["recall"], 0.5)
    check("weighted recall", s["recall_weight"], 0.4)
    check("wasted", s["wasted_tier"], 0.25)
    check("empty picks", scores(set(), {1}, {1: 1.0})["precision"], None)
    check("spread", round(spread([100, 102, 104]), 4), 0.0392)
    check("noise floor", noise([100, 100.2], [50, 50]), 0.01)
    d_, n_, word = reading([90, 91, 92], [100, 101, 102])
    check("reading better", word, "better")
    check("reading d", round(d_, 4), -0.099)
    check("reading inside n", reading([100, 110, 90], [100, 101, 99])[2], "no different")
    check("reading worse", reading([110, 111, 112], [100, 101, 102])[2], "worse")
    check("word better", the_word(dict(W1="better", W3="no different", W4="no different", W5="no different")), "better")
    check("word worse", the_word(dict(W1="no different", W3="no different", W4="worse", W5="no different")), "worse")
    check("word mixed", the_word(dict(W1="better", W3="no different", W4="worse", W5="no different")), "mixed")
    check("word W4 better only", the_word(dict(W1="no different", W3="no different", W4="better", W5="no different")), "no different")
    check("word none", the_word({}), "no different")
    for b in bad:
        print("FAIL", b)
    print("ALL OK" if not bad else f"{len(bad)} FAILED")
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=DEFAULT_ROOT)
    sub = ap.add_subparsers(dest="what", required=True)
    c = sub.add_parser("calibrate"); c.add_argument("--write", action="store_true")
    q = sub.add_parser("neq"); q.add_argument("--write", action="store_true")
    sub.add_parser("tables")
    sub.add_parser("arms")
    cs = sub.add_parser("csv"); cs.add_argument("--label-prefix", default="")
    sub.add_parser("selftest")
    a = ap.parse_args()
    if a.what == "selftest":
        sys.exit(selftest())
    if a.what == "calibrate":
        cmd_calibrate(a)
    if a.what == "tables":
        cmd_tables(a)
    if a.what == "arms":
        cmd_arms(a)
    if a.what == "csv":
        cmd_csv(a)
    if a.what == "neq":
        cmd_neq(a)


if __name__ == "__main__":
    main()
