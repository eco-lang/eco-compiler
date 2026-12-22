#!/usr/bin/env python3
"""The object-level locality gate (plans/incremental-front-end-03-order-free-output.md, Gates; steps B7, B8).

    check-jit-locality.py --eco-run BIN [--ecoc BIN] --work DIR
                          (--locality-work LW [FIXTURE ...] | --base MLIR --edit NAME=MLIR ...)
                          [--report-only] [--keep-caches] [--show N]

A program and edited versions of it, each a whole-program eco MLIR file. The base runs under
`eco-run --eager --optimize` on an empty object cache (JITC_001); each edited program then runs on a
copy of that warm cache, with ECO_RUN_CACHE_REPORT and ECO_RUN_UNIT_LOG. The script counts the code
units and data slices the edited run lowered afresh (cache misses) and, with --ecoc, says why each
code unit missed. It reads the two programs' LLVM-dialect modules (`ecoc --emit=mlir-llvm`, streamed;
about 2 minutes and 3 GB each for the compiler) function by function:

  new          the unit's head is not a head in the base run (a new function, or one that heads a
               unit of its own now)
  regrouped    the same head, other members (B8's allowed "unit regrouping")
  own          a member's body or attributes changed (the allowed "function's own change")
  callee       no member changed, but a function a member calls directly did, or one a `$cap`
               callee calls (import copies import their callees): an import copy or a
               declaration's attributes (gc-leaf, cap facts) may have changed (allowed)
  str#         a member differs only in counter-numbered string globals `__eco_str_N`,
               `__eco_str_case_<id>_<i>` (the order dependence B7 removes; fails the gate)
  unexplained  none of the above: same members, same bodies, same callees. Module order inside the
               unit, a declaration's type (B8b, B8c), or a fact the script cannot see (solo stamp)
               (fails the gate)

Function texts are compared with module-wide alias numbers (`#alias_scope12`, `#loc3`) written as
`#alias_scopeN`, since each unit prints its own.

--locality-work LW takes the MLIR files a names-locality run left
(design_docs/incremental-builds/experiments/names-locality/locality.py --work LW): LW/base/out/out.mlir
and LW/<fixture>/out/out.mlir for each fixture directory (or those named). The fixtures e1-e6 there are
edits of the compiler's own source, so each run is the compiler under the JIT (about 2 minutes and 4 GB
for the cold base run, less for each warm one).

Exit status 1 when an edited run has str# or unexplained code misses (unless --report-only), or a run
fails. Local only, not part of check or full (CMake target `jit-locality`).
"""

import argparse
import csv
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
from collections import Counter

# A counter-numbered string global (before B7), also inside a slot name `__eco_strlit$__eco_str_N`.
STR_COUNTER = re.compile(r"__eco_str_(?:case_\d+_\d+|\d{1,9})(?![0-9A-Za-z_])")
ALIAS_NUM = re.compile(r"#([A-Za-z_]+?)\d+\b")
CALLEE = re.compile(r"llvm\.call (?:tail |musttail |notail )?@([^\s(]+)\(")


def clean_env():
    env = {k: v for k, v in os.environ.items() if not k.startswith("ECO_") or k == "ECO_HOME"}
    env["ECO_RUN_CACHE_MAX_SIZE"] = "64G"   # run-only: never part of a key
    return env


def run_jit(eco_run, mlir, cache, prefix, log):
    env = clean_env()
    env["ECO_RUN_CACHE_REPORT"] = prefix + ".report"
    env["ECO_RUN_UNIT_LOG"] = prefix
    if os.path.exists(prefix + ".report"):
        os.remove(prefix + ".report")
    t0 = time.time()
    with open(log, "w") as out:
        rc = subprocess.run([eco_run, "--eager", "--optimize", "--cache-dir=" + cache, mlir],
                            stdout=out, stderr=subprocess.STDOUT, env=env).returncode
    return rc, time.time() - t0


def read_report(path):
    events = []
    with open(path) as f:
        for line in f:
            p = line.rstrip("\n").split("\t")
            if len(p) >= 4:
                events.append((p[0], p[1], p[3]))
    return events


