#!/usr/bin/env python3
"""eco-run-tiering-hotcheck.py: how well a run's hot.csv (eco-run's own sampler, SYS_014) agrees
with a perf attribution of the same run (plans/eco-run-tiering-05-hot-sampler.md, M3).

  eco-run-tiering-hotcheck.py --hot <prefix>.hot.csv --perf <tag>.samples.csv.gz
                              [--other <tag>.samples.csv.gz] [--min-perf-s 0.05] [--json <out>]
  eco-run-tiering-hotcheck.py --selftest

--perf is what `eco-run-r14.py`'s reduce_perf writes: `t_s,unit,d_s`, one line per perf sample of
the mutator after main, attributed by its IP (unit >= 0, or negative for host and engine).
--other is such a file of another run of the same program (reported, never judged).

It prints, and with --json writes:
  - the sampler's effective period: weight x period / samples (a signal stands for 1 + overrun
    periods; the kernel sends at most one per scheduler tick);
  - Spearman's rho between perf's seconds and hot.csv's cpu_s over the units with at least
    --min-perf-s of perf time (a unit without a hot.csv row counts 0);
  - the two totals over all units and their ratio;
  - recall: of the units with at least 2 x theta + 4 x effective period of perf time, how many
    hot.csv calls over (a row with an `over_s`: `state` is the unit's tier state at exit), and each miss;
  - what ideal sampling would miss: for every unit above the margin, the chance that a sampler
    taking one sample per effective period at times independent of the program sees fewer than
    theta's worth of samples (a Poisson count with mean perf_s / effective period), summed. Misses
    near this number are the sampler's resolution, not a fault in it.
Exit status 0 always for a comparison (the criteria are the caller's); 1 for the self-test's
first failure or unreadable input.
"""
import argparse
import csv
import gzip
import json
import math
import sys


def open_text(path):
    return gzip.open(path, "rt", newline="") if path.endswith(".gz") else open(path, newline="")


def read_hot(path):
    """(first-line pairs, {unit: (samples, cpu_s, state, over_s or None)})."""
    with open_text(path) as f:
        first = f.readline().split()
        if first[:5] != ["#", "eco-run", "hot", "samples", "v1"]:
            raise ValueError(f"{path}: not a hot.csv v1 first line")
        pairs = dict(w.split("=", 1) for w in first[5:] if "=" in w)
        rows = {}
        for r in csv.DictReader(f):
            rows[int(r["unit"])] = (int(r["samples"]) if r.get("samples") else 0,
                                    float(r["cpu_s"]) if r.get("cpu_s") else 0.0, r["state"],
                                    float(r["over_s"]) if r.get("over_s") else None)
    return pairs, rows


def read_perf(path):
    """{unit: seconds} over the samples attributed to a unit, and the seconds of the others."""
    units, other = {}, 0.0
    with open_text(path) as f:
        for r in csv.DictReader(f):
            u, d = int(r["unit"]), float(r["d_s"])
            if u >= 0:
                units[u] = units.get(u, 0.0) + d
            else:
                other += d
    return units, other


def ranks(xs):
    """Average ranks (1-based), ties sharing the mean of their positions."""
    order = sorted(range(len(xs)), key=lambda i: xs[i])
    out = [0.0] * len(xs)
    i = 0
    while i < len(order):
        j = i
        while j + 1 < len(order) and xs[order[j + 1]] == xs[order[i]]:
            j += 1
        for k in range(i, j + 1):
            out[order[k]] = (i + j) / 2.0 + 1.0
        i = j + 1
    return out


def spearman(xs, ys):
    """Spearman's rho with ties (Pearson's r of the average ranks); None for fewer than 2 points or
    a constant side."""
    n = len(xs)
    if n < 2:
        return None
    rx, ry = ranks(xs), ranks(ys)
    mx, my = sum(rx) / n, sum(ry) / n
    sxy = sum((a - mx) * (b - my) for a, b in zip(rx, ry))
    sxx = sum((a - mx) ** 2 for a in rx)
    syy = sum((b - my) ** 2 for b in ry)
    if sxx == 0 or syy == 0:
        return None
    return sxy / math.sqrt(sxx * syy)


def poisson_cdf(k, mean):
    """P(X <= k) for a Poisson count with `mean`."""
    if k < 0:
        return 0.0
    term = math.exp(-mean)
    total = term
    for i in range(1, k + 1):
        term *= mean / i
        total += term
    return min(1.0, total)


