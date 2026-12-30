#!/bin/bash
ulimit -c 0
# t.sh OUT case...: run cases of b/cases.py and show the stamp statistics of the ...r cases
cd /tmp/fix; O=$1; shift; timeout 600 python3 h.py b/cases.py $O "$@" 2>&1 | cut -c1-230
for c in "$@"; do case $c in *r) for t in base warm; do echo "-- $c $t"; grep -a "lss globalopt\|muTie\|sites (T" $O/runs/$c-$t.log | cut -c1-900; done;; esac; done
