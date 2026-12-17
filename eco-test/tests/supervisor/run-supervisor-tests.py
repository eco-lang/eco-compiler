#!/usr/bin/env python3
"""The supervisor against real workers (plan 11, "Crash handling tested with real workers").

Runs the real eco-test binary on tests/supervisor/project (copied to a fresh directory under /tmp), with
stage1-eco.sh as its compiler (Stage 1 + eco-boot-native / eco-jvmc: no bootstrap needed), and checks exit codes,
summary.json, records.jsonl and the report for:

  crash      a test that calls Debug.todo (blamed, reported, worker replaced)
  overflow   a test that overflows the stack
  timeout    a test that never ends, killed at --timeout
  all        the whole Crashes module on 2 workers with --timeout
  sigkill    a worker SIGKILLed from outside in the middle of 10^7 tests: every id still gets a result
  sigint     Ctrl-C (SIGINT to the process group) during 10^7 tests: exit 1, "interrupted", no orphan worker
  sigterm    SIGTERM to eco-test alone: it kills its workers, exit 1, no orphan worker
  hangint    Ctrl-C while every worker is stuck in a test: exit 1, no crash reported, no orphan

    run-supervisor-tests.py [--build build] [--targets native,js,jvm] [--only NAME,...]

Prints one PASS/FAIL line per case and a total; exits 1 when any failed.
"""

import argparse
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))


class Case:
    def __init__(self, target, name):
        self.target = target
        self.name = name
        self.problems = []

    def check(self, cond, what):
        if not cond:
            self.problems.append(what)
        return cond


def runner_processes(work):
    """Pids of live processes whose command line mentions the work directory's built runner."""
    pids = []
    marker = os.path.join(work, "elm-stuff", "eco-test", "bin", "runner")
    for entry in os.listdir("/proc"):
        if not entry.isdigit() or int(entry) == os.getpid():
            continue
        try:
            with open(f"/proc/{entry}/cmdline", "rb") as f:
                cmd = f.read().decode("utf-8", "replace")
            with open(f"/proc/{entry}/stat") as f:
                state = f.read().rsplit(")", 1)[1].split()[0]
        except OSError:
            continue
        if marker in cmd and state != "Z":
            pids.append(int(entry))
    return pids


class Runner:
    def __init__(self, args, target, work):
        self.args = args
        self.target = target
        self.work = work
        self.eco_test = os.path.join(args.build, "eco-test", "eco-test")
        self.counter = 0

    def command(self, extra, results):
        base = [self.eco_test, "--compiler", os.path.join(HERE, "stage1-eco.sh"), "--target", self.target]
        if extra[:1] == ["make"]:
            return base + extra
        return base + ["--seed", "7", "--keep-results", "--results-dir", results] + extra

    def results_dir(self, name):
        self.counter += 1
        return os.path.join(self.work, "results", f"{name}-{self.counter}")

    def run(self, name, extra, timeout=600):
        results = self.results_dir(name)
        start = time.monotonic()
        p = subprocess.run(self.command(extra, results), cwd=self.work, capture_output=True, timeout=timeout,
                           env=self.env())
        return p.returncode, p.stdout.decode("utf-8", "replace"), p.stderr.decode("utf-8", "replace"), \
            results, time.monotonic() - start

    def env(self):
        env = dict(os.environ)
        env.pop("NO_COLOR", None)
        return env

    def start(self, name, extra):
        results = self.results_dir(name)
        out = open(os.path.join(self.work, f"{name}.out"), "wb")
        err = open(os.path.join(self.work, f"{name}.err"), "wb")
        p = subprocess.Popen(self.command(extra, results), cwd=self.work, stdout=out, stderr=err,
                             start_new_session=True, env=self.env())
        return p, results, out, err

    def finish(self, name, p, out, err, timeout=120):
        try:
            p.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            os.killpg(p.pid, signal.SIGKILL)
            p.wait()
        out.close()
        err.close()
        with open(os.path.join(self.work, f"{name}.out"), encoding="utf-8", errors="replace") as f:
            o = f.read()
        with open(os.path.join(self.work, f"{name}.err"), encoding="utf-8", errors="replace") as f:
            e = f.read()
        return p.returncode, o, e


def summary(results):
    try:
        with open(os.path.join(results, "summary.json")) as f:
            return json.load(f)
    except OSError:
        return {}