def compare(pairs, hot, perf, min_perf_s):
    period_s = int(pairs["period_ns"]) / 1e9
    samples, weight = int(pairs["samples"]), int(pairs["weight"])
    theta_s = float(pairs["theta_ms"]) / 1e3
    effective_s = weight * period_s / samples if samples else float("nan")
    res = {"period_s": period_s, "samples": samples, "weight": weight, "theta_s": theta_s,
           "effective_period_s": effective_s,
           "dropped": int(pairs.get("dropped", 0)), "stray": int(pairs.get("stray", 0)),
           "overlaps": int(pairs.get("overlaps", 0)), "log_full": int(pairs.get("log_full", 0)),
           "host_s": float(pairs.get("host_s", 0)), "engine_s": float(pairs.get("engine_s", 0))}

    big = sorted(u for u, s in perf.items() if s >= min_perf_s)
    res["units_ranked"] = len(big)
    res["rho"] = spearman([perf[u] for u in big], [hot.get(u, (0, 0.0, "", None))[1] for u in big])

    res["hot_unit_s"] = sum(r[1] for r in hot.values())
    res["perf_unit_s"] = sum(perf.values())
    res["total_ratio"] = res["hot_unit_s"] / res["perf_unit_s"] if res["perf_unit_s"] else None

    margin = 2 * theta_s + 4 * effective_s
    res["recall_margin_s"] = margin
    above = sorted(u for u, s in perf.items() if s >= margin)
    misses = [u for u in above if hot.get(u, (0, 0.0, "cold", None))[3] is None]
    res["units_above_margin"] = len(above)
    res["recall"] = (len(above) - len(misses)) / len(above) if above else None
    res["misses"] = [{"unit": u, "perf_s": perf[u], "hot_s": hot.get(u, (0, 0.0, "", None))[1]}
                     for u in misses]
    # A unit is over once its samples' weights reach theta: with one sample per effective period,
    # that is ceil(theta / effective) samples.
    need = max(1, math.ceil(theta_s / effective_s - 1e-9)) if samples else 1
    res["samples_needed"] = need
    res["ideal_expected_misses"] = sum(poisson_cdf(need - 1, perf[u] / effective_s) for u in above) \
        if samples else None

    over = [u for u, r in hot.items() if r[3] is not None]
    res["units_over"] = len(over)
    res["over_below_theta_by_perf"] = sum(1 for u in over if perf.get(u, 0.0) < theta_s)
    res["perf_units_at_theta"] = sum(1 for s in perf.values() if s >= theta_s)
    return res


def show(res, label="same run"):
    print(f"hotcheck ({label}):")
    print(f"  sampler: {res['samples']} signals, weight {res['weight']}, period "
          f"{res['period_s'] * 1e3:g} ms, effective period {res['effective_period_s'] * 1e3:.3f} ms "
          f"(mean weight {res['weight'] / res['samples'] if res['samples'] else float('nan'):.2f}); "
          f"dropped {res['dropped']}, stray {res['stray']}, overlaps {res['overlaps']}, "
          f"log full {res['log_full']}")
    rho = "n/a" if res["rho"] is None else f"{res['rho']:.4f}"
    print(f"  Spearman rho over {res['units_ranked']} units: {rho}")
    ratio = "n/a" if res["total_ratio"] is None else f"{res['total_ratio']:.4f}"
    print(f"  unit time: hot.csv {res['hot_unit_s']:.3f} s, perf {res['perf_unit_s']:.3f} s, ratio {ratio}; "
          f"hot.csv host {res['host_s']:.3f} s, engine {res['engine_s']:.3f} s")
    rec = "n/a" if res["recall"] is None else f"{res['recall']:.4f}"
    print(f"  recall above {res['recall_margin_s'] * 1e3:.1f} ms of perf time: {rec} "
          f"({res['units_above_margin'] - len(res['misses'])} of {res['units_above_margin']} over); "
          f"ideal sampling would miss {res['ideal_expected_misses']:.2f} "
          f"(needs {res['samples_needed']} samples per unit)"
          if res["ideal_expected_misses"] is not None else f"  recall: {rec}")
    for m in res["misses"]:
        print(f"    miss: unit {m['unit']} perf {m['perf_s'] * 1e3:.1f} ms, hot.csv {m['hot_s'] * 1e3:.1f} ms")
    print(f"  over: {res['units_over']} units ({res['over_below_theta_by_perf']} of them below theta "
          f"by perf); perf has {res['perf_units_at_theta']} units at theta or above")


