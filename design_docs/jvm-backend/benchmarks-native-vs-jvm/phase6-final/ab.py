#!/usr/bin/env python3
"""ab.py OUT rounds wl1,wl2 jarTag=jar ... : JVM steady (20:15) per workload, jars alternating, `rounds` rounds;
one process per (round, jar, workload). Prints median per process; writes OUT.json. Caller holds the heavy lock."""
import json, subprocess, sys, statistics, os
J = "/work/build/toolchain/jdk/bin/java"
sizes = {w["name"]: w["size"] for w in json.load(open("/tmp/jvm6/P6-05/full/results.json"))["workloads"]}
out, rounds, wls = sys.argv[1], int(sys.argv[2]), sys.argv[3].split(",")
jars = [a.split("=", 1) for a in sys.argv[4:]]
res = {}
for r in range(rounds):
    for w in wls:
        for tag, jar in jars:
            p = subprocess.run([J, "--enable-native-access=ALL-UNNAMED", "-cp", jar, "eco.program.Main", "--json",
                                "--warmup", os.environ.get("WARM","20"), "--runs", os.environ.get("RUNS","15"), f"{w}={sizes[w]}"], capture_output=True, text=True, timeout=900)
            t = p.stdout; d = json.loads(t[t.index("{"):t.rindex("}") + 1])["workloads"][0]
            res.setdefault(w, {}).setdefault(tag, []).append(d["medianMs"])
            print(f"r{r} {w} {tag} {d['medianMs']} ok={d['ok']} load={open('/proc/loadavg').read().split()[0]}", flush=True)
json.dump(res, open(out + ".json", "w"), indent=1)
for w in wls:
    print(w, "  ".join(f"{t}: {sorted(v)} med {statistics.median(v)}" for t, v in res[w].items()))
