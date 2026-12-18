#!/usr/bin/env python3
"""The eco-test compatibility corpus (plans/eco-0.3.0-elm-explorations-12-eco-test-compat-scale-backends.md, Design 1-2
and 6).

Every directory here with a compat.json is a small Elm application with tests. For each, this script runs
elm-test-rs (the fetched 3.0.1) and eco-test on fresh copies under /tmp/eco-test-compat-<pid>/, both with
`--report json --seed 1234 --fuzz 20 --workers 2`, and compares outcomes, not events: elm-test-rs is the reference
for what each test's outcome is, and eco-test may word its failures, order its events and frame its results as it
likes. From each NDJSON report it takes
- the outcome of each test (`pass`, `fail` or `todo`), by its full label path: a crash, which elm-test-rs reports as
  a test that threw an exception and eco-test as its crash record (native) or the same exception (JVM, JS), is a
  `fail` either way; a fuzz failure is a `fail` whatever input found it (ruling M2: native and JVM workers draw other
  inputs). Labels may repeat (dup-indexed), so each path holds the list of its outcomes;
- the counts: `testCompleted` events, `runComplete`'s `passed` and `failed`, the todos, and whether `autoFail` is set
  (Test.only, Test.skip, invalid tests);
and compares them and the exit codes. Every line of eco-test's report must be JSON. Projects with no elm-test-rs run
(`"stock": false`, e.g. `timeout`) state their exit code and counts in compat.json (`"expected"`), checked against
eco-test's summary.json, as the eco-only entry `tensor` (the Tensor property suite,
test/eco-elm-explorations/tests/TensorProps.elm) does in ECO_ONLY.

    compare.py --target native|jvm|js [--build DIR] [--compiler ECO] [--eco-test PATH] [--elm-test-rs PATH]
               [--elm PATH] [--local-package A/B=DIR ...] [--filter a,b] [--keep] [--online]

`--filter` (or the TEST_FILTER environment variable, as run-js-e2e.js reads it) is a comma-separated list of
substrings of project names. Prints one PASS/FAIL line per project and a total; writes a unified diff of the
outcomes for each mismatch; exits 1 when a project fails.

Besides the report, each run's summary.json is checked: `crashed` and `timedOut` per compat.json (by default 0), and
its exit code.
"""

import argparse
import difflib
import json
import os
import re
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
PACKAGE = os.path.join(ROOT, "eco-test", "package")

SEED = "1234"
FUZZ = "20"
WORKERS = "2"

# The eco-only entries outside this directory: (name, project directory, expected exit code and summary counts).
ECO_ONLY = [
    ("tensor", os.path.join(ROOT, "test", "eco-elm-explorations"), {"exitCode": 0, "results": 6, "passed": 6}),
]


def projects():
    out = []
    for name in sorted(os.listdir(HERE)):
        cfg_path = os.path.join(HERE, name, "compat.json")
        if os.path.isfile(cfg_path):
            with open(cfg_path) as f:
                out.append((name, json.load(f)))
    return out


def selected(name, filters):
    return not filters or any(f in name for f in filters)


# ---------- Project copies ----------


def set_exposing(path, names):
    """Replaces the exposing list of the module line of `path` by `names`."""
    with open(path, encoding="utf-8") as f:
        text = f.read()
    new, n = re.subn(r"\A(module\s+[\w.]+\s+exposing\s*)\([^)]*\)", lambda m: m.group(1) + "(" + names + ")", text)
    if n != 1:
        raise RuntimeError(f"no module line in {path}")
    with open(path, "w", encoding="utf-8") as f:
        f.write(new)


