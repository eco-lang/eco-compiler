#!/usr/bin/env python3
"""run-worker-tests.py: builds the worker fixtures of eco-test/tests/worker/project on one backend and drives each
with drive.py, checking what the worker reported (plans/eco-0.3.0-elm-explorations-10-eco-test-package-and-
worker.md, Tests: the worker proven on native, JVM and JS without plan 11's supervisor).

    run-worker-tests.py --backend native|jvm|js [--work DIR] [--only Basic,Only,...] [--keep]

Builds (from the repository's build tree, no bootstrap; the commands are printed with --verbose):
  native  Stage 1 `make --optimize --debug --output=X.mlir`, then build/runtime/src/codegen/eco-boot-native X.mlir -o X
  jvm     Stage 1 `make --optimize --debug --config=<test/jvm/eco-jvm-profile.json> --output=X.mlir`, then
          build/runtime/src/codegen/jvm/eco-jvmc X.mlir -o X.jar; run with java -cp eco-runtime.jar:X.jar
          eco.program.Main
  js      Stage 1 `make --output=X.js` (dev mode, ruling M13); run with node run-js.js X.js
Every build passes --local-package eco/test=eco-test/package.

Prints one line per check and a summary; exits 1 when any check failed, 2 when a fixture did not build.
"""

import argparse
import json
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", "..", ".."))
BUILD = os.path.join(ROOT, "build")
GUIDA = os.path.join(BUILD, "compiler", "build-xhr", "bin", "guida.js")
STAGE1 = os.path.join(ROOT, "compiler", "bin", "index.js")
PACKAGE = os.path.join(ROOT, "eco-test", "package")
JAVA = os.path.join(BUILD, "toolchain", "jdk", "bin", "java")
RUNTIME_JAR = os.path.join(BUILD, "jvm", "eco-runtime.jar")

FIXTURES = ["Basic", "Only", "DupPlain", "DupMixed", "Empty", "CrashBuild", "CrashRun", "Overflow", "HundredK",
            "Million"]


class Checks:
    def __init__(self):
        self.failed = []
        self.passed = 0

    def check(self, fixture, ok, what):
        if ok:
            self.passed += 1
            print("  ok    %s: %s" % (fixture, what))
        else:
            self.failed.append("%s: %s" % (fixture, what))
            print("  FAIL  %s: %s" % (fixture, what))


def run(cmd, log, cwd, env=None):
    with open(log, "ab") as f:
        f.write(("$ " + " ".join(cmd) + "\n").encode())
        f.flush()
        return subprocess.run(cmd, cwd=cwd, stdout=f, stderr=subprocess.STDOUT, env=env).returncode


def build(backend, work, mod, verbose):
    env = dict(os.environ, GUIDA_JS_PATH=GUIDA)
    log = os.path.join(work, "build-%s.log" % mod)
    if os.path.exists(log):
        os.remove(log)
    local = "--local-package", "eco/test=" + PACKAGE
    if backend == "native":
        steps = [["node", STAGE1, "make", "src/%s.elm" % mod, "--optimize", "--debug", "--output=%s.mlir" % mod, *local],
                 [os.path.join(BUILD, "runtime", "src", "codegen", "eco-boot-native"), "%s.mlir" % mod, "-o", mod]]
    elif backend == "jvm":
        shutil.copy(os.path.join(ROOT, "test", "jvm", "eco-jvm-profile.json"), os.path.join(work, "jvm-profile.json"))
        steps = [["node", STAGE1, "make", "src/%s.elm" % mod, "--optimize", "--debug", "--config=jvm-profile.json",
                  "--output=%s.mlir" % mod, *local],
                 [os.path.join(BUILD, "runtime", "src", "codegen", "jvm", "eco-jvmc"), "%s.mlir" % mod, "-o",
                  "%s.jar" % mod]]
    else:
        steps = [["node", STAGE1, "make", "src/%s.elm" % mod, "--output=%s.js" % mod, *local]]
    for s in steps:
        if verbose:
            print("    $ (cd %s; %s)" % (work, " ".join(s)))
        if run(s, log, work, env) != 0:
            with open(log, "rb") as f:
                sys.stdout.write(f.read()[-3000:].decode("utf-8", "replace"))
            return False
    return True


def worker_cmd(backend, work, mod):
    if backend == "native":
        return [os.path.join(work, mod)]
    if backend == "jvm":
        return [JAVA, "-Xverify:all", "-XX:+UseSerialGC", "-cp",
                RUNTIME_JAR + os.pathsep + os.path.join(work, mod + ".jar"), "eco.program.Main"]
    # The large suites run under a small V8 old space: they finish only if the live heap stays bounded (V8 grows its
    # heap with the allocation rate, so peak RSS alone says less on JS).
    cap = ["--max-old-space-size=32"] if mod in ("HundredK", "Million") else []
    return ["node", *cap, os.path.join(HERE, "run-js.js"), os.path.join(work, mod + ".js")]


