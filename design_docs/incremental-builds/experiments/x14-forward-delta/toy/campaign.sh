#!/bin/bash
# campaign.sh ROUNDS FIRSTSEED: four processes of about a minute each per round
cd /tmp/ic/toy
for r in $(seq 1 $1); do
  b=$(( $2 + r * 10 ))
  timeout 110 python3 test.py run 55 $((b+1)) c-local > trash/camp_$((b+1)).txt 2>&1 &
  timeout 110 python3 test.py run 55 $((b+2)) c-mark > trash/camp_$((b+2)).txt 2>&1 &
  EDITN=100 timeout 110 python3 test.py run 55 $((b+3)) c-local > trash/camp_$((b+3)).txt 2>&1 &
  BIG=1 timeout 110 python3 test.py run 55 $((b+4)) c-local > trash/camp_$((b+4)).txt 2>&1 &
  wait
done