def copy_project(src, dst, cfg, side):
    """A fresh copy of project `src` at `dst` for `side` ("eco" or "stock")."""
    shutil.rmtree(dst, ignore_errors=True)
    shutil.copytree(src, dst, ignore=shutil.ignore_patterns("elm-stuff", "eco-stuff", "compat.json"))
    for rel, sides in cfg.get("exposing", {}).items():
        set_exposing(os.path.join(dst, rel), sides[side])
    if side == "stock" and cfg.get("indexed"):
        # elm-test-rs sees the project's source directories and tests/: Test.Indexed (one pure-Elm file, M4) goes in
        # a directory of its own, listed in source-directories; eco/test is not named (stock elm cannot fetch it).
        os.makedirs(os.path.join(dst, "tests-stock", "Test"), exist_ok=True)
        shutil.copy(os.path.join(PACKAGE, "src", "Test", "Indexed.elm"), os.path.join(dst, "tests-stock", "Test"))
        elm_json = os.path.join(dst, "elm.json")
        with open(elm_json) as f:
            j = json.load(f)
        j["source-directories"].append("tests-stock")
        for group in ("dependencies", "test-dependencies"):
            for kind in ("direct", "indirect"):
                j[group][kind].pop("eco/test", None)
        with open(elm_json, "w") as f:
            json.dump(j, f, indent=4)
            f.write("\n")


# ---------- Running the tools ----------


class Run:
    def __init__(self, code, out, err, seconds, results=None):
        self.code = code
        self.out = out
        self.err = err
        self.seconds = seconds
        self.results = results

    def summary(self):
        try:
            with open(os.path.join(self.results, "summary.json")) as f:
                return json.load(f)
        except (OSError, TypeError, ValueError):
            return {}


def run(cmd, cwd, timeout=1800):
    env = dict(os.environ)
    for k in ("NO_COLOR", "CLICOLOR_FORCE", "CLICOLOR"):
        env.pop(k, None)
    start = time.monotonic()
    try:
        p = subprocess.run(cmd, cwd=cwd, capture_output=True, timeout=timeout, env=env)
        code = p.returncode
        out, err = p.stdout, p.stderr
    except subprocess.TimeoutExpired as e:
        code, out, err = "timeout", e.stdout or b"", (e.stderr or b"") + b"\n[compare.py: timed out]"
    return code, out.decode("utf-8", "replace"), err.decode("utf-8", "replace"), time.monotonic() - start


def run_elm_test_rs(args, cwd, extra):
    cmd = [args.elm_test_rs, "--compiler", args.elm, "--report", "json", "--seed", SEED, "--fuzz", FUZZ,
           "--workers", WORKERS]
    if not args.online:
        cmd.append("--offline")
    code, out, err, secs = run(cmd + extra, cwd)
    if not args.online and code != 0 and "Failed to solve dependencies" in err:
        # A package home without a fixture's dependency (a fresh CI ELM_HOME lacks
        # elm-explorations/test 2.2.1): fetch it once online; later runs find it offline.
        code, out, err, more = run([c for c in cmd if c != "--offline"] + extra, cwd)
        secs += more
    return Run(code, out, err, secs)


def run_eco_test(args, cwd, target, extra, results):
    cmd = [args.eco_test, "--compiler", args.compiler, "--target", target, "--report", "json", "--seed", SEED,
           "--fuzz", FUZZ, "--workers", WORKERS, "--keep-results", "--results-dir", results]
    for lp in args.local_package:
        cmd += ["--local-package", lp]
    code, out, err, secs = run(cmd + extra, cwd)
    return Run(code, out, err, secs, results)


# ---------- Outcomes ----------


class Outcomes:
    """What a json report says about a run: each test's outcome by label path, and the counts."""

    def __init__(self, text):
        self.tests = {}       # label path (" > "-joined) -> sorted list of outcomes
        self.counts = {"testCompleted": 0, "todo": 0, "passed": None, "failed": None, "autoFail": None}
        self.not_json = []    # lines that do not parse
        for line in text.splitlines():
            if not line.strip():
                continue
            try:
                ev = json.loads(line)
            except ValueError:
                self.not_json.append(line)
                continue
            kind = ev.get("event") if isinstance(ev, dict) else None
            if kind == "testCompleted":
                path = " > ".join(ev.get("labels") or [])
                self.tests.setdefault(path, []).append(ev.get("status"))
                self.counts["testCompleted"] += 1
                self.counts["todo"] += ev.get("status") == "todo"
            elif kind == "runComplete":
                self.counts["passed"] = ev.get("passed")
                self.counts["failed"] = ev.get("failed")
                self.counts["autoFail"] = ev.get("autoFail") is not None
        for outcomes in self.tests.values():
            outcomes.sort()

    def lines(self, code):
        """One line per test and one per count, for comparison and diffs."""
        out = [f"exit code: {code}"]
        out += [f"{k}: {v}" for k, v in sorted(self.counts.items())]
        out += [f"{', '.join(o)}: {path}" for path, o in sorted(self.tests.items())]
        return out


