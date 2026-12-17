#!/usr/bin/env python3
"""The eco-test compatibility corpus (plans/eco-0.3.0-elm-explorations-12-eco-test-compat-scale-backends.md, Design 1-2
and 6).

Every directory here with a compat.json is a small Elm application with tests. For each, this script runs
elm-test-rs (the fetched 3.0.1) and eco-test on fresh copies under /tmp/eco-test-compat-<pid>/, both with
`--report json --seed 1234 --fuzz 20 --workers 2`, normalises the two NDJSON reports and compares them and the exit
codes. Projects with no elm-test-rs run (`"stock": false`, e.g. `timeout`) are compared with their expected.json.
The Tensor property suite (test/eco-elm-explorations/tests/TensorProps.elm) is an eco-only entry, `tensor`.

    compare.py --target native|jvm|js [--build DIR] [--compiler ECO] [--eco-test PATH] [--elm-test-rs PATH]
               [--elm PATH] [--local-package A/B=DIR ...] [--filter a,b] [--keep] [--online]
    compare.py --record-golden            # step 1 of the plan: rewrites eco-test/tests/unit/golden/corpus/
    compare.py --target T --write-expected  # rewrites the expected.json of the eco-only projects from eco-test

`--filter` (or the TEST_FILTER environment variable, as run-js-e2e.js reads it) is a comma-separated list of
substrings of project names. Prints one PASS/FAIL line per project and a total; writes a unified diff for each
mismatch; exits 1 when a project fails.

Normalisation (both sides):
- `duration` is dropped from `testCompleted` and `runComplete`;
- `testCompleted` events are sorted (by labels, then by the whole event): with 2 workers the arrival order differs;
- `runStart.paths` are made relative to the project copy;
- a crash, which elm-test-rs reports as `This test failed because it threw an exception: "..."`, and eco-test as
  its crash record (native) or the same exception text (JVM, JS), becomes `<crash>` in `message` and `reason.data`;
- on `--target native` and `jvm` only (ruling M2: their 64-bit Bitwise draws other fuzz inputs), `given` is dropped
  and a failure's `reason.data` becomes `<fuzz>` when its `given` was not null.

Besides the report, each run's summary.json is checked: `crashed` and `timedOut` per compat.json (by default 0).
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
GOLDEN = os.path.join(ROOT, "eco-test", "tests", "unit", "golden", "corpus")

SEED = "1234"
FUZZ = "20"
WORKERS = "2"

# The eco-only entries: (name, project directory, expected exit code, expected number of results).
ECO_ONLY = [
    ("tensor", os.path.join(ROOT, "test", "eco-elm-explorations"), 0, 6),
]

# The reports recorded by --record-golden: (file name, eco-test/elm-test-rs --report, environment).
GOLDEN_REPORTS = [
    ("console-nocolor", "console", {"NO_COLOR": "1"}),
    ("console-color", "console", {"CLICOLOR_FORCE": "1"}),
    ("consoleDebug", "consoleDebug", {"NO_COLOR": "1"}),
    ("json", "json", {"NO_COLOR": "1"}),
    ("junit", "junit", {"NO_COLOR": "1"}),
    ("exercism", "exercism", {"NO_COLOR": "1"}),
]

CRASH_MARKERS = ("This test failed because it threw an exception", "crashed: ", "crashed (", "killed (")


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
    shutil.copytree(src, dst, ignore=shutil.ignore_patterns("elm-stuff", "eco-stuff", "compat.json", "expected.json"))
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


def run(cmd, cwd, env_extra=None, timeout=1800):
    env = dict(os.environ)
    for k in ("NO_COLOR", "CLICOLOR_FORCE", "CLICOLOR"):
        env.pop(k, None)
    env.update(env_extra or {})
    start = time.monotonic()
    try:
        p = subprocess.run(cmd, cwd=cwd, capture_output=True, timeout=timeout, env=env)
        code = p.returncode
        out, err = p.stdout, p.stderr
    except subprocess.TimeoutExpired as e:
        code, out, err = "timeout", e.stdout or b"", (e.stderr or b"") + b"\n[compare.py: timed out]"
    return code, out.decode("utf-8", "replace"), err.decode("utf-8", "replace"), time.monotonic() - start


def run_elm_test_rs(args, cwd, extra, report="json", workers=WORKERS, env=None):
    cmd = [args.elm_test_rs, "--compiler", args.elm, "--report", report, "--seed", SEED, "--fuzz", FUZZ,
           "--workers", workers]
    if not args.online:
        cmd.append("--offline")
    code, out, err, secs = run(cmd + extra, cwd, env)
    return Run(code, out, err, secs)


def run_eco_test(args, cwd, target, extra, results, report="json", workers=WORKERS, env=None, more=()):
    cmd = [args.eco_test, "--compiler", args.compiler, "--target", target, "--report", report, "--seed", SEED,
           "--fuzz", FUZZ, "--workers", workers, "--keep-results", "--results-dir", results]
    for lp in args.local_package:
        cmd += ["--local-package", lp]
    code, out, err, secs = run(cmd + list(more) + extra, cwd, env)
    return Run(code, out, err, secs, results)


# ---------- Normalisation ----------


def is_crash(text):
    return isinstance(text, str) and any(m in text for m in CRASH_MARKERS)


def normalise(text, root, target):
    """The normalised event list of the NDJSON report `text` of a project copy at `root`."""
    start, tests, rest = [], [], []
    for line in text.splitlines():
        if not line.strip():
            continue
        try:
            ev = json.loads(line)
        except ValueError:
            rest.append({"notJson": line})
            continue
        kind = ev.get("event")
        if kind == "runStart":
            ev["paths"] = sorted(os.path.relpath(p, root) for p in ev.get("paths", []))
            start.append(ev)
        elif kind == "testCompleted":
            ev.pop("duration", None)
            for failure in ev.get("failures", []):
                if not isinstance(failure, dict):  # A todo's failure is its description.
                    continue
                reason = failure.get("reason") or {}
                if is_crash(failure.get("message")) or is_crash(reason.get("data")):
                    failure["message"] = "<crash>"
                    reason["data"] = "<crash>"
                    reason["type"] = "<crash>"
                if target in ("native", "jvm"):
                    given = failure.pop("given", None)
                    if given is not None and reason.get("data") != "<crash>":
                        reason["data"] = "<fuzz>"
            tests.append(ev)
        elif kind == "runComplete":
            ev.pop("duration", None)
            rest.append(ev)
        else:
            rest.append(ev)
    tests.sort(key=lambda e: (json.dumps(e.get("labels"), ensure_ascii=False), json.dumps(e, sort_keys=True)))
    return start + tests + rest


def dump(events):
    return [json.dumps(e, sort_keys=True, ensure_ascii=False) for e in events]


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


def compare_project(args, work, name, cfg, target):
    r = Result(name)
    src = os.path.join(HERE, name)
    extra = list(cfg.get("args", []))
    eco_dir = os.path.join(work, name, "eco")
    copy_project(src, eco_dir, cfg, "eco")
    eco = run_eco_test(args, eco_dir, target, extra, os.path.join(work, name, "results"))
    # An eco-only project's expected.json holds one form for every target: the native one (no `given`).
    eco_events = normalise(eco.out, eco_dir, target if cfg.get("stock", True) else "native")
    if eco.code == 1:
        r.problems.append(f"eco-test exit 1 (tool or compile error):\n{eco.err[-3000:]}")
        return r
    if eco.code in (0, 2):
        check_summary(r, eco, cfg, target)
    if cfg.get("stock", True):
        stock_dir = os.path.join(work, name, "stock")
        copy_project(src, stock_dir, cfg, "stock")
        stock = run_elm_test_rs(args, stock_dir, extra)
        if stock.code not in (0, 2):
            r.problems.append(f"elm-test-rs exit {stock.code}:\n{stock.err[-3000:]}")
            return r
        expected_code, expected_events = stock.code, normalise(stock.out, stock_dir, target)
        label = "elm-test-rs"
        r.note = f"eco-test {eco.seconds:.1f} s, elm-test-rs {stock.seconds:.1f} s"
    else:
        path = os.path.join(src, "expected.json")
        if args.write_expected:
            with open(path, "w") as f:
                json.dump({"exitCode": eco.code, "events": eco_events}, f, indent=2, ensure_ascii=False)
                f.write("\n")
        with open(path) as f:
            exp = json.load(f)
        expected_code, expected_events = exp["exitCode"], exp["events"]
        label = "expected.json"
        r.note = f"eco-test {eco.seconds:.1f} s"
    r.check(eco.code == expected_code, f"exit {eco.code}, {label} {expected_code}")
    a, b = dump(expected_events), dump(eco_events)
    if a != b:
        r.problems.append("the reports differ")
        r.diff = "\n".join(difflib.unified_diff(a, b, label, f"eco-test --target {target}", lineterm=""))
    if r.problems:
        r.diff += f"\n--- eco-test stderr (tail) ---\n{eco.err[-2000:]}"
    return r


def compare_eco_only(args, work, name, src, code, count, target):
    r = Result(name)
    results = os.path.join(work, name, "results")
    # Run in place (the project's own elm-stuff/ is git-ignored), so the cached build is reused between targets.
    eco = run_eco_test(args, src, target, [], results)
    s = eco.summary()
    r.check(eco.code == code, f"exit {eco.code}, expected {code}")
    r.check(s.get("results") == count, f"results {s.get('results')}, expected {count}")
    r.check(s.get("passed") == count, f"passed {s.get('passed')}, expected {count}")
    r.note = f"eco-test {eco.seconds:.1f} s, {s.get('passed')}/{s.get('results')} passed"
    if r.problems:
        r.diff = f"--- eco-test stdout ---\n{eco.out[-3000:]}\n--- eco-test stderr ---\n{eco.err[-3000:]}"
    return r


# ---------- Golden files (step 1) ----------


def record_golden(args, filters):
    """elm-test-rs's output with each reporter, and eco-test's JS worker files, for 11's replay tests."""
    base = "/tmp/eco-test-golden"
    for name, cfg in projects():
        if not cfg.get("golden") or not selected(name, filters):
            continue
        src = os.path.join(HERE, name)
        stock_dir = os.path.join(base, name, "stock")
        eco_dir = os.path.join(base, name, "eco")
        copy_project(src, stock_dir, cfg, "stock")
        copy_project(src, eco_dir, cfg, "eco")
        out_dir = os.path.join(GOLDEN, name)
        shutil.rmtree(out_dir, ignore_errors=True)
        os.makedirs(os.path.join(out_dir, "elm-test-rs"))
        meta = {"project": f"eco-test/tests/compat/{name}", "seed": int(SEED), "fuzz": int(FUZZ), "workers": 1,
                "exitCode": None}
        for file_name, report, env in GOLDEN_REPORTS:
            stock = run_elm_test_rs(args, stock_dir, [], report=report, workers="1", env=env)
            with open(os.path.join(out_dir, "elm-test-rs", file_name + ".out"), "w", encoding="utf-8") as f:
                f.write(stock.out)
            meta["exitCode"] = stock.code
            results = os.path.join(base, name, "results-" + file_name)
            shutil.rmtree(results, ignore_errors=True)
            eco = run_eco_test(args, eco_dir, "js", [], results, report=report, workers="1", env=env,
                               more=["--record-all"])
            if eco.code not in (0, 2):
                print(f"FAIL golden {name} {file_name}: eco-test exit {eco.code}\n{eco.err[-2000:]}")
                return 1
            rec = os.path.join(out_dir, "recorded", file_name)
            os.makedirs(rec)
            shutil.copy(os.path.join(results, "worker-0.0.results"), os.path.join(rec, "worker.results"))
            shutil.copy(os.path.join(results, "worker-0.0.log"), os.path.join(rec, "worker.log"))
            s = eco.summary()
            with open(os.path.join(rec, "ready.txt"), "w") as f:
                f.write(f'{s["count"]} {{"kind":"{s["kind"]}","plain":{s["count"]},"suites":[]}}\n')
            # The worker's setup logs (Debug.log at the top level), written to its stderr before `ready`.
            with open(os.path.join(results, "worker-0.0.stderr"), encoding="utf-8", errors="replace") as f:
                setup = f.read()
            if setup:
                with open(os.path.join(rec, "setup.txt"), "w", encoding="utf-8") as f:
                    f.write(setup)
            print(f"     golden {name} {file_name}: elm-test-rs exit {stock.code}, eco-test exit {eco.code}")
        meta["paths"] = [os.path.join(stock_dir, "tests", t) for t in sorted(os.listdir(os.path.join(stock_dir, "tests")))]
        with open(os.path.join(out_dir, "meta.json"), "w") as f:
            json.dump(meta, f, indent=4)
            f.write("\n")
    return 0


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
    ap.add_argument("--record-golden", action="store_true")
    ap.add_argument("--write-expected", action="store_true")
    args = ap.parse_args()
    b = os.path.abspath(args.build)
    args.compiler = args.compiler or os.path.join(b, "compiler", "build-kernel", "bin", "eco")
    args.eco_test = args.eco_test or os.path.join(b, "eco-test", "eco-test")
    args.elm_test_rs = args.elm_test_rs or os.path.join(b, "toolchain", "bin", "elm-test-rs")
    args.elm = args.elm or os.path.join(b, "toolchain", "bin", "elm")
    filters = [f for f in args.filter.split(",") if f]

    if args.record_golden:
        return record_golden(args, filters)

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
    for name, src, code, count in ECO_ONLY:
        if not selected(name, filters):
            continue
        try:
            r = compare_eco_only(args, work, name, src, code, count, args.target)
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
