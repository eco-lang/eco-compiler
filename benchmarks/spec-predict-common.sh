#!/bin/bash
# spec-predict-common.sh: shared settings and helpers of the static speculation-prediction loop
# (benchmarks/spec-predict-loop.md). Sourced by the other spec-predict-*.sh scripts; not run alone.
#
# The measurements are the bounded-speculation round's (/tmp/ecorun/bound/bin/, 2026-12-17), with
# the same commands, flags, inputs and repetition counts, so that a method's rows compare with that
# round's figures for the shipped setting, which are this loop's baseline. What differs: the fixed
# inputs live in $KEEP (durable), raw output goes to $RAW/<id>/, every row checks its output and
# fails loudly, and every row has a time limit.

KEEP=/home/dev/ecorun-keep/predloop-inputs          # fixed inputs (spec-predict-loop.md section 2)
RAW_ROOT=/tmp/ecorun/predloop                        # raw output, one folder per method id
LOOP_DIR=/work/benchmarks/spec-predict-loop          # durable per-method folders (in the repo)
W=/work
BK=$W/build/compiler/build-kernel                    # cwd of the self-build (as the bound round)
BOOT=$W/build/runtime/src/codegen/eco-boot-native
ECO_HOME_DIR=/tmp/eco-home-work                      # the package cache the bound round used
GATE_LOAD=1.5                                        # start gate: 1-minute load below this
GATE_GIVE_UP_S=1800                                  # the gate fails after this long

die() { echo "spec-predict: FAIL: $*" >&2; exit 1; }

# need_args <n> <usage> "$@"
need_args() { local n=$1 u=$2; shift 2; [ $# -ge "$n" ] || die "usage: $u"; }

# check_id <id>: NN-name, lower case (00-baseline is the baseline's, never re-measured whole).
check_id() { [[ "$1" =~ ^[0-9][0-9][a-z]?-[a-z0-9+.-]+$ ]] || die "method id '$1' is not NN[x]-name"; }

# check_erun <binary>: exists and runs.
check_erun() {
  [ -x "$1" ] || die "eco-run binary '$1' is missing or not executable"
  case "$1" in /*) ;; *) die "eco-run binary must be an absolute path: $1";; esac
}

sha16() { sha256sum "$1" | cut -c1-16; }

# The fixed inputs must be present and unchanged (SHA256SUMS written at loop setup).
check_inputs() {
  [ -f "$KEEP/SHA256SUMS" ] || die "no $KEEP/SHA256SUMS: the fixed inputs are missing"
  ( cd "$KEEP" && sha256sum --quiet -c SHA256SUMS ) || die "a fixed input in $KEEP changed or is missing"
  # The self-build and the Hello job compile sources from the live tree (the bound round's command):
  # they must be the sources the expected outputs came from.
  local now
  now=$(src_fingerprint)
  [ "$now" = "$(cat "$KEEP/SOURCES.sha256")" ] || die "compiler/package sources differ from the loop's fixed state (SOURCES.sha256); a method must not change them"
  [ -f "$BK/elm.json" ] || die "$BK/elm.json missing: the self-build project (bootstrap outputs) is gone"
}

# The sources the compiler jobs read: the compiler, eco/kernel, eco/system, eco/experimental, the
# generated version module, the Hello project.
src_fingerprint() {
  ( cd $W && find compiler/src eco-kernel/src eco-kernel/elm.json system-kernel/src system-kernel/elm.json \
      experimental-kernel/src experimental-kernel/elm.json build/compiler/version examples/system/src \
      examples/system/elm.json build/compiler/build-kernel/elm.json -type f -print0 | sort -z | xargs -0 sha256sum ) \
    | sha256sum | cut -d' ' -f1
}

# The package cache: restored from $KEEP when it is missing (it lives in /tmp).
ensure_eco_home() {
  if [ ! -f "$ECO_HOME_DIR/0.2.0/packages/registry.dat" ]; then
    echo "restoring $ECO_HOME_DIR from $KEEP/eco-home.tar"
    mkdir -p "$ECO_HOME_DIR" && tar -C "$ECO_HOME_DIR" -xf "$KEEP/eco-home.tar" || die "cannot restore $ECO_HOME_DIR"
  fi
}

load1() { cut -d' ' -f1 /proc/loadavg; }

# wait_gate <what>: the start gate. Prints the load every 60 s; fails after GATE_GIVE_UP_S.
wait_gate() {
  local t0=$SECONDS next=0
  until awk -v g=$GATE_LOAD '{exit !($1 < g)}' /proc/loadavg; do
    if [ $((SECONDS - t0)) -ge $next ]; then
      echo "   gate ($1): load $(cut -d' ' -f1-3 /proc/loadavg), waiting for < $GATE_LOAD ($((SECONDS - t0)) s)"
      next=$((next + 60))
    fi
    [ $((SECONDS - t0)) -lt $GATE_GIVE_UP_S ] || die "load stayed >= $GATE_LOAD for $GATE_GIVE_UP_S s before $1"
    sleep 10
  done
}

# row_header <id> <erun>: the facts every row records.
row_facts() {
  echo "llvm_assertions=$(/opt/llvm-mlir/bin/llvm-config --assertion-mode) erun_sha256=$(sha16 "$1") cpus=$(nproc)"
}
