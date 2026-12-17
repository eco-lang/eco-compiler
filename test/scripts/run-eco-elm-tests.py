#!/usr/bin/env python3
"""Runs the compiler's own elm-test suite under eco-test, natively, in chunks (target eco-elm-tests;
plans/eco-0.3.0-elm-explorations-12-eco-test-compat-scale-backends.md, Design 5 and its implementation notes).

    run-eco-elm-tests.py --eco-test PATH --compiler ECO --project build/compiler/build-eco-tests
                         [--local-package A/B=DIR ...] [--workers N] [--heavy-per-chunk N] [--results DIR]
                         [--only CHUNK,...] [--list]

Why chunks: one runner holding the whole suite is a 134 MB MLIR module whose native lowering needs more than
12.5 GB even with `--split-codegen=1` (measured 2026-12-17 on a 15 GiB machine; the plan's notes). So the test modules
of <project>/tests are run in several eco-test runs, each building its own runner from a subset of the files (eco-test
takes test files as arguments), one after another:
  - the modules that import the test-program catalogue (SourceIR.Suite.StandardTestSuites, SourceIR.MonoFailsCases,
    SourceIR.MainFailsCases, SourceIR.TypeCheckFailsCases, SourceIR.Suite.RejectedSuites) are the heavy ones: at most
    --heavy-per-chunk of them (default 15) per run, in path order;
  - the others are one run per top-level folder that has many of them (Compiler/), and one run for the rest.
Every test module is in exactly one run, so the counts add up to the whole suite's.

Each run's summary.json is read; the script prints one line per run (tests, passed, failed, todo, crashed, wall time,
the largest worker's peak RSS) and the totals, and the failing tests' labels. Exit 0 when
every run passed, 2 when a test failed, 1 when a run could not build or run.
"""

import argparse
import json
import os
import re
import resource
import subprocess
import sys
import time

HEAVY = re.compile(
    r"^import\s+SourceIR\.(Suite\.StandardTestSuites|MonoFailsCases|MainFailsCases|TypeCheckFailsCases"
    r"|Suite\.RejectedSuites)\b", re.M)


def test_files(tests):
    out = []
    for dirpath, dirnames, filenames in os.walk(tests):
        dirnames[:] = sorted(d for d in dirnames if d != "elm-stuff")
        for f in sorted(filenames):
            if f.endswith(".elm"):
                out.append(os.path.relpath(os.path.join(dirpath, f), tests))
    return sorted(out)


def exposes_test(path):
    """Whether the module may expose a Test (cheap filter: it imports Test); others need not be roots."""
    with open(path, encoding="utf-8", errors="replace") as f:
        text = f.read()
    return re.search(r"^import\s+Test\b", text, re.M) is not None, HEAVY.search(text) is not None


def chunks_of(tests, heavy_per_chunk):
    heavy, light = [], {}
    for rel in test_files(tests):
        is_test, is_heavy = exposes_test(os.path.join(tests, rel))
        if not is_test:
            continue
        if is_heavy:
            heavy.append(rel)
        else:
            top = rel.split(os.sep)[0] if os.sep in rel else ""
            light.setdefault(top, []).append(rel)
    chunks = []
    rest = []
    for top in sorted(light):
        if len(light[top]) >= 100:
            chunks.append((f"{top}", light[top]))
        else:
            rest.extend(light[top])
    if rest:
        chunks.append(("rest", rest))
    for i in range(0, len(heavy), heavy_per_chunk):
        part = heavy[i:i + heavy_per_chunk]
        chunks.append((f"heavy-{i // heavy_per_chunk + 1}", part))
    return chunks


