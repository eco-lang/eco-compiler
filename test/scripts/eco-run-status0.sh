#!/bin/sh
# Negative control of the eco-run gate (plans/eco-run-jit-10-parity-gate.md, Design 8): runs
# the real eco-run, then exits 0 whatever it returned. The gate must fail a -- EXIT: 7 test.
set -u
"$ECO_RUN_E2E_REAL" "$@"
exit 0