# ---------- One project ----------


class Result:
    def __init__(self, name):
        self.name = name
        self.problems = []
        self.diff = ""
        self.note = ""

    def check(self, cond, what):
        if not cond:
            self.problems.append(what)
        return cond


def check_summary(r, run_, cfg, target):
    s = run_.summary()
    if not s:
        r.problems.append(f"no summary.json in {run_.results}")
        return
    crashed = cfg.get("crashed", {}).get(target, 0) if isinstance(cfg.get("crashed"), dict) else cfg.get("crashed", 0)
    r.check(s.get("crashed") == crashed, f"summary crashed {s.get('crashed')}, expected {crashed}")
    timed_out = cfg.get("timedOut", 0)
    r.check(s.get("timedOut") == timed_out, f"summary timedOut {s.get('timedOut')}, expected {timed_out}")
    r.check(s.get("exitCode") == run_.code, f"summary exitCode {s.get('exitCode')} but exit {run_.code}")


def check_expected(r, run_, expected):
    """An eco-only run: the exit code and the summary.json counts that `expected` names."""
    s = run_.summary()
    r.check(run_.code == expected["exitCode"], f"exit {run_.code}, expected {expected['exitCode']}")
    for key in ("results", "passed", "failed", "todo"):
        if key in expected:
            r.check(s.get(key) == expected[key], f"{key} {s.get(key)}, expected {expected[key]}")


def compare_project(args, work, name, cfg, target):
    r = Result(name)
    src = os.path.join(HERE, name)
    extra = list(cfg.get("args", []))
    eco_dir = os.path.join(work, name, "eco")
    copy_project(src, eco_dir, cfg, "eco")
    eco = run_eco_test(args, eco_dir, target, extra, os.path.join(work, name, "results"))
    if eco.code == 1:
        r.problems.append(f"eco-test exit 1 (tool or compile error):\n{eco.err[-3000:]}")
        return r
    if eco.code in (0, 2):
        check_summary(r, eco, cfg, target)
    eco_outcomes = Outcomes(eco.out)
    r.check(not eco_outcomes.not_json, f"eco-test's report has lines that are not JSON: {eco_outcomes.not_json[:3]}")
    if not cfg.get("stock", True):
        check_expected(r, eco, cfg["expected"])
        r.note = f"eco-test {eco.seconds:.1f} s"
        if r.problems:
            r.diff = f"--- eco-test stdout ---\n{eco.out[-3000:]}\n--- eco-test stderr ---\n{eco.err[-3000:]}"
        return r
    stock_dir = os.path.join(work, name, "stock")
    copy_project(src, stock_dir, cfg, "stock")
    stock = run_elm_test_rs(args, stock_dir, extra)
    if stock.code not in (0, 2):
        r.problems.append(f"elm-test-rs exit {stock.code}:\n{stock.err[-3000:]}")
        return r
    r.note = f"eco-test {eco.seconds:.1f} s, elm-test-rs {stock.seconds:.1f} s"
    a, b = Outcomes(stock.out).lines(stock.code), eco_outcomes.lines(eco.code)
    if a != b:
        r.problems.append("the outcomes differ")
        r.diff = "\n".join(difflib.unified_diff(a, b, "elm-test-rs", f"eco-test --target {target}", lineterm=""))
    if r.problems:
        r.diff += f"\n--- eco-test stderr (tail) ---\n{eco.err[-2000:]}"
    return r


