#!/usr/bin/env python3
"""eco-run-cache-measure.py: the eco-run object cache's cold and warm timings
(plans/eco-run-jit-13-warm-start-cache.md, step 9; 01's local-dev/bench-run-history was removed by
the user on 2026-12-17, so this stands in for its start-up sessions).

usage: meas.py <label> <program>:<mlir>:<guest args, space separated>[:<expect stdout substring>] ...

Per program and configuration, 5 timed runs (median reported, all kept in <label>.csv); each run
with --report-lowering and ECO_LOWERING_STATS_CSV, so time to guest main and the cache phases come
from eco-run's own report. Wall time is the process's exit as seen by this script. Configurations:
  before      $ECO_RUN_BEFORE, an eco-run without the cache (only when set)
  nocache     this tree's eco-run with --no-cache
  cold        this tree's eco-run with a fresh, empty cache directory for every run
  warm        this tree's eco-run on a settled cache (filled until a run's report has only
              `linked ... hit` lines, at most 4 untimed fills)
each at speculation default and with --speculate=off (suffix -off). The level comes from the MLIR
name: *-dev.mlir runs -O0, *-opt.mlir -O2. Load: refuses to start above a 1-minute load of 1.5,
records the load before each configuration.
"""
import csv, os, shutil, statistics, subprocess, sys, time
NEW = os.environ.get("ECO_RUN_BIN", "/work/build/runtime/src/codegen/eco-run")
OLD = os.environ.get("ECO_RUN_BEFORE", "")   # an eco-run without the cache; empty: no "before" rows
OUT = os.environ.get("OUT", "/tmp/eco-run-cache-measure")
REPS = int(os.environ.get("REPS", "5"))
env0 = {k: v for k, v in os.environ.items() if not k.startswith("ECO_RUN_")}
env0.setdefault("ECO_HOME", "/tmp/eco-home-work")


def load():
    return float(open("/proc/loadavg").read().split()[0])


def phases(path):
    d = {}
    if os.path.exists(path):
        for row in csv.reader(open(path)):
            if len(row) >= 4 and row[0] == "phase":
                d[row[1]] = float(row[2])
    return d


def run(exe, flags, mlir, guest, tag, extra_env=None):
    st = os.path.join(OUT, tag + ".stats.csv")
    e = dict(env0, ECO_LOWERING_STATS_CSV=st)
    e.update(extra_env or {})
    t = time.monotonic()
    p = subprocess.run([exe, "--report-lowering"] + flags + [mlir, "--"] + guest, env=e, capture_output=True)
    wall = time.monotonic() - t
    open(os.path.join(OUT, tag + ".err"), "wb").write(p.stderr)
    ph = phases(st)
    return dict(rc=p.returncode, wall=wall, out=p.stdout.decode(errors="replace"),
                to_main=ph.get("eco-run: process start to guest main"),
                digest=sum(ph.get(k, 0) for k in ("  cache digest", "  cache digest (data)")),
                lookup=sum(ph.get(k, 0) for k in ("  cache lookup", "  cache lookup (data)")),
                check=sum(ph.get(k, 0) for k in ("  cache check", "  cache check (data)")),
                data=sum(ph.get(k, 0) for k in ("  cache digest (data)", "  cache lookup (data)", "  cache check (data)")),
                store=ph.get("  cache store (background)", 0),
                pauses=ph.get("eco-run: lazy pauses"))


def settle(flags, mlir, guest, cache, tag):
    for k in range(4):
        rep = os.path.join(OUT, f"{tag}.fill{k}.tsv")
        run(NEW, flags + ["--cache-dir=" + cache], mlir, guest, f"{tag}.fill{k}", {"ECO_RUN_CACHE_REPORT": rep})
        linked = [l.split("\t")[5] for l in open(rep) if l.startswith("linked\t")] if os.path.exists(rep) else []
        if linked and all(x == "hit" for x in linked):
            return k + 1
    return -1


def main():
    os.makedirs(OUT, exist_ok=True)
    label = sys.argv[1]
    if load() > 1.5 and not os.environ.get("FORCE"):
        sys.exit(f"load {load()} > 1.5 (FORCE=1 runs anyway: information only)")
    rows = []
    for spec in sys.argv[2:]:
        parts = spec.split(":")
        name, mlir, guest = parts[0], parts[1], parts[2].split()
        lvl = "-O0" if mlir.endswith("-dev.mlir") else "-O2"
        for sp in ("default", "off"):
            sf = [] if sp == "default" else ["--speculate=off"]
            for cfg in (("before",) if OLD else ()) + ("nocache", "cold", "warm"):
                base = f"{label}.{name}{lvl}.{cfg}{'' if sp == 'default' else '-off'}"
                ld = load()
                cache = os.path.join(OUT, base + ".cache")
                fills = None
                if cfg == "warm":
                    shutil.rmtree(cache, ignore_errors=True)
                    fills = settle([lvl] + sf, mlir, guest, cache, base)
                rs = []
                for i in range(REPS):
                    if cfg == "cold":
                        shutil.rmtree(cache, ignore_errors=True)
                    flags = [lvl] + sf + (["--no-cache"] if cfg == "nocache" else
                                          ["--cache-dir=" + cache] if cfg in ("cold", "warm") else [])
                    rs.append(run(OLD if cfg == "before" else NEW, flags, mlir, guest, f"{base}.{i}"))
                entries = sum(1 for d, _, fs in os.walk(cache) for f in fs if f.endswith(".o")) if cfg in ("cold", "warm") else ""
                du = sum(os.lstat(os.path.join(d, f)).st_blocks * 512 for d, _, fs in os.walk(cache) for f in fs) if cfg in ("cold", "warm") else ""
                med = lambda k: statistics.median([r[k] for r in rs if r[k] is not None]) if any(r[k] is not None for r in rs) else None
                row = dict(label=label, program=name, level=lvl, speculate=sp, config=cfg, reps=REPS,
                           rcs=" ".join(str(r["rc"]) for r in rs), wall_s=med("wall"), to_main_s=med("to_main"),
                           digest_ms=1000 * med("digest"), lookup_ms=1000 * med("lookup"), check_ms=1000 * med("check"),
                           data_cache_ms=1000 * med("data"), store_bg_ms=1000 * med("store"), pause_s=med("pauses"),
                           fills=fills, entries=entries, disk_bytes=du, load_1m=ld, llvm_assertions="ON",
                           out_head=rs[0]["out"].split("\n")[0][:40])
                rows.append(row)
                print(" ".join(f"{k}={v:.4f}" if isinstance(v, float) else f"{k}={v}" for k, v in row.items()), flush=True)
                if cfg == "cold":
                    shutil.rmtree(cache, ignore_errors=True)
    with open(os.path.join(OUT, label + ".csv"), "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        w.writeheader()
        w.writerows(rows)


if __name__ == "__main__":
    main()
