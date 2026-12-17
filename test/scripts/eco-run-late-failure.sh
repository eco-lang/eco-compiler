#!/bin/sh
# Negative control of the eco-run gate (plans/eco-run-jit-10-parity-gate.md, Design 8): runs
# the real eco-run on 05's fixture, whose late unit fails to lower after main started (M33g).
# The gate must fail ExitCode125Test although the test expects status 125.
set -u
fixture="$(cd "$(dirname "$0")/../codegen" && pwd)/jit_lazy_late_failure.mlir"
i=0; n=$#
for a do
    i=$((i + 1))
    [ "$i" -eq 1 ] && set --
    [ "$i" -lt "$n" ] && set -- "$@" "$a"
done
exec "$ECO_RUN_E2E_REAL" "$@" "$fixture"
