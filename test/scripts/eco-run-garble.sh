#!/bin/sh
# Negative control of the eco-run gate (plans/eco-run-jit-10-parity-gate.md, Design 8): runs the
# real eco-run ($ECO_RUN_E2E_REAL), then prints its output with every digit replaced by `#` and
# exits with its status. The gate must fail a test whose CHECK lines hold numbers.
set -u
out=$(mktemp "${TMPDIR:-/tmp}/eco-run-garble.XXXXXX") || exit 125
trap 'rm -f "$out"' EXIT
st=0
"$ECO_RUN_E2E_REAL" "$@" > "$out" 2>&1 || st=$?
tr '0-9' '#' < "$out"
exit "$st"