def selftest():
    def check(what, actual, expected, tol=1e-9):
        ok = abs(actual - expected) <= tol if isinstance(expected, float) else actual == expected
        if not ok:
            print(f"FAIL {what}: {actual!r}, expected {expected!r}")
            sys.exit(1)

    check("ranks", ranks([10, 30, 20, 30]), [1.0, 3.5, 2.0, 3.5])
    check("rho same order", spearman([1, 2, 3, 4], [10, 20, 30, 40]), 1.0)
    check("rho reversed", spearman([1, 2, 3, 4], [4, 3, 2, 1]), -1.0)
    # One swap of neighbours among four: 1 - 6 * 2 / (4 * 15) = 0.8.
    check("rho one swap", spearman([1, 2, 3, 4], [1, 3, 2, 4]), 0.8)
    check("rho constant", spearman([1, 2, 3], [5, 5, 5]), None)
    check("rho short", spearman([1], [1]), None)
    check("poisson", poisson_cdf(2, 9.0), math.exp(-9.0) * (1 + 9 + 40.5), 1e-12)
    check("poisson none", poisson_cdf(-1, 3.0), 0.0)

    # A synthetic pair. Period 1 ms, 100 signals of weight 4: effective period 4 ms. Theta 10 ms,
    # so the recall margin is 2 x 10 + 4 x 4 = 36 ms and a unit needs 3 samples.
    pairs = {"period_ns": "1000000", "samples": "100", "weight": "400", "dropped": "0",
             "stray": "0", "overlaps": "0", "log_full": "0", "host_s": "0.040000",
             "engine_s": "0.000000", "theta_ms": "10", "tier1_s": "0.000000"}
    hot = {1: (50, 0.200, "over", 0.1), 2: (25, 0.100, "over", 0.2), 3: (10, 0.040, "over", 0.3),
           4: (2, 0.008, "cold", None), 5: (3, 0.012, "over", 0.5)}
    perf = {1: 0.210, 2: 0.090, 3: 0.060, 4: 0.040, 5: 0.004, 6: 0.055, 7: 0.020}
    r = compare(pairs, hot, perf, 0.05)
    check("effective period", r["effective_period_s"], 0.004)
    check("ranked", r["units_ranked"], 4)                      # units 1, 2, 3, 6
    # perf 0.210 0.090 0.060 0.055 against hot 0.200 0.100 0.040 0 (unit 6 has no row): same order.
    check("rho", r["rho"], 1.0)
    check("hot total", r["hot_unit_s"], 0.360)
    check("perf total", r["perf_unit_s"], 0.479)
    check("ratio", r["total_ratio"], 0.360 / 0.479)
    check("margin", r["recall_margin_s"], 0.036)
    check("above", r["units_above_margin"], 5)                 # 1, 2, 3, 4, 6
    check("misses", [m["unit"] for m in r["misses"]], [4, 6])  # cold, and no row at all
    check("recall", r["recall"], 0.6)
    check("needed", r["samples_needed"], 3)
    check("ideal", r["ideal_expected_misses"],
          sum(poisson_cdf(2, perf[u] / 0.004) for u in (1, 2, 3, 4, 6)), 1e-12)
    check("over", r["units_over"], 4)
    check("over below theta", r["over_below_theta_by_perf"], 1)   # unit 5
    check("perf at theta", r["perf_units_at_theta"], 6)
    # Nothing above the margin: recall is not evaluated, not 1.0.
    r = compare(pairs, hot, {5: 0.004}, 0.05)
    check("recall none", r["recall"], None)
    check("rho none", r["rho"], None)

    # The file readers, on what the engine and reduce_perf write.
    import os
    import tempfile
    with tempfile.TemporaryDirectory() as d:
        h = os.path.join(d, "x.hot.csv")
        open(h, "w").write("# eco-run hot samples v1 period_ns=1000000 samples=3 weight=11 dropped=0 "
                           "stray=0 overlaps=0 log_full=0 host_s=0.001000 engine_s=0.000000 theta_ms=10 tier1_s=0.000000\n"
                           "unit,samples,cpu_s,state,over_s\n7,2,0.008000,cold,\n9,1,0.012000,over,0.250000\n")
        p, rows = read_hot(h)
        check("read pairs", p["weight"], "11")
        check("read rows", rows, {7: (2, 0.008, "cold", None), 9: (1, 0.012, "over", 0.25)})
        s = os.path.join(d, "x.samples.csv.gz")
        with gzip.open(s, "wt") as f:
            f.write("t_s,unit,d_s\n0.1,9,0.001003\n0.2,9,0.001003\n0.3,-1,0.001003\n0.4,7,0.001003\n")
        units, other = read_perf(s)
        check("perf units", sorted(units), [7, 9])
        check("perf unit 9", units[9], 0.002006)
        check("perf other", other, 0.001003)
        open(h, "w").write("# eco-run unit events v1\n")
        try:
            read_hot(h)
        except ValueError:
            pass
        else:
            print("FAIL: another file's first line was accepted")
            sys.exit(1)
    print("ALL OK")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--hot")
    ap.add_argument("--perf")
    ap.add_argument("--other")
    ap.add_argument("--min-perf-s", type=float, default=0.05)
    ap.add_argument("--json")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        selftest()
        return
    if not a.hot or not a.perf:
        ap.error("--hot and --perf are required")
    pairs, hot = read_hot(a.hot)
    perf, _ = read_perf(a.perf)
    out = {"same_run": compare(pairs, hot, perf, a.min_perf_s)}
    show(out["same_run"])
    if a.other:
        other, _ = read_perf(a.other)
        out["other_run"] = compare(pairs, hot, other, a.min_perf_s)
        show(out["other_run"], "another run's perf attribution")
    if a.json:
        with open(a.json, "w") as f:
            json.dump(out, f, indent=1)


if __name__ == "__main__":
    main()