def records(results):
    try:
        with open(os.path.join(results, "records.jsonl")) as f:
            return [json.loads(line) for line in f if line.strip()]
    except OSError:
        return []


def wait_for_workers(r, results, at_least, timeout=120):
    """Waits until `at_least` workers have started running tests (their result files are growing)."""
    deadline = time.monotonic() + timeout
    seen = None  # When `at_least` workers were first seen: a worker stuck in its first test writes no result.
    while time.monotonic() < deadline:
        pids = runner_processes(r.work)
        if len(pids) >= at_least and os.path.isdir(results):
            seen = seen or time.monotonic()
            sizes = [os.path.getsize(os.path.join(results, n)) for n in os.listdir(results)
                     if n.endswith(".results")]
            if sum(1 for s in sizes if s > 0) >= 1 or time.monotonic() - seen > 2:
                return pids
        time.sleep(0.05)
    return runner_processes(r.work)


def no_orphans(c, r):
    time.sleep(0.5)
    left = runner_processes(r.work)
    c.check(not left, f"orphan workers left: {left}")
    for pid in left:
        try:
            os.kill(pid, signal.SIGKILL)
        except OSError:
            pass


def case_crash(c, r):
    code, out, err, res, _ = r.run("crash", ["--filter", "crash with", "tests/Crashes.elm"])
    s = summary(res)
    c.check(code == 2, f"exit {code}")
    if r.target in ("js", "jvm"):
        # On JS and the JVM, Debug.todo throws and elm-explorations/test catches it: the test fails, as under
        # elm-test-rs, and the worker lives. Only a native Debug.todo ends the process.
        c.check(s.get("crashed") == 0 and s.get("failed") == 1, f"summary {s}")
        c.check("This test failed because it threw an exception" in out and "boom in the test" in out,
                "no exception failure in the report")
        return out
    c.check(s.get("crashed") == 1, f"crashed {s.get('crashed')}")
    c.check(s.get("results") == 1, f"results {s.get('results')}")
    recs = records(res)
    c.check(len(recs) == 1 and recs[0].get("crash") is not None, f"records {recs}")
    if recs and recs[0].get("crash"):
        c.check(recs[0]["crash"]["kind"] == "debugTodo", f"crash kind {recs[0]['crash']}")
        c.check(recs[0]["labels"] == ["crash with Debug.todo", "Crashes"], f"labels {recs[0]['labels']}")
    c.check("✗ crash with Debug.todo" in out, "no crash entry in the report")
    c.check("boom in the test" in out, "the crash message is not in the report")
    return out


def case_overflow(c, r):
    code, out, err, res, secs = r.run("overflow", ["--filter", "overflow", "tests/Crashes.elm"])
    s = summary(res)
    c.check(code == 2, f"exit {code}")
    c.check(s.get("results") == 1 and s.get("failed") == 1, f"summary {s}")
    c.check("✗ overflow the stack" in out, "no overflow entry in the report")
    return out


def case_timeout(c, r):
    code, out, err, res, secs = r.run("timeout", ["--filter", "hang", "--timeout", "2", "tests/Crashes.elm"])
    s = summary(res)
    c.check(code == 2, f"exit {code}")
    c.check(s.get("timedOut") == 1, f"timedOut {s.get('timedOut')}")
    c.check(s.get("crashed") == 0, f"crashed {s.get('crashed')}")
    c.check("timed out after 2 s" in out, "no timeout message in the report")
    recs = records(res)
    c.check(len(recs) == 1 and recs[0].get("crash", {}).get("kind") == "timeout", f"records {recs}")
    c.check(s.get("wallMs", 0) < 30000, f"wall {s.get('wallMs')} ms")
    return out


def case_all(c, r):
    code, out, err, res, secs = r.run("all", ["--workers", "2", "--timeout", "3", "tests/Crashes.elm"])
    s = summary(res)
    c.check(code == 2, f"exit {code}")
    c.check(s.get("results") == 7, f"results {s.get('results')}")
    c.check(s.get("passed") == 3, f"passed {s.get('passed')}")
    c.check(s.get("failed") == 4, f"failed {s.get('failed')}")
    c.check(s.get("timedOut") == 1, f"timedOut {s.get('timedOut')}")
    for name in ["crash with Debug.todo", "overflow the stack", "fails normally", "hang forever"]:
        c.check(f"✗ {name}" in out, f"no entry for {name}")
    return out