def drive(backend, work, mod, name, *opts):
    cmd = [sys.executable, os.path.join(HERE, "drive.py"), "--dir", os.path.join(work, "r-" + name), *opts, "--",
           *worker_cmd(backend, work, mod)]
    p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        out = json.loads(p.stdout)
    except ValueError:
        out = {"errors": ["drive.py printed no JSON: " + p.stderr.decode("utf-8", "replace")[-1000:]]}
    out["_rc"] = p.returncode
    with open(os.path.join(work, name + ".json"), "w") as f:
        json.dump(out, f, indent=1)
    return out


def descriptions(rec):
    return " ".join(f.get("description", "") for f in rec.get("failures", []))


def check_fixture(backend, work, mod, c):
    if mod == "Basic":
        d = drive(backend, work, mod, mod, "--records")
        c.check(mod, d["_rc"] == 0 and d["exit"] == 0 and not d["errors"], "protocol followed, exit 0 (%s)" % d["errors"])
        t = d["ready"]["table"]
        c.check(mod, d["ready"]["count"] == 16 and t["kind"] == "Skipping" and t["plain"] == 6,
                "ready 16, Skipping, 6 plain")
        c.check(mod, [(s["name"], s["first"], s["size"], s["queued"]) for s in t["suites"]] ==
                [("squares", 6, 5, True), ("odd", 11, 4, True), ("none", 15, 1, True)],
                "suite table (an empty suite counts 1)")
        c.check(mod, [x[0] for x in d["done"]] == [6, 11, 15, 16], "one done per range")
        k = d["counts"]
        c.check(mod, (k["pass"], k["fail"], k["todo"], k["records"], k["rangeResults"]) == (10, 5, 1, 6, 16),
                "10 pass, 5 fail, 1 todo, 6 records, 16 results (%r)" % k)
        recs = {tuple(r["labels"]): r for r in d["records"]}
        c.check(mod, "Expect.equal" in descriptions(recs.get(("fails", "plain"), {})), "a failing test's record")
        fz = recs.get(("fuzz fails", "plain"), {})
        c.check(mod, fz.get("failures") and fz["failures"][0].get("given") is not None, "a fuzz failure names its input")
        c.check(mod, recs.get(("plain",), {}).get("status") == "todo", "Test.todo is a todo record")
        c.check(mod, "no tests in it" in descriptions(recs.get((), {})), "a size-0 suite fails as Test.concat []")
        c.check(mod, ("is odd", "odd #0") in recs and ("is odd", "odd #2") in recs, "indexed labels '<name> #<i>'")
        log = open(os.path.join(work, "r-Basic", "log-0.txt"), "rb").read()
        c.check(mod, log == b"seen: 1\n", "Debug.log captured into the log file (%r)" % log)
        c.check(mod, d["slot"]["phase"] == "idle" and d["slot"]["testsStarted"] == 16, "slot idle, 16 started")

        d = drive(backend, work, mod, "Basic-labels", "--eof", "--commands",
                  "labels 1;labels 7;labels 15;resume 4 0;run 6 8")
        c.check(mod, not d["errors"] and [x[0] for x in d["done"]] == [1, 7, 15, 5, 8],
                "labels/resume/run, end of input (%r)" % d["errors"])
        c.check(mod, d["labels"] == [{"id": 1, "labels": [["fails", "plain"]]},
                                     {"id": 7, "labels": [["non-negative", "squares #1"]]},
                                     {"id": 15, "labels": [[]]}], "labels frames")
        d = drive(backend, work, mod, "Basic-filter", "--filter", "odd")
        k = d["counts"]
        c.check(mod, not d["errors"] and d["ready"]["table"]["plain"] == 0 and k["filtered"] == 6 and
                k["rangeResults"] == 4 and k["fail"] == 2, "--filter odd: 6 ids filtered, 4 run (%r)" % k)
    elif mod == "Only":
        d = drive(backend, work, mod, mod)
        t = d["ready"]["table"]
        c.check(mod, not d["errors"] and t["kind"] == "Only" and t["plain"] == 1 and not t["suites"][0]["queued"],
                "Only: 1 plain test, the suite not queued")
        c.check(mod, d["counts"]["pass"] == 1 and d["counts"]["records"] == 0, "the only test passes")
    elif mod in ("DupPlain", "DupMixed"):
        d = drive(backend, work, mod, mod, "--records")
        c.check(mod, not d["errors"] and d["ready"]["count"] == 1 and d["counts"]["fail"] == 1,
                "one failing id replaces the root")
        desc = descriptions(d["records"][0]) if d.get("records") else ""
        names = ["same"] if mod == "DupPlain" else ["sq #1", "twice #0", "twice #1"]
        c.check(mod, all("multiple tests named '%s'" % n in desc for n in names), "names %s" % names)
    elif mod == "Empty":
        d = drive(backend, work, mod, mod)
        c.check(mod, not d["errors"] and d["exit"] == 0 and d["ready"]["count"] == 0 and d["done"] == [],
                "no tests: ready 0, exit 0")
    elif mod == "CrashBuild":
        d = drive(backend, work, mod, mod, "--expect-crash")
        s = d.get("slot", {})
        c.check(mod, not d["errors"] and (d["exit"] not in (0, None) or d.get("signal") is not None), "the worker dies")
        c.check(mod, (s.get("id"), s.get("sub"), s.get("phase")) == (3, -1, "building"),
                "slot names id 3, building (%r)" % s)
        c.check(mod, d["counts"]["pass"] == 3, "the results before the crash were flushed")
        c.check(mod, "cannot build test 3" in d.get("stderrTail", ""), "the crash message is on stderr")
    elif mod == "CrashRun":
        if backend == "native":
            d = drive(backend, work, mod, mod, "--expect-crash", "--records")
            s = d.get("slot", {})
            c.check(mod, not d["errors"], "the worker dies holding the command")
            c.check(mod, (s.get("id"), s.get("sub"), s.get("phase")) == (2, 0, "running"),
                    "slot names id 2, sub 0, running (%r)" % s)
            c.check(mod, d["counts"]["pass"] == 1 and d["counts"]["records"] == 1, "earlier results flushed")
            log = open(os.path.join(work, "r-CrashRun", "log-0.txt"), "rb").read()
            c.check(mod, log == b"before: 1\n", "the crashing test's partial log flushed (%r)" % log)
        else:
            # JS and JVM: elm-explorations/test's runThunk catches the crash (as elm-test-rs on node does).
            d = drive(backend, work, mod, mod, "--records")
            recs = {tuple(r["labels"]): r for r in d.get("records", [])}
            three = recs.get(("three",), {})
            c.check(mod, not d["errors"] and d["counts"]["pass"] == 2 and d["counts"]["fail"] == 2,
                    "the crash is the test's failure")
            c.check(mod, "threw an exception" in descriptions(three) and three.get("logs") == ["before: 1\n"],
                    "its record has the message and the log")
    elif mod == "Overflow":
        if backend == "native":
            d = drive(backend, work, mod, mod, "--expect-crash")
            s = d.get("slot", {})
            c.check(mod, not d["errors"] and d.get("signal") is not None, "the worker dies on a signal")
            c.check(mod, (s.get("id"), s.get("phase")) == (1, "running"), "slot names id 1, running (%r)" % s)
        else:
            d = drive(backend, work, mod, mod, "--records")
            c.check(mod, not d["errors"] and d["counts"]["pass"] == 2 and d["counts"]["fail"] == 1,
                    "the overflow is the test's failure, the rest runs (%r)" % d["errors"])
            if backend == "jvm":
                c.check(mod, len(d.get("retired", [])) == 1 and [w["exit"] for w in d["workers"]] == [0, 0],
                        "the worker retired after the overflow (ruling M1) and a replacement finished")
    elif mod in ("HundredK", "Million"):
        n = 100000 if mod == "HundredK" else 1000000
        d = drive(backend, work, mod, mod, "--chunk", "100000")
        c.check(mod, not d["errors"] and d["counts"]["pass"] == n and d["counts"]["passRunFrames"] == n // 100000,
                "%d passes in %d PassRun frames" % (n, n // 100000))
        c.check(mod, os.path.getsize(os.path.join(work, "r-" + mod, "results-0.bin")) == 448 * (n // 100000),
                "result file: 448 bytes per command")
        print("        %s: %.2f s, peak RSS %d KiB" % (mod, d["seconds"], d["maxrssKiB"]))
        return d["maxrssKiB"]
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--backend", required=True, choices=["native", "jvm", "js"])
    ap.add_argument("--work", default=None)
    ap.add_argument("--only", default=None)
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()
    work = args.work or "/tmp/eco-test-worker-%s" % args.backend
    os.makedirs(work, exist_ok=True)
    for name in ("src", "elm.json"):
        p = os.path.join(work, name)
        if os.path.isdir(p):
            shutil.rmtree(p)
        elif os.path.exists(p):
            os.remove(p)
    shutil.copytree(os.path.join(HERE, "project", "src"), os.path.join(work, "src"))
    shutil.copy(os.path.join(HERE, "project", "elm.json"), os.path.join(work, "elm.json"))
    fixtures = args.only.split(",") if args.only else FIXTURES
    c = Checks()
    rss = {}
    for mod in fixtures:
        print("%s (%s)" % (mod, args.backend))
        if not build(args.backend, work, mod, args.verbose):
            print("run-worker-tests: %s did not build" % mod)
            return 2
        r = check_fixture(args.backend, work, mod, c)
        if r is not None:
            rss[mod] = r
    if "HundredK" in rss and "Million" in rss:
        limit = 2.0 if args.backend == "js" else 1.25
        c.check("Million", rss["Million"] <= rss["HundredK"] * limit,
                "peak RSS does not grow with the count (%d KiB for 10^5, %d KiB for 10^6)"
                % (rss["HundredK"], rss["Million"]))
    print("run-worker-tests (%s): %d checks passed, %d failed" % (args.backend, c.passed, len(c.failed)))
    for f in c.failed:
        print("  FAILED " + f)
    return 1 if c.failed else 0


if __name__ == "__main__":
    sys.exit(main())
