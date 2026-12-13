#!/usr/bin/env bash
# check-jvm-kernel-boxing.sh — the static box report of the JVM runtime and kernels
# (plans/jvm-phase4-01-box-census.md item 2, as built).
#
# Lists every primitive box site (Long.valueOf, Double.valueOf, ElmChar.of, Rt.boxInt/Float/Char,
# new Long/Double; autoboxing compiles to valueOf) in the compiled classes of the runtime jar under
# eco/kernel/ and eco/runtime/, with the cause the run-time census gives it (jvm/tools/boxcensus
# Rules: KJ kernel, KI Java-internal table or formatting, RC closure runtime, RJ runtime, S1 shape
# accessor) and the allow-list entry that covers it, if any. A REPORT, not a gate: the run-time
# census (the agent) sees every box by construction, so no box can escape it; this list is the
# to-do list of the later phase-4 sub-plans (typed kernel construction, id tables, callbacks).
#
# Usage: test/scripts/check-jvm-kernel-boxing.sh [--jar RUNTIME_JAR] [--tsv OUT] [--prefix p1,p2]
#   --jar     default <build>/jvm/eco-runtime.jar (target jvm-runtime)
#   --tsv     every site (class method line target kind cause allowed); default
#             <build>/test-jvm/kernel-boxing.tsv
#   --prefix  class-name prefixes (internal form), default eco/kernel/,eco/runtime/
# Needs <build>/jvm/eco-box-census.jar (target jvm-box-census). Exit 0 (2 on a missing tool).
set -euo pipefail
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BUILD="${BUILD:-$REPO/build}"
JAR="$BUILD/jvm/eco-runtime.jar"
TSV="$BUILD/test-jvm/kernel-boxing.tsv"
PREFIX="eco/kernel/,eco/runtime/"
while [ $# -gt 0 ]; do
    case "$1" in
        --jar) JAR="$2"; shift 2 ;;
        --tsv) TSV="$2"; shift 2 ;;
        --prefix) PREFIX="$2"; shift 2 ;;
        -h|--help) sed -n '2,22p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "check-jvm-kernel-boxing.sh: unknown argument $1" >&2; exit 2 ;;
    esac
done
JAVA="${ECO_JAVA:-$BUILD/toolchain/jdk/bin/java}"
AGENT="$BUILD/jvm/eco-box-census.jar"
for f in "$JAVA" "$AGENT" "$JAR"; do
    [ -e "$f" ] || { echo "check-jvm-kernel-boxing.sh: missing $f (targets jvm-jdk, jvm-box-census, jvm-runtime)" >&2; exit 2; }
done
mkdir -p "$(dirname "$TSV")"
exec "$JAVA" -cp "$AGENT" eco.tools.boxcensus.Scan --prefix "$PREFIX" \
    --allow "$REPO/design_docs/jvm-backend/box-allowlist.md#runtime" --tsv "$TSV" "$JAR"
