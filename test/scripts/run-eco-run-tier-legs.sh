#!/bin/sh
# The tier legs of the eco-run gate (JIT_E2E_001; plans/eco-run-tiering-10-switch-on.md,
# Design 5). Each leg is one run of aot-e2e-runner's eco-run engine with its own --tag, so no
# leg's results file overwrites another's. Every program is judged by its own checks; nothing is
# compared with a native executable (the user's ruling of 2026-12-22 removed the parity engine).
#
#   usage: run-eco-run-tier-legs.sh <aot-e2e-runner> <eco-run> <eco-run-tiertest> <repo-root>
#                                     [quick] [leg ...]
#
# Legs (all of them when none is named):
#   tier-all      the test host in sync mode, --optimize --tier=on, every eligible unit forced:
#                 each unit is at tier 1 before its first call returns
#   tier-half     the same at -O0 with every second eligible unit (ECO_RUN_TIER_TEST_SELECT=half)
#   tier-drain    tier-all without sync: tier threads work beside the program and the exit waits
#                 for them (the exit path)
#   tier-default  the shipped eco-run with --optimize and no tier variable: what users get
#                 (lazy loop swapping on, user ruling U13). No tier check: most programs end
#                 before anything is hot
#   tier-swap-off tier-default with ECO_RUN_TIER_SWAP=off (loop swapping off). Named only, not
#                 in the default set
#   tier-gc       tier-all under the tiny nursery (test/support/heap-tiny-nursery.json)
#   tier-gc-caf0  tier-gc with ECO_CAF_PERMANENT=0
#   tier-rtdyld   tier-all with ECO_JIT_LINKER=rtdyld
#   tier-runprof  the run profile (JitRunProfile, plans/jit-runtime-opt-02-cached-profiles.md
#                 Design 12): three passes on one fresh cache directory, passes 1 and 2
#                 `record` forced with a last snapshot, pass 3 `on` with lb,sd (no drain: the
#                 drain's exit check wants a tier-up, which a short unforced run lacks). No tier
#                 check. Named only, not in the default set
# In the sync legs but tier-half a program that ran must have run tier-1 code with no first call at tier 0, and
# in tier-drain must have published a tier-1 unit (--require-hot reads the unit log's tier-check
# row); a program with no eligible unit is exempt and listed.
#
# Without `quick` every leg is the whole AOT corpus (Stage 3 compiles each test): the target
# run-jit-run-e2e-tier. With `quick` a leg runs the checked-in list test/eco-run-quick.txt with
# the MLIR the JIT E2E suite wrote (build/test/test must have run).
#
# TEST_FILTER, AOT_E2E_JOBS and the runner's other variables apply to every leg. Exit status: 0
# when every leg passed, 1 otherwise. No timing is asserted anywhere.
set -u
RUNNER=${1:?usage: run-eco-run-tier-legs.sh <aot-e2e-runner> <eco-run> <eco-run-tiertest> <repo-root> [quick] [leg ...]}
ECORUN=${2:?}
TIERTEST=${3:?}
REPO=${4:?}
shift 4
QUICK=0
if [ "${1:-}" = quick ]; then QUICK=1; shift; fi
LEGS=${*:-tier-all tier-half tier-drain tier-default tier-gc tier-gc-caf0 tier-rtdyld}

# No tier variable of the caller reaches a leg: each leg sets its own.
unset ECO_RUN ECO_RUN_EXTRA_FLAGS ECO_RUN_E2E_TAG ECO_RUN_E2E_REQUIRE_HOT ECO_RUN_TIER \
    ECO_RUN_TIER_HOT_MS ECO_RUN_TIER_TEST_SYNC ECO_RUN_TIER_TEST_DRAIN ECO_RUN_TIER_TEST_SELECT \
    ECO_RUN_TIER_TEST_DETECT ECO_RUN_TIER_TEST_HOT_CALLS ECO_RUN_TIER_TEST_SWAP ECO_RUN_TIER_TEST_HOLD \
    ECO_RUN_TIER_TEST_LOOP_AFTER ECO_RUN_TIER_SWAP ECO_HEAP_CONFIG ECO_CAF_PERMANENT ECO_JIT_LINKER \
    ECO_RUN_KEEP_PROFILE ECO_RUN_TIER_TEST_RUNPROF ECO_RUN_TIER_TEST_RUNPROF_FLUSH \
    ECO_RUN_TIER_TEST_RUNPROF_TRUST 2>/dev/null || true
