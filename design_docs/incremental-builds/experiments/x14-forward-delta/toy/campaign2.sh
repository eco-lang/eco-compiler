#!/bin/bash
cd /tmp/ic/toy
for r in $(seq 1 $1); do b=$(( 5000 + r * 10 ))
  timeout 110 python3 test.py run 55 $((b+1)) c-local > trash/final_$((b+1)).txt 2>&1 &
  timeout 110 python3 test.py run 55 $((b+2)) c-mark > trash/final_$((b+2)).txt 2>&1 &
  EDITN=60 timeout 110 python3 test.py run 55 $((b+3)) c-shuffled > trash/final_$((b+3)).txt 2>&1 &
  PATHER=1 timeout 110 python3 test.py run 55 $((b+4)) c-local > trash/final_path_$((b+4)).txt 2>&1 &
  wait
done
for n in 75 750 3600; do timeout 170 python3 scale.py $n 100 1 > trash/final_scale_$n.txt 2>&1; done
VARIANT=c-mark timeout 170 python3 scale.py 3600 100 1 > trash/final_scale_mark.txt 2>&1
echo done > trash/campaign2.done
