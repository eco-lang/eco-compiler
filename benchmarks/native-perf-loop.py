#!/usr/bin/env python3
"""Helpers for benchmarks/native-perf-loop.sh.

  native-perf-loop.py sizes <list-output>        `name nativeSize` per workload
  native-perf-loop.py summarize <targets-dir>    one TSV row per target workload
  native-perf-loop.py compare <ref-dir> <dir>    suite medians and target means, ref vs new
"""
import json
import math
import os
import re
import sys

SUITE_BAND = 8.0     # % per workload, the suite history's noise band (warm-up 1, runs 5)
TARGET_BAND = 5.0    # % for the target set (warm-up 5, runs 25, means)

GC_FIELDS = {
    "minors": r"Minor GC cycles:\s+(\d+)",
    "minor_ms": r"Minor GC Timing:\s*\n\s*Total time:\s+([\d.]+) (ms|s|us|ns)",
    "majors": r"Major GC cycles:\s+(\d+)",
    "marks": r"Mark-sweeps completed:\s+(\d+)",
    "alloc_mb": r"Bytes allocated:\s+([\d.]+) MB",
    "oldgen_peak_mb": r"Old-gen in-use peak:\s+([\d.]+) MB",
}
COLS = ["workload", "ok", "median", "mean", "fastest", "minors", "minor_ms", "majors", "marks",
        "alloc_mb", "oldgen_peak_mb", "rss_mib", "cpu_s", "times"]


def parse_out(path):
    text = open(path, errors="replace").read()
    lines = text.split("\n")
    try:
        start = lines.index("{")
        end = lines.index("}", start)
        doc = json.loads("\n".join(lines[start:end + 1]))
        w = doc["workloads"][0]
    except (ValueError, KeyError, IndexError, json.JSONDecodeError):
        return None
    row = {"ok": w.get("ok"), "median": w.get("medianMs"), "mean": w.get("meanMs"),
           "fastest": w.get("fastestMs"), "times": " ".join(map(str, w.get("timesMs", [])))}
    for k, rx in GC_FIELDS.items():
        m = re.search(rx, text)
        if not m:
            row[k] = ""
            continue
        v = float(m.group(1))
        if k == "minor_ms":
            v *= {"ms": 1, "s": 1000, "us": 0.001, "ns": 1e-6}[m.group(2)]
            v = round(v, 1)
        row[k] = int(v) if k in ("minors", "majors", "marks") else v
    return row


def summarize(d):
    print("\t".join(COLS))
    for f in sorted(os.listdir(d)):
        if not f.endswith(".out"):
            continue
        name = f[:-4].replace("@", "=")
        row = parse_out(os.path.join(d, f)) or {"ok": "NO-RESULT"}
        tf = os.path.join(d, f[:-4] + ".time")
        if os.path.exists(tf):
            parts = open(tf).read().split()
            try:
                el, us, sy, rss = (float(x) for x in parts[-4:])
                row["rss_mib"] = round(rss / 1024, 1)
                row["cpu_s"] = round(us + sy, 2)
            except ValueError:
                pass
        row["workload"] = name
        if isinstance(row.get("mean"), float):
            row["mean"] = round(row["mean"], 2)
        print("\t".join(str(row.get(c, "")) for c in COLS))


def read_tsv(path):
    if not os.path.exists(path):
        return {}
    lines = open(path).read().strip().split("\n")
    head = lines[0].split("\t")
    out = {}
    for ln in lines[1:]:
        r = dict(zip(head, ln.split("\t")))
        out[r["workload"]] = r
    return out


def num(x):
    try:
        return float(x)
    except (TypeError, ValueError):
        return None


def pct(a, b):
    if a is None or b is None or a == 0:
        return None
    return (b - a) / a * 100


def compare(ref, new):
    # --- target set: means
    rt, nt = read_tsv(os.path.join(ref, "targets.tsv")), read_tsv(os.path.join(new, "targets.tsv"))
    if rt and nt:
        print(f"TARGET SET (means; band ±{TARGET_BAND:.0f} %)  {os.path.basename(ref)} -> {os.path.basename(new)}")
        print(f"{'workload':34}{'mean ref':>10}{'mean new':>10}{'Δ%':>8}{'med ref':>9}{'med new':>9}"
              f"{'minors':>9}{'rss MiB':>16}  flag")
        for name in nt:
            a, b = rt.get(name, {}), nt[name]
            ma, mb = num(a.get("mean")), num(b.get("mean"))
            d = pct(ma, mb)
            flag = ""
            if b.get("ok") != "True":
                flag = "FAILED"
            elif d is not None and d <= -TARGET_BAND:
                flag = "better"
            elif d is not None and d >= TARGET_BAND:
                flag = "WORSE"
            mins = f"{a.get('minors', '')}->{b.get('minors', '')}"
            rss = f"{a.get('rss_mib', '')}->{b.get('rss_mib', '')}"
            ds = "" if d is None else f"{d:+.1f}"
            print(f"{name:34}{a.get('mean', ''):>10}{b.get('mean', ''):>10}{ds:>8}{a.get('median', ''):>9}"
                  f"{b.get('median', ''):>9}{mins:>9}{rss:>16}  {flag}")
        print()
    # --- suite: medians
    rs, ns = os.path.join(ref, "suite.json"), os.path.join(new, "suite.json")
    if os.path.exists(rs) and os.path.exists(ns):
        ra = {w["name"]: w for w in json.load(open(rs))["workloads"]}
        na = {w["name"]: w for w in json.load(open(ns))["workloads"]}
        better, worse, failed, logs = [], [], [], []
        for name, w in na.items():
            if not w["ok"]:
                failed.append(name)
            a = ra.get(name)
            if not a or not a.get("ecoNative") or not w.get("ecoNative"):
                continue
            d = pct(a["ecoNative"], w["ecoNative"])
            logs.append(math.log(w["ecoNative"] / a["ecoNative"]))
            if d <= -SUITE_BAND:
                better.append((name, a["ecoNative"], w["ecoNative"], d))
            elif d >= SUITE_BAND:
                worse.append((name, a["ecoNative"], w["ecoNative"], d))
        gm = (math.exp(sum(logs) / len(logs)) - 1) * 100 if logs else 0
        print(f"SUITE (medians; band ±{SUITE_BAND:.0f} %): {len(na)} workloads, geometric mean {gm:+.2f} %, "
              f"{len(better)} better, {len(worse)} worse, {len(failed)} failed")
        for title, lst in (("better", better), ("WORSE", worse)):
            for name, a, b, d in sorted(lst, key=lambda x: x[3]):
                print(f"  {title:7}{name:34}{a:>9}{b:>9}{d:>+8.1f}")
        for name in failed:
            print(f"  FAILED {name}")


def sizes(path):
    """Prints `name nativeSize` for each workload of `bench --list --json` output (GC banner after it)."""
    lines = open(path, errors="replace").read().split("\n")
    start = lines.index("{")
    end = len(lines) - 1 - lines[::-1].index("}")
    for w in json.loads("\n".join(lines[start:end + 1]))["workloads"]:
        print(w["name"], w["nativeSize"])


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == "sizes":
        sizes(sys.argv[2])
    elif len(sys.argv) >= 3 and sys.argv[1] == "summarize":
        summarize(sys.argv[2])
    elif len(sys.argv) >= 4 and sys.argv[1] == "compare":
        compare(sys.argv[2], sys.argv[3])
    else:
        print(__doc__)
        sys.exit(2)


if __name__ == "__main__":
    main()
