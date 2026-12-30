#!/usr/bin/env python3
"""The gate of the relations between modules (plans/spooky-relation-cures.md, design_docs/incremental-builds/15-curing-spooky-relations.md).

Each case of test/relations is a program and an edit that once changed the code of a module that has nothing to do with it. The
program is compiled with an empty unit cache, edited and compiled again. Of the units that both builds have, only these may be
generated again: those of the edited modules, those of the modules under `also` in cases.json, with the reason why, and the pool
of type descriptors. The output of the second build must be that of a build of the edited program with the cache off.

A case with `backEnd` is about the back end instead. The program and the edited program are run by eco-run, at -O0 and at -O2,
and the keys of their objects in its cache are compared. Of the functions that head a compilation unit in both, only those of the
modules above may have another key.
A function that heads a unit in the second only must be of one of those modules too, or of one under `new` in cases.json. These
cases need --eco-run.

A case that is `pending` is left out unless --pending is given or it is named: its relation is not cured yet.

usage: check-relations.py --eco ECO --eco-run ECO_RUN --out DIR [--jobs N] [--pending] [CASE ...]

Exit 0 iff every case was as described. Local only (CMake target `relations`).
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

# An optimized build keeps caches only when it is asked to (the setting `incremental`), and this gate is about them.
os.environ["ECO_INCREMENTAL"] = "1"

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
CASES = os.path.join(ROOT, "test", "relations")


def build(eco, cwd, tag, cache, config):
    """Compiles src/A.elm of `cwd` with the unit cache `cache`; returns (bundle bytes or None, unit -> its state in the cache, log)."""
    settings = json.loads(json.dumps(config))
    names = settings.setdefault("names", {})
    names.update({"unitCache": cache, "specState": "off", "slicesDump": os.path.join(cwd, f"{tag}.slices")})
    with open(os.path.join(cwd, f"{tag}.json"), "w", encoding="utf-8") as f:
        json.dump(settings, f)
    cmd = [eco, "make", "src/A.elm", "--optimize", "--config", f"{tag}.json", f"--output={tag}.mlir"]
    for name, d in (("kernel", "eco-kernel"), ("system", "system-kernel"), ("experimental", "experimental-kernel")):
        cmd += ["--local-package", f"eco/{name}={ROOT}/{d}"]
    r = subprocess.run(cmd, cwd=cwd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
    log = r.stdout.decode("utf-8", "replace")
    with open(os.path.join(cwd, f"{tag}.log"), "w", encoding="utf-8") as f:
        f.write(log)
    out = os.path.join(cwd, f"{tag}.mlir")
    if r.returncode != 0 or not os.path.exists(out):
        return None, {}, log
    units = {}
    with open(os.path.join(cwd, f"{tag}.slices"), encoding="utf-8") as f:
        for row in (line.rstrip("\n").split("\t") for line in f):
            if row[0] == "cache":
                units[row[1]] = row[2]
    with open(out, "rb") as f:
        return f.read(), units, log


def module_of(unit):
    """`author/project:Mid#0` -> `Mid`, `elm/core:List#0` -> `core:List`"""
    package, _, name = unit.rpartition("#")[0].rpartition(":")
    return name if package in ("", "author/project") else f"{package.split('/')[-1]}:{name}"


def heads(eco_run, cwd, tag, level, objects):
    """Runs `tag`.mlir with the object cache `objects`; returns (head of each unit -> its key in the cache, or None; log).

    The keys are compared, not whether the cache had them: a program that ends may leave objects unstored.
    """
    report = os.path.join(cwd, f"{tag}{level}.report")
    # One run compiles everything once, at one level, and nothing in the background, so the report has each unit exactly once.
    cmd = [eco_run, "--eager", "--tier=off", level, "--speculate=off", f"--cache-dir={objects}", f"{tag}.mlir"]
    env = dict(os.environ, ECO_RUN_CACHE_REPORT=report)
    r = subprocess.run(cmd, cwd=cwd, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
    log = r.stdout.decode("utf-8", "replace")
    if r.returncode != 0 or not os.path.exists(report):
        return None, log
    with open(report, encoding="utf-8") as f:
        rows = [line.rstrip("\n").split("\t") for line in f]
    return {row[3]: row[2] for row in rows if row[0] in ("hit", "miss") and row[1] == "code"}, log


def module_of_symbol(symbol):
    """`author_project_B_x_$_12` and `__closure_sat_author_project_B_x_$_12_n1` -> `B`"""
    for prefix in ("__closure_sat_", "__closure_wrapper_typed_", "author_project_"):
        symbol = symbol.removeprefix(prefix)
    name, dollar, _ = symbol.partition("_$_")
    return name.rpartition("_")[0] if dollar else symbol


def check_back_end(args, cwd, allowed, allowed_new):
    """Returns what is wrong with a `backEnd` case, whose programs are base.mlir and clean.mlir, and what the second run compiled."""
    if args.eco_run is None:
        return ["the case needs --eco-run"], []
    wrong, made = [], set()
    for level in ("-O0", "-O2"):
        objects = os.path.join(cwd, f"objects{level}")
        os.mkdir(objects, 0o700)
        base, log = heads(args.eco_run, cwd, "base", level, objects)
        edited, log2 = heads(args.eco_run, cwd, "clean", level, objects)
        if base is None or edited is None:
            return [f"eco-run {level} fails: {(log if base is None else log2).strip()[-600:]}"], []
        if not base:
            wrong.append(f"{level}: no unit in the report")
        again = {h for h, key in edited.items() if base.get(h, key) != key}
        made |= {module_of_symbol(h) for h in again}
        extra = sorted(h for h in again if module_of_symbol(h) not in allowed)
        added = sorted(h for h in edited if h not in base and module_of_symbol(h) not in allowed | allowed_new)
        if added:
            wrong.append(f"{level}: new, although the edit has nothing to do with them: {', '.join(added)}")
        if extra:
            wrong.append(f"{level}: compiled again, although the edit has nothing to do with them: {', '.join(extra)}")
    return wrong, sorted(made)


def check(args, name, case):
    """Returns what is wrong with the case, and what the second build generated."""
    cwd = os.path.join(args.out, name)
    shutil.copytree(os.path.join(CASES, name), cwd, ignore=shutil.ignore_patterns("eco-stuff"))
    config = case.get("config", {})
    before, base, log = build(args.eco, cwd, "base", "on", config)
    if before is None:
        return [f"the program does not compile: {log.strip()[-600:]}"], []
    for file, old, new in case["edit"]:
        path = os.path.join(cwd, "src", file)
        with open(path, encoding="utf-8") as f:
            text = f.read()
        if text.count(old) != 1:
            return [f"the text to change is {text.count(old)} times in {file}"], []
        with open(path, "w", encoding="utf-8") as f:
            f.write(text.replace(old, new))
    warm, units, log = build(args.eco, cwd, "warm", "on", config)
    clean, _, _ = build(args.eco, cwd, "clean", "off", config)
    if warm is None or clean is None:
        return [f"the edited program does not compile: {log.strip()[-600:]}"], []
    wrong = []
    if warm != clean:
        wrong.append("the output differs from that of a build with the cache off")
    if warm == before:
        wrong.append("the edit does not change the output, so it shows nothing")
    if not base:
        wrong.append("no unit in the cache report")
    made = sorted({module_of(u) for u, state in units.items() if state != "hit" and u in base})
    edited = {file.removesuffix(".elm") for file, _, _ in case["edit"]} | set(case.get("also", {}))
    if case.get("backEnd"):
        more, made = check_back_end(args, cwd, edited, set(case.get("new", {})))
        return wrong + more, made
    allowed = edited | {m for m in made if "typedesc" in m}
    extra = [m for m in made if m not in allowed]
    if extra:
        wrong.append(f"generated again, although the edit has nothing to do with them: {', '.join(extra)}")
    return wrong, made


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--eco", required=True)
    ap.add_argument("--eco-run", help="for the cases about the back end")
    ap.add_argument("--out", required=True)
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--pending", action="store_true", help="also the cases whose relation is not cured yet")
    ap.add_argument("cases", nargs="*")
    args = ap.parse_args()
    args.eco = os.path.abspath(args.eco)
    args.eco_run = args.eco_run and os.path.abspath(args.eco_run)
    args.out = os.path.abspath(args.out)
    if os.path.exists(args.out):
        os.rename(args.out, f"{args.out}.old.{time.time_ns()}")
    os.makedirs(args.out)
    with open(os.path.join(CASES, "cases.json"), encoding="utf-8") as f:
        every = json.load(f)
    chosen = args.cases or [n for n, c in every.items() if args.pending or "pending" not in c]
    failures = 0
    with ThreadPoolExecutor(args.jobs) as pool:
        for name, (wrong, made) in zip(chosen, pool.map(lambda n: check(args, n, every[n]), chosen)):
            failures += bool(wrong)
            print(f"{'FAIL' if wrong else 'OK'} {name} ({every[name]['relation']}): " + ("; ".join(wrong) or f"generated {', '.join(made)}"), flush=True)
    left = [n for n in every if n not in chosen]
    print("relations: " + ("PASS" if failures == 0 else f"FAIL ({failures})") + f", {len(chosen)} cases" + (f", left out: {', '.join(left)}" if left else ""))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