RUNPROF_DIR=${TMPDIR:-/tmp}/eco-run-tier-runprof-$$

if [ $QUICK = 1 ]; then
    BASE="--engine=eco-run --mlir-from=jit --list-file=$REPO/test/eco-run-quick.txt"
else
    BASE="--engine=eco-run"
fi
FILTER=${TEST_FILTER:+--filter $TEST_FILTER}
FORCED="ECO_RUN=$TIERTEST ECO_RUN_TIER_HOT_MS=0 ECO_RUN_E2E_REQUIRE_HOT=1"
TINY="ECO_HEAP_CONFIG=$REPO/test/support/heap-tiny-nursery.json ECO_RUN_E2E_TIMEOUT_SECONDS=900"

failed=
# tier-runprof's three passes, each its own runner invocation (and tag).
case " $LEGS " in
    *" tier-runprof "*)
        LEGS=$(echo "$LEGS" | sed 's/tier-runprof/tier-runprof-1 tier-runprof-2 tier-runprof-3/')
        rm -rf "$RUNPROF_DIR"; mkdir -p "$RUNPROF_DIR"; chmod 700 "$RUNPROF_DIR" ;;
esac
for leg in $LEGS; do
    case $leg in
        tier-runprof-1|tier-runprof-2)
                      vars="ECO_RUN=$TIERTEST ECO_RUN_TIER_HOT_MS=0 ECO_RUN_KEEP_PROFILE=record ECO_RUN_TIER_TEST_RUNPROF_FLUSH=1"
                      flags="--optimize --tier=on --cache-dir=$RUNPROF_DIR"; extra= ;;
        tier-runprof-3)
                      vars="ECO_RUN=$TIERTEST ECO_RUN_KEEP_PROFILE=on ECO_RUN_TIER_TEST_RUNPROF=lb,sd"
                      flags="--optimize --tier=on --cache-dir=$RUNPROF_DIR"; extra= ;;
        tier-all)     vars="$FORCED ECO_RUN_TIER_TEST_SYNC=1"; flags="--optimize --tier=on"; extra= ;;
        # No --require-hot: half a small program's units may be none of those it calls.
        tier-half)    vars="ECO_RUN=$TIERTEST ECO_RUN_TIER_HOT_MS=0 ECO_RUN_TIER_TEST_SYNC=1 ECO_RUN_TIER_TEST_SELECT=half"; flags="-O0 --tier=on"; extra= ;;
        tier-drain)   vars="$FORCED ECO_RUN_TIER_TEST_DRAIN=1"; flags="--optimize --tier=on"; extra= ;;
        tier-default) vars=; flags="--optimize"; extra= ;;
        tier-swap-off) vars="ECO_RUN_TIER_SWAP=off"; flags="--optimize"; extra= ;;
        tier-gc)      vars="$FORCED ECO_RUN_TIER_TEST_SYNC=1 $TINY"; flags="--optimize --tier=on"; extra= ;;
        tier-gc-caf0) vars="$FORCED ECO_RUN_TIER_TEST_SYNC=1 $TINY ECO_CAF_PERMANENT=0"; flags="--optimize --tier=on"; extra= ;;
        tier-rtdyld)  vars="$FORCED ECO_RUN_TIER_TEST_SYNC=1 ECO_JIT_LINKER=rtdyld"; flags="--optimize --tier=on"; extra= ;;
        *) echo "run-eco-run-tier-legs: unknown leg $leg"; exit 2 ;;
    esac
    echo "=== tier leg $leg: $vars ECO_RUN_EXTRA_FLAGS='$flags' ==="
    # shellcheck disable=SC2086
    if env $vars ECO_RUN_EXTRA_FLAGS="$flags" "$RUNNER" $BASE --eco-run="$ECORUN" --tag="$leg" $extra $FILTER; then
        echo "=== tier leg $leg: PASSED ==="
    else
        echo "=== tier leg $leg: FAILED ==="
        failed="$failed $leg"
    fi
done
if [ -d "$RUNPROF_DIR" ]; then
    echo "tier-runprof: $(ls "$RUNPROF_DIR"/v1/last/*.prof 2>/dev/null | wc -l) run profiles in $RUNPROF_DIR"
    rm -rf "$RUNPROF_DIR"
fi
if [ -n "$failed" ]; then
    echo "tier legs: FAILED:$failed"
    exit 1
fi
echo "tier legs: all passed ($LEGS)"
