#!/bin/sh
# The signal storm leg (SYS_013 MutatorSignalSafety; plans/eco-run-tiering-04-mutator-signals.md):
# the E2E programs that do input and output, and the eco-run host's own tests, with the program
# thread of every run signalled 10,000 times a second by the test hook ECO_TEST_SIGNAL_STORM_HZ
# (runtime/src/platform/ProgramStart.hpp). The handler is installed with the flags the tiering
# sampler uses, so a blocking call on the program thread that does not survive a signal shows up
# here as a failing test.
#
#   usage: run-signal-storm.sh <repo-root> <build-dir> <out-dir> [--with-eco-run-e2e]
#
# Legs, each once, each with its own folder <out-dir>/<leg>/ holding out.txt (the suite's output)
# and storm.txt (one line per run, written by the hook):
#   test-<family>   <build-dir>/test/test --filter <family>/ for the families eco-system, elm-http,
#                   elm-time and eco-kernel (STORM_FAMILIES replaces the list);
#   eco-run         the target run-eco-run-tests;
#   eco-run-e2e     only with --with-eco-run-e2e: the eco/system programs of the AOT corpus through
#                   the eco-run binary (TEST_FILTER=eco-system/ ECO_RUN_E2E_ENGINE=eco-run, target
#                   run-jit-run-e2e). It belongs with Gate B2.
#
# A leg passes when its suite passes and the storm reached its programs:
#   - no run was skipped (a line `<pid> skipped ...` means a foreign handler owned the signal);
#   - no run handled zero signals;
#   - in a test-<family> leg, every program the suite ran has a line of its own. The suite lists
#     its tests as `- <family>/<Name>.elm`; the line of a program is the one whose command line
#     names <family>/src/<Name>.elm. A test with a COMPILE-ERROR directive runs no program.
#   - in the eco-run legs, at least one run of the eco-run binary has a line.
# The checks are about correctness only: no rate and no time is compared.
#
# The build needs test hooks (the `build` and `dev` presets). ECO_SIGNAL_STORM_HZ changes the rate.
# Exits 0 when every leg passed, 1 otherwise, 2 on a usage error.
set -u