def compare_eco_only(args, work, name, src, expected, target):
    r = Result(name)
    results = os.path.join(work, name, "results")
    # Run in place (the project's own elm-stuff/ is git-ignored), so the cached build is reused between targets.
    eco = run_eco_test(args, src, target, [], results)
    check_expected(r, eco, expected)
    s = eco.summary()
    r.note = f"eco-test {eco.seconds:.1f} s, {s.get('passed')}/{s.get('results')} passed"
    if r.problems:
        r.diff = f"--- eco-test stdout ---\n{eco.out[-3000:]}\n--- eco-test stderr ---\n{eco.err[-3000:]}"
    return r


# ---------- Main ----------


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--target", choices=["native", "jvm", "js"], default="native")
    ap.add_argument("--build", default=os.path.join(ROOT, "build"))
    ap.add_argument("--compiler", help="the eco (default: <build>/compiler/build-kernel/bin/eco)")
    ap.add_argument("--eco-test", help="default: <build>/eco-test/eco-test")
    ap.add_argument("--elm-test-rs", help="default: <build>/toolchain/bin/elm-test-rs")
    ap.add_argument("--elm", help="default: <build>/toolchain/bin/elm")
    ap.add_argument("--local-package", action="append", default=[], metavar="AUTHOR/PROJECT=DIR")
    ap.add_argument("--filter", default=os.environ.get("TEST_FILTER", ""))
    ap.add_argument("--keep", action="store_true", help="keep the work directory under /tmp")
    ap.add_argument("--online", action="store_true", help="let elm-test-rs use the network (no --offline)")
    args = ap.parse_args()
    b = os.path.abspath(args.build)
    args.compiler = args.compiler or os.path.join(b, "compiler", "build-kernel", "bin", "eco")
    args.eco_test = args.eco_test or os.path.join(b, "eco-test", "eco-test")
    args.elm_test_rs = args.elm_test_rs or os.path.join(b, "toolchain", "bin", "elm-test-rs")
    args.elm = args.elm or os.path.join(b, "toolchain", "bin", "elm")
    filters = [f for f in args.filter.split(",") if f]

    work = f"/tmp/eco-test-compat-{os.getpid()}"
    os.makedirs(work, exist_ok=True)
    passed = failed = 0
    diffs = []
    # Sequentially: concurrent compiles that stage a new --local-package into a fresh eco home can race.
    for name, cfg in projects():
        if not selected(name, filters):
            continue
        try:
            r = compare_project(args, work, name, cfg, args.target)
        except Exception as ex:  # A harness error fails the project.
            r = Result(name)
            r.problems.append(f"exception {ex!r}")
        passed, failed = report(r, args.target, passed, failed, diffs)
    for name, src, expected in ECO_ONLY:
        if not selected(name, filters):
            continue
        try:
            r = compare_eco_only(args, work, name, src, expected, args.target)
        except Exception as ex:
            r = Result(name)
            r.problems.append(f"exception {ex!r}")
        passed, failed = report(r, args.target, passed, failed, diffs)
    if diffs:
        path = os.path.join(work, "diffs.txt")
        with open(path, "w", encoding="utf-8") as f:
            f.write("\n\n".join(diffs) + "\n")
        print(f"\ndiffs in {path}")
        for d in diffs:
            print("\n" + d)
    print(f"\neco-test compat ({args.target}): {passed} passed, {failed} failed")
    if failed == 0 and not args.keep:
        shutil.rmtree(work, ignore_errors=True)
    else:
        print(f"work directory: {work}")
    return 0 if failed == 0 else 1


def report(r, target, passed, failed, diffs):
    if r.problems:
        print(f"FAIL {target} {r.name}: " + "; ".join(p.splitlines()[0] for p in r.problems))
        detail = "\n".join(p for p in r.problems if "\n" in p)
        diffs.append(f"=== {target} {r.name}\n{detail}\n{r.diff}".rstrip())
        failed += 1
    else:
        print(f"PASS {target} {r.name}" + (f" ({r.note})" if r.note else ""))
        passed += 1
    sys.stdout.flush()
    return passed, failed


if __name__ == "__main__":
    sys.exit(main())