def read_plan(prefix):
    """Returns {head name: frozenset of member names}."""
    names = {}
    with open(prefix + ".functions.csv") as f:
        for row in csv.DictReader(f):
            names[int(row["index"])] = row["name"]
    units = {}
    with open(prefix + ".plan.csv") as f:
        lines = [l for l in f if not l.startswith("#")]
    for row in csv.DictReader(lines):
        members = [names[int(m)] for m in row["members"].split()]
        if members:
            units[members[0]] = frozenset(members)
    return units


def function_table(ecoc, mlir, log):
    """Streams `ecoc --emit=mlir-llvm` and returns {name: (raw hash, str-normalised hash, callees)}
    for every function with a body."""
    table = {}
    proc = subprocess.Popen([ecoc, "--emit=mlir-llvm", mlir], stdout=subprocess.DEVNULL,
                            stderr=subprocess.PIPE, env=clean_env(), text=True, bufsize=1 << 20)
    name, raw, norm, callees = None, None, None, None
    for line in proc.stderr:
        if name is None:
            if line.startswith("  llvm.func ") and line.rstrip().endswith("{"):
                m = re.search(r"@([^\s(]+)\(", line)
                name = m.group(1) if m else "?"
                raw, norm, callees = hashlib.blake2b(), hashlib.blake2b(), set()
            else:
                continue
        text = ALIAS_NUM.sub(r"#\1N", line)
        raw.update(text.encode())
        norm.update(STR_COUNTER.sub("__eco_str_N", text).encode())
        for c in CALLEE.findall(line):
            callees.add(c)
        if line.rstrip("\n") == "  }":
            table[name] = (raw.digest(), norm.digest(), frozenset(callees))
            name = None
    rc = proc.wait()
    with open(log, "w") as f:
        f.write(f"rc={rc} functions={len(table)}\n")
    if rc != 0:
        raise RuntimeError(f"ecoc --emit=mlir-llvm {mlir} failed ({rc})")
    return table