USAGE="usage: run-signal-storm.sh <repo-root> <build-dir> <out-dir> [--with-eco-run-e2e]"
ROOT=${1:?$USAGE}
BUILD=${2:?$USAGE}
OUT=${3:?$USAGE}
WITH_E2E=0
if [ $# -ge 4 ]; then
    if [ "$4" = "--with-eco-run-e2e" ]; then
        WITH_E2E=1
    else
        echo "$USAGE" >&2
        exit 2
    fi
fi
HZ=${ECO_SIGNAL_STORM_HZ:-10000}
FAMILIES=${STORM_FAMILIES:-"eco-system elm-http elm-time eco-kernel"}

[ -x "$BUILD/test/test" ] || { echo "run-signal-storm: $BUILD/test/test is not built" >&2; exit 2; }
rm -rf "$OUT"
mkdir -p "$OUT" || exit 2
OUT=$(cd "$OUT" && pwd)
# A storm of a caller's own would mix its report into ours.
unset ECO_TEST_SIGNAL_STORM_HZ ECO_TEST_SIGNAL_STORM_REPORT 2>/dev/null || true

# leg <name> <command...>: runs the command under the storm, with its report in <out-dir>/<name>.
leg() {
    name=$1
    shift
    mkdir -p "$OUT/$name"
    echo "run-signal-storm: leg $name"
    ECO_TEST_SIGNAL_STORM_HZ=$HZ ECO_TEST_SIGNAL_STORM_REPORT="$OUT/$name" "$@" >"$OUT/$name/out.txt" 2>&1
    echo $? >"$OUT/$name/rc"
}

for f in $FAMILIES; do
    leg "test-$f" "$BUILD/test/test" --filter "$f/"
done
leg eco-run cmake --build "$BUILD" --target run-eco-run-tests
if [ "$WITH_E2E" = 1 ]; then
    leg eco-run-e2e env TEST_FILTER=eco-system/ ECO_RUN_E2E_ENGINE=eco-run \
        cmake --build "$BUILD" --target run-jit-run-e2e
fi

python3 - "$BUILD" "$OUT" "$WITH_E2E" $FAMILIES <<'EOF'
import os, re, sys

build, out, with_e2e, families = sys.argv[1], sys.argv[2], sys.argv[3] == "1", sys.argv[4:]
ansi = re.compile(r"\x1b\[[0-9;]*m")
bad = False


def storm_lines(leg):
    """The report of a leg: (pid, sent, handled, skipped, argv) per run."""
    runs = []
    path = os.path.join(out, leg, "storm.txt")
    if not os.path.exists(path):
        return runs
    with open(path, errors="replace") as f:
        for line in f:
            line = line.rstrip("\n")
            m = re.match(r"(\d+) sent=(\d+) handled=(\d+) argv=(.*)$", line)
            if m:
                runs.append((int(m.group(1)), int(m.group(2)), int(m.group(3)), False, m.group(4)))
                continue
            m = re.match(r"(\d+) skipped argv=(.*)$", line)
            if m:
                runs.append((int(m.group(1)), 0, 0, True, m.group(2)))
                continue
            runs.append((0, 0, 0, True, "unreadable line: " + line))
    return runs


def common(leg):
    """The checks every leg shares; returns its runs and the problems found."""
    problems = []
    rc = open(os.path.join(out, leg, "rc")).read().strip()
    if rc != "0":
        problems.append("the suite failed (exit %s, see %s/out.txt)" % (rc, leg))
    runs = storm_lines(leg)
    for pid, sent, handled, skipped, argv in runs:
        if skipped:
            problems.append("a run was not stormed: " + argv[:200])
        elif handled == 0:
            problems.append("a run handled no signal (sent=%d): %s" % (sent, argv[:200]))
    return runs, problems


def report(leg, what, runs, problems):
    global bad
    sent = sum(r[1] for r in runs)
    handled = sum(r[2] for r in runs)
    print("%-18s %s  runs=%d sent=%d handled=%d  %s" %
          (leg, "FAIL" if problems else "ok  ", len(runs), sent, handled, what))
    for p in problems[:20]:
        print("    " + p)
    if len(problems) > 20:
        print("    ... and %d more" % (len(problems) - 20))
    bad = bad or bool(problems)


for fam in families:
    leg = "test-" + fam
    runs, problems = common(leg)
    text = ansi.sub("", open(os.path.join(out, leg, "out.txt"), errors="replace").read())
    tests = sorted(set(re.findall(r"^- (%s/[A-Za-z0-9_.-]+\.elm)\s*$" % re.escape(fam), text, re.M)))
    if not tests:
        problems.append("the filter %s/ selected no test" % fam)
    m = re.search(r"^Tests failed:\s*(\d+)", text, re.M)
    if not m or m.group(1) != "0" or "Result: PASSED" not in text:
        problems.append("the suite did not report success")
    programs = 0
    for t in tests:
        name = t.split("/", 1)[1]
        src = os.path.join(build, "test", fam, "src", name)
        try:
            if re.search(r"^-- COMPILE-ERROR", open(src, errors="replace").read(), re.M):
                continue
        except OSError:
            pass
        programs += 1
        needle = "/%s/src/%s " % (fam, name)
        if not any(needle in r[4] + " " for r in runs):
            problems.append("no storm line for " + t)
    report(leg, "tests=%d programs=%d" % (len(tests), programs), runs, problems)

legs = ["eco-run"] + (["eco-run-e2e"] if with_e2e else [])
for leg in legs:
    runs, problems = common(leg)
    hosts = [r for r in runs if os.path.basename(r[4].split(" ", 1)[0]) == "eco-run"]
    if not hosts:
        problems.append("no run of the eco-run binary was stormed")
    report(leg, "eco-run runs=%d other runs=%d" % (len(hosts), len(runs) - len(hosts)), runs, problems)

print("run-signal-storm: " + ("FAILED" if bad else "PASSED"))
sys.exit(1 if bad else 0)
EOF
