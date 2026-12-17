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
  reports    the report fixture (eco-test/tests/unit/fixture) with every report: each test once with its outcome,
             JSON lines and exercism JSON that parse, JUnit that is well-formed XML, the console's totals and
             failures (facts, not bytes: elm-test-rs is the reference for outcomes and fields, not for layout)

    run-supervisor-tests.py [--build build] [--targets native,js,jvm] [--only NAME,...]

Prints one PASS/FAIL line per case and a total; exits 1 when any failed.
"""

import argparse
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
FIXTURE = os.path.join(HERE, "..", "unit", "fixture")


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

    def run(self, name, extra, timeout=600, cwd=None):
        results = self.results_dir(name)
        start = time.monotonic()
        p = subprocess.run(self.command(extra, results), cwd=cwd or self.work, capture_output=True, timeout=timeout,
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


# The report fixture's tests: (labels outermost first, outcome, text its console failure shows, Debug.log text).
FIXTURE_TESTS = [
    (["Fixture", "passes"], "pass", None, None),
    (["Fixture", "fails on equality"], "fail", "Expect.equal", None),
    (["Fixture", "fails with a message"], "fail", 'a custom "quoted" message', None),
    (["Fixture", "logs then fails"], "fail", "Expect.equal", "the value: 6"),
    (["Fixture", "logs then passes"], "pass", None, None),
    (["Fixture"], "todo", "write this test", None),
    (["Fixture", "nested", "inner passes"], "pass", None, None),
    (["Fixture", "nested", "inner fails <xml> & 'quotes'"], "fail", "Expect.lessThan", None),
    (["Fixture", "nested", "deeper", "deepest passes"], "pass", None, None),
    (["Fixture", "fuzz passes"], "pass", None, None),
    (["Fixture", "fuzz fails on every input"], "fail", "Expect.lessThan", None),
    (["Fixture", "list differs"], "fail", "Expect.equalLists", None),
    (["Fixture", "ünïcödé → label 🎉"], "pass", None, None),
]


def fixture_count(status):
    return sum(1 for t in FIXTURE_TESTS if t[1] == status)


def check_json_report(c, out):
    events = []
    for n, line in enumerate(out.splitlines(), 1):
        try:
            events.append(json.loads(line))
        except ValueError:
            c.problems.append(f"json: line {n} is not JSON: {line[:200]}")
    if len(events) < 2:
        c.problems.append("json: fewer than two events")
        return
    c.check(events[0].get("event") == "runStart" and events[0].get("testCount") == str(len(FIXTURE_TESTS)),
            f"json: first event {events[0]}")
    end = events[-1]
    c.check(end.get("event") == "runComplete" and end.get("passed") == str(fixture_count("pass")) and
            end.get("failed") == str(fixture_count("fail")) and end.get("autoFail") is None, f"json: last event {end}")
    seen = {}
    for ev in events[1:-1]:
        c.check(ev.get("event") == "testCompleted", f"json: event {ev.get('event')}")
        for field, kind in (("status", str), ("labels", list), ("failures", list), ("distributionReports", list),
                            ("duration", str)):
            c.check(isinstance(ev.get(field), kind), f"json: {field} of {ev.get('labels')}")
        seen.setdefault(" > ".join(ev.get("labels") or []), []).append(ev.get("status"))
    for labels, status, _, _ in FIXTURE_TESTS:
        got = seen.get(" > ".join(labels))
        c.check(got == [status], f"json: {labels} reported as {got}, expected [{status}]")


def check_junit_report(c, out):
    try:
        suite = ET.fromstring(out.encode("utf-8"))
    except ET.ParseError as e:
        c.problems.append(f"junit: not well-formed XML: {e}")
        return
    c.check(suite.tag == "testsuite" and suite.get("tests") == str(len(FIXTURE_TESTS)) and
            suite.get("failures") == str(fixture_count("fail")), f"junit: testsuite {suite.attrib}")
    cases = {}
    for tc in suite.findall("testcase"):
        key = " > ".join(x for x in (tc.get("classname"), tc.get("name")) if x)
        cases.setdefault(key, []).append(tc)
    c.check(len(suite.findall("testcase")) == len(FIXTURE_TESTS), "junit: testcase count")
    for labels, status, text, log in FIXTURE_TESTS:
        found = cases.get(" > ".join(labels), [])
        if not c.check(len(found) == 1, f"junit: no single testcase for {labels}"):
            continue
        failures = found[0].findall("failure")
        c.check(len(failures) == (0 if status == "pass" else 1), f"junit: failures of {labels}: {len(failures)}")
        if text and '"' in text:
            c.check(any(text in (f.get("message") or "") for f in failures), f"junit: message of {labels}")
        if log:
            c.check(log in (found[0].get("system-out") or ""), f"junit: system-out of {labels}")


def check_exercism_report(c, out):
    try:
        doc = json.loads(out)
    except ValueError as e:
        c.problems.append(f"exercism: not JSON: {e}")
        return
    c.check(doc.get("version") == 3 and doc.get("status") == "fail", f"exercism: version/status {doc.get('status')}")
    tests = doc.get("tests") or []
    c.check(len(tests) == len(FIXTURE_TESTS), f"exercism: {len(tests)} tests")
    by_name = {}
    for t in tests:
        c.check(all(k in t for k in ("name", "task_id", "status", "message", "output", "test_code")),
                f"exercism: fields of {t.get('name')}")
        by_name.setdefault(t.get("name"), []).append(t)
    for labels, status, text, log in FIXTURE_TESTS:
        found = by_name.get(" > ".join(labels[1:]), [])
        if not c.check(len(found) == 1, f"exercism: no single entry for {labels}"):
            continue
        t = found[0]
        c.check(t.get("status") == ("pass" if status == "pass" else "fail"), f"exercism: status of {labels}")
        if text:
            c.check(text in (t.get("message") or ""), f"exercism: message of {labels}")
        if log:
            c.check(log in (t.get("output") or ""), f"exercism: output of {labels}")


def console_count(out, word):
    found = re.findall(word + r":[^0-9\n]*([0-9]+)", out, re.IGNORECASE)
    return int(found[-1]) if found else None


def check_console_report(c, out, debug):
    c.check(console_count(out, "Passed") == fixture_count("pass"), f"console: Passed {console_count(out, 'Passed')}")
    c.check(console_count(out, "Failed") == fixture_count("fail"), f"console: Failed {console_count(out, 'Failed')}")
    if not debug:
        c.check(console_count(out, "Todo") == fixture_count("todo"), f"console: Todo {console_count(out, 'Todo')}")
    for labels, status, text, _ in FIXTURE_TESTS:
        if status == "pass":
            continue
        at = out.find(labels[-1])
        if c.check(at >= 0, f"console: {labels} not listed"):
            shown = text.replace('"', '\\"') if debug else text  # consoleDebug shows Debug.toString of strings
            c.check(text in out[at:] or shown in out[at:], f"console: no {text!r} after {labels[-1]}")


def case_reports(c, r):
    fixture = os.path.join(r.work, "fixture")
    shutil.copytree(FIXTURE, fixture, dirs_exist_ok=True, ignore=shutil.ignore_patterns("elm-stuff", "eco-stuff"))
    notes = []
    for report in ("console", "consoleDebug", "json", "junit", "exercism"):
        code, out, err, res, _ = r.run("reports-" + report, ["--report", report, "--fuzz", "100", "--workers", "2"],
                                       cwd=fixture)
        before = len(c.problems)
        c.check(code == 2, f"{report}: exit {code}: {err[-1500:]}")
        s = summary(res)
        c.check((s.get("passed"), s.get("failed"), s.get("todo"), s.get("results")) ==
                (fixture_count("pass"), fixture_count("fail"), fixture_count("todo"), len(FIXTURE_TESTS)),
                f"{report}: summary {s}")
        if report == "json":
            check_json_report(c, out)
        elif report == "junit":
            check_junit_report(c, out)
        elif report == "exercism":
            check_exercism_report(c, out)
        else:
            check_console_report(c, out, report == "consoleDebug")
        if len(c.problems) > before:
            path = os.path.join(r.work, f"reports-{report}.out")
            with open(path, "w", encoding="utf-8") as f:
                f.write(out)
            c.problems.append(f"{report} report kept in {path}")
        notes.append(report)
    return ", ".join(notes)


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
        ("reports", case_reports),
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