def classify(head, members, base_units, base_fns, edit_fns):
    if head not in base_units:
        return "new"
    if base_units[head] != members:
        return "regrouped"
    changed = [m for m in members if base_fns.get(m) is None or base_fns[m][0] != edit_fns.get(m, (None,))[0]]
    if changed:
        if all(m in base_fns and m in edit_fns and base_fns[m][1] == edit_fns[m][1] for m in changed):
            return "str#"
        return "own"
    # The callees of the members, and through `$cap` callees (import copies, which import their
    # own callees) theirs.
    seen, work = set(members), list(members)
    while work:
        f = work.pop()
        for c in edit_fns.get(f, (None, None, frozenset()))[2]:
            if c in seen:
                continue
            seen.add(c)
            if (c in base_fns) != (c in edit_fns) or (c in base_fns and base_fns[c][0] != edit_fns[c][0]):
                return "callee"
            if c.endswith("$cap"):
                work.append(c)
    return "unexplained"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--eco-run", required=True)
    ap.add_argument("--ecoc", help="classify misses from the programs' LLVM-dialect modules")
    ap.add_argument("--work", required=True)
    ap.add_argument("--locality-work", help="a names-locality work directory holding <fixture>/out/out.mlir")
    ap.add_argument("--base", help="the base program's MLIR")
    ap.add_argument("--edit", action="append", default=[], help="NAME=MLIR, an edited program")
    ap.add_argument("--report-only", action="store_true", help="exit 0 whatever the misses")
    ap.add_argument("--keep-caches", action="store_true")
    ap.add_argument("--show", type=int, default=20, help="misses to list per failing class")
    ap.add_argument("fixtures", nargs="*", help="with --locality-work: the fixture directories (default all)")
    a = ap.parse_args()

    edits = []
    if a.locality_work:
        lw = os.path.abspath(a.locality_work)
        base = os.path.join(lw, "base", "out", "out.mlir")
        names = a.fixtures or sorted(d for d in os.listdir(lw)
                                     if d != "base" and os.path.exists(os.path.join(lw, d, "out", "out.mlir")))
        for n in names:
            edits.append((n, os.path.join(lw, n, "out", "out.mlir")))
    else:
        if not a.base or not a.edit:
            ap.error("give --locality-work, or --base and at least one --edit")
        base = os.path.abspath(a.base)
        for e in a.edit:
            n, _, p = e.partition("=")
            edits.append((n, os.path.abspath(p)))

    work = os.path.abspath(a.work)
    if os.path.exists(work):
        shutil.move(work, work + ".old." + str(time.time_ns()))
    os.makedirs(work)
    base_cache = os.path.join(work, "cache-base")
    rc, secs = run_jit(a.eco_run, base, base_cache, os.path.join(work, "base"), os.path.join(work, "base.log"))
    base_events = read_report(os.path.join(work, "base.report"))
    print(f"base: rc={rc} {secs:.0f}s, "
          f"{sum(1 for e in base_events if e[0] == 'miss' and e[1] == 'code')} code units, "
          f"{sum(1 for e in base_events if e[0] == 'miss' and e[1] == 'data')} data slices lowered")
    if rc != 0:
        print("FAIL: the base run failed; see " + os.path.join(work, "base.log"))
        return 1
    base_units = read_plan(os.path.join(work, "base"))
    base_fns = function_table(a.ecoc, base, os.path.join(work, "base.ll.log")) if a.ecoc else None

    failed = False
    summary = {}
    for name, mlir in edits:
        cache = os.path.join(work, "cache-" + name)
        shutil.copytree(base_cache, cache)
        prefix = os.path.join(work, name)
        rc, secs = run_jit(a.eco_run, mlir, cache, prefix, prefix + ".log")
        if not a.keep_caches:
            shutil.move(cache, os.path.join(work, ".trash-" + name))
        ev = read_report(prefix + ".report")
        code_miss = [h for (e, k, h) in ev if e == "miss" and k == "code"]
        code_all = [h for (e, k, h) in ev if e in ("miss", "hit") and k == "code"]
        data_miss = [h for (e, k, h) in ev if e == "miss" and k == "data"]
        data_all = [h for (e, k, h) in ev if e in ("miss", "hit") and k == "data"]
        row = {"rc": rc, "seconds": round(secs, 1), "codeMisses": len(code_miss), "codeUnits": len(code_all),
               "dataMisses": len(data_miss), "dataSlices": len(data_all)}
        line = (f"{name}: rc={rc} {secs:.0f}s, code units missed {len(code_miss)}/{len(code_all)}, "
                f"data slices missed {len(data_miss)}/{len(data_all)}")
        if rc != 0:
            failed = True
            line += "  FAIL (run)"
        if a.ecoc and rc == 0:
            edit_units = read_plan(prefix)
            edit_fns = function_table(a.ecoc, mlir, prefix + ".ll.log")
            classes = {}
            for h in code_miss:
                classes.setdefault(classify(h, edit_units.get(h, frozenset([h])), base_units, base_fns,
                                            edit_fns), []).append(h)
            counts = Counter({k: len(v) for k, v in classes.items()})
            row["classes"] = dict(counts)
            line += "  [" + " ".join(f"{k}={counts[k]}" for k in
                                     ("new", "regrouped", "own", "callee", "str#", "unexplained") if counts[k]) + "]"
            bad = counts["str#"] + counts["unexplained"]
            if bad:
                failed = True
                line += "  FAIL"
            for k in ("regrouped", "callee", "str#", "unexplained"):
                if k in classes:
                    shown = sorted(classes[k])[:a.show]
                    line += f"\n    {k}: " + ", ".join(shown) + (" ..." if len(classes[k]) > a.show else "")
            del edit_fns
        summary[name] = row
        print(line, flush=True)
    with open(os.path.join(work, "summary.json"), "w") as f:
        json.dump(summary, f, indent=1)
    return 1 if failed and not a.report_only else 0


if __name__ == "__main__":
    sys.exit(main())