def case_sigkill(c, r):
    p, res, o, e = r.start("sigkill", ["--workers", "4", "tests/Big.elm"])
    pids = wait_for_workers(r, res, 4)
    c.check(len(pids) >= 1, "no worker seen")
    if pids:
        time.sleep(0.3)
        os.kill(pids[0], signal.SIGKILL)
    code, out, err = r.finish("sigkill", p, o, e, timeout=600)
    s = summary(res)
    c.check(s.get("results") == 10000000, f"results {s.get('results')}")
    c.check(s.get("replacements", 0) >= 1, f"replacements {s.get('replacements')}")
    if s.get("crashed") == 1:
        c.check(code == 2, f"exit {code} after a blamed kill")
        recs = records(res)
        c.check(len(recs) == 1 and recs[0]["crash"]["kind"] == "killed", f"records {recs}")
        c.check("killed (SIGKILL" in out, "no killed message")
    else:
        c.check(code == 0 and s.get("passed") == 10000000, f"exit {code}, summary {s}")
    no_orphans(c, r)
    return f"crashed={s.get('crashed')} exit={code}"


def case_interrupt(c, r, name, extra, group, sig, wait_workers):
    p, res, o, e = r.start(name, extra)
    pids = wait_for_workers(r, res, wait_workers)
    c.check(len(pids) >= 1, "no worker seen")
    time.sleep(0.5)
    t0 = time.monotonic()
    if group:
        os.killpg(p.pid, sig)
    else:
        os.kill(p.pid, sig)
    code, out, err = r.finish(name, p, o, e, timeout=60)
    took = time.monotonic() - t0
    c.check(code == 1, f"exit {code}")
    c.check("eco-test: interrupted" in err, f"no 'interrupted' on stderr: {err[-500:]}")
    c.check(took < 10, f"took {took:.1f} s to stop")
    s = summary(res)
    c.check(s.get("crashed", 0) == 0 and s.get("timedOut", 0) == 0, f"crashes reported: {s}")
    c.check("✗" not in out, "a crash entry was printed")
    no_orphans(c, r)
    return f"stopped in {took:.2f} s"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default=os.path.join(ROOT, "build"))
    ap.add_argument("--targets", default="native,js,jvm")
    ap.add_argument("--only", default="")
    args = ap.parse_args()
    args.build = os.path.abspath(args.build)
    only = set(filter(None, args.only.split(",")))

    cases = [
        ("crash", case_crash),
        ("overflow", case_overflow),
        ("timeout", case_timeout),
        ("all", case_all),
        ("sigkill", case_sigkill),
        ("sigint", lambda c, r: case_interrupt(c, r, "sigint", ["--workers", "2", "tests/Big.elm"], True,
                                               signal.SIGINT, 2)),
        ("sigterm", lambda c, r: case_interrupt(c, r, "sigterm", ["--workers", "2", "tests/Big.elm"], False,
                                                signal.SIGTERM, 2)),
        ("hangint", lambda c, r: case_interrupt(c, r, "hangint", ["--workers", "2", "--filter", "hang",
                                                                  "tests/Crashes.elm"], True, signal.SIGINT, 1)),
    ]
    passed = failed = 0
    for target in args.targets.split(","):
        work = tempfile.mkdtemp(prefix=f"eco-supervisor-{target}-", dir="/tmp")
        shutil.copytree(os.path.join(HERE, "project"), work, dirs_exist_ok=True)
        r = Runner(args, target, work)
        # Build once, so that the cases measure running (each eco-test run rebuilds incrementally).
        code, out, err, _, secs = r.run("make", ["make"])
        if code != 0:
            print(f"FAIL {target}: make (exit {code})\n{err[-3000:]}")
            failed += 1
            continue
        print(f"     {target}: runner built in {secs:.1f} s ({work})")
        for name, fn in cases:
            if only and name not in only:
                continue
            c = Case(target, name)
            try:
                note = fn(c, r)
            except Exception as ex:  # A harness error is a failure of the case.
                c.problems.append(f"exception {ex!r}")
                note = ""
            if c.problems:
                failed += 1
                print(f"FAIL {target} {name}: " + "; ".join(c.problems))
            else:
                passed += 1
                extra = f" ({note})" if isinstance(note, str) and len(note) < 80 else ""
                print(f"PASS {target} {name}{extra}")
            sys.stdout.flush()
    print(f"\nrun-supervisor-tests: {passed} passed, {failed} failed")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