def field(summary, key, default=0):
    v = summary.get(key, default)
    return v if v is not None else default


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--eco-test", required=True)
    ap.add_argument("--compiler", required=True)
    ap.add_argument("--project", required=True)
    ap.add_argument("--local-package", action="append", default=[])
    ap.add_argument("--workers", default="8")
    ap.add_argument("--fuzz", default="1")
    ap.add_argument("--heavy-per-chunk", type=int, default=15)
    ap.add_argument("--results", default="/tmp/eco-elm-tests-results")
    ap.add_argument("--only", default="", help="comma-separated chunk names")
    ap.add_argument("--list", action="store_true", help="print the chunks and stop")
    args = ap.parse_args()
    project = os.path.abspath(args.project)
    args.eco_test = os.path.abspath(args.eco_test)
    if os.sep in args.compiler:
        args.compiler = os.path.abspath(args.compiler)
    tests = os.path.join(project, "tests")
    chunks = chunks_of(tests, args.heavy_per_chunk)
    if args.list:
        for name, files in chunks:
            print(f"{name}: {len(files)} files")
            for f in files:
                print(f"    {f}")
        return 0
    only = set(filter(None, args.only.split(",")))
    # No core files from crashing workers (a native stack overflow is a SIGSEGV): they are hundreds of MB each.
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    os.makedirs(args.results, exist_ok=True)
    totals = {"results": 0, "passed": 0, "failed": 0, "todo": 0, "crashed": 0, "timedOut": 0}
    worst = 0
    failures = []
    broken = []
    started = time.monotonic()
    print(f"eco-elm-tests: {len(chunks)} runs, --workers {args.workers}, --fuzz {args.fuzz}")
    for name, files in chunks:
        if only and name not in only:
            continue
        results = os.path.join(args.results, name)
        subprocess.run(["rm", "-rf", results])
        base = [args.eco_test, "--compiler", args.compiler]
        for lp in args.local_package:
            base += ["--local-package", lp]
        paths = [os.path.join("tests", f) for f in files]
        t1 = time.monotonic()
        run = subprocess.run(base + ["--fuzz", args.fuzz, "--workers", args.workers, "--report", "json",
                                     "--keep-results", "--results-dir", results] + paths,
                             cwd=project, capture_output=True, text=True)
        run_s = time.monotonic() - t1
        if run.returncode == 1 and not os.path.exists(os.path.join(results, "summary.json")):
            broken.append(name)
            print(f"  {name}: {len(files)} files: the runner does not build or run (exit 1, {run_s:.0f} s)\n"
                  f"{run.stderr[-3000:]}")
            sys.stdout.flush()
            continue
        try:
            with open(os.path.join(results, "summary.json")) as f:
                s = json.load(f)
        except (OSError, ValueError):
            broken.append(name)
            print(f"  {name}: no summary.json (exit {run.returncode})\n{run.stderr[-3000:]}")
            sys.stdout.flush()
            continue
        for k in totals:
            totals[k] += field(s, k)
        worst = max(worst, field(s, "workersPeakRssKb"))
        print(f"  {name}: {len(files)} files, {field(s, 'results')} tests, {field(s, 'passed')} passed, "
              f"{field(s, 'failed')} failed, {field(s, 'todo')} todo, {field(s, 'crashed')} crashed, "
              f"{field(s, 'timedOut')} timed out; {run_s:.0f} s with the runner's build "
              f"(supervisor wall {field(s, 'wallMs') / 1000:.1f} s), largest worker {field(s, 'workersPeakRssKb')} KB, "
              f"supervisor {field(s, 'supervisorPeakRssKb')} KB, exit {run.returncode}")
        if run.returncode == 1:
            broken.append(name)
            print(run.stderr[-3000:])
        for line in run.stdout.splitlines():
            try:
                ev = json.loads(line)
            except ValueError:
                continue
            if ev.get("event") == "testCompleted" and ev.get("status") != "pass":
                first = ""
                for fl in ev.get("failures", []):
                    first = (fl.get("message", "") if isinstance(fl, dict) else str(fl)).splitlines()[0:1]
                    first = first[0] if first else ""
                    break
                failures.append((name, ev.get("status"), " / ".join(ev.get("labels", [])), first))
        sys.stdout.flush()
    print(f"\neco-elm-tests: {totals['results']} tests, {totals['passed']} passed, {totals['failed']} failed, "
          f"{totals['todo']} todo, {totals['crashed']} crashed, {totals['timedOut']} timed out; "
          f"largest worker peak RSS {worst} KB; {time.monotonic() - started:.0f} s in all")
    if failures:
        print("\nNot passed:")
        for name, status, labels, first in failures:
            print(f"  [{name}] {status}: {labels} -- {first[:160]}")
    if broken:
        print(f"\nRuns that did not complete: {', '.join(broken)}")
        return 1
    return 0 if totals["failed"] == 0 and totals["todo"] == 0 else 2


if __name__ == "__main__":
    sys.exit(main())
