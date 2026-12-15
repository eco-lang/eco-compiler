#!/usr/bin/env python3
"""table.py results.json [other-results.json]: markdown table of a run-rows.sh result (min / median of
the process medians, native and JVM steady). With a second file, adds after/before ratios of the
JVM steady min and median (second over first)."""
import json, sys

def load(p):
    return {w["name"]: w for w in json.load(open(p))["workloads"]}

def f(x):
    return "-" if x is None else (f"{x:.2f}" if x < 10 else f"{x:.1f}")

def r(a, b):
    return "-" if not a or b is None else f"{b / a:.2f}x"

a = load(sys.argv[1])
b = load(sys.argv[2]) if len(sys.argv) > 2 else None
head = "| row | size | native min | native med | jvm min | jvm med | jvm/native (med) | jvm process medians |"
sep = "|---|---:|---:|---:|---:|---:|---:|---|"
if b:
    head += " after jvm min | after jvm med | min after/before | med after/before |"
    sep += "---:|---:|---:|---:|"
print(head); print(sep)
for n, w in a.items():
    meds = " / ".join(f(p.get("medianMs")) if "error" not in p else "ERR" for p in (w.get("ecoJvmSteadyProcesses") or []))
    line = (f"| {n} | {w['size']} | {f(w['ecoNativeMinMs'])} | {f(w['ecoNative'])} | {f(w['ecoJvmSteadyMinMs'])} | "
            f"{f(w['ecoJvmSteady'])} | {r(w['ecoNative'], w['ecoJvmSteady'])} | {meds} |")
    if b:
        x = b.get(n)
        if x:
            line += (f" {f(x['ecoJvmSteadyMinMs'])} | {f(x['ecoJvmSteady'])} | {r(w['ecoJvmSteadyMinMs'], x['ecoJvmSteadyMinMs'])} |"
                     f" {r(w['ecoJvmSteady'], x['ecoJvmSteady'])} |")
        else:
            line += " - | - | - | - |"
    print(line)
