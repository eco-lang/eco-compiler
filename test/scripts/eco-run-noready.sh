#!/bin/sh
# Negative control of the eco-run gate (plans/eco-run-jit-10-parity-gate.md, Design 8): fails as
# eco-run fails before the guest's main (exit 125, one `eco-run: ` line, no ready file) without
# running anything. The gate must report a start-up failure.
set -u
echo "eco-run: wrapper start-up failure" >&2
exit 125
