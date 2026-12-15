#!/usr/bin/env python3
"""ab.py OUT rounds wl1,wl2 tag=classpath[@opt1@opt2] ... : JVM steady (WARM:RUNS, default 20:15) per workload,
variants alternating, `rounds` rounds; one process per (round, variant, workload). Records load and foreign
load (CPU outside the child, cores) per process. Caller holds the heavy lock."""
import json, subprocess, sys, statistics, os, time
J = "/work/build/toolchain/jdk/bin/java"
sizes = {w["name"]: w["size"] for w in json.load(open("/work/design_docs/jvm-backend/benchmarks-native-vs-jvm/phase6-final/results.json"))["workloads"]}
out, rounds, wls = sys.argv[1], int(sys.argv[2]), sys.argv[3].split(",")
vs = []
for a in sys.argv[4:]:
    tag, rest = a.split("=", 1)
    parts = rest.split("@")
    vs.append((tag, parts[0], parts[1:]))
def cpu_total():
    f = open("/proc/stat").readline().split()
    return sum(int(x) for x in f[1:8]) - int(f[4]) - int(f[5])
res = {}
for r in range(rounds):
    for w in wls:
        for tag, cp, opts in vs:
            c0 = cpu_total(); t0 = time.time()
            p = subprocess.run([J, "--enable-native-access=ALL-UNNAMED", *opts, "-cp", cp, "eco.program.Main", "--json",
                                "--warmup", os.environ.get("WARM", "20"), "--runs", os.environ.get("RUNS", "15"), f"{w}={sizes[w]}"],
                               capture_output=True, text=True, timeout=900)
            # child CPU from rusage
            wall = time.time() - t0
            c1 = cpu_total()
            ru = os.times()
            t = p.stdout
            try:
                d = json.loads(t[t.index("{"):t.rindex("}") + 1])["workloads"][0]
            except Exception:
                print("FAIL", tag, w, p.stdout[-500:], p.stderr[-2000:], flush=True); raise
            res.setdefault(w, {}).setdefault(tag, []).append(d["medianMs"])
            res.setdefault("_min", {}).setdefault(w, {}).setdefault(tag, []).append(d.get("minMs", d.get("fastestMs")))
            print(f"r{r} {w} {tag} med {d['medianMs']} ok={d['ok']} load={open('/proc/loadavg').read().split()[0]}", flush=True)
json.dump(res, open(out + ".json", "w"), indent=1)
for w in wls:
    print(w, "  ".join(f"{t}: {sorted(v)} med {statistics.median(v)}" for t, v in res[w].items()))
