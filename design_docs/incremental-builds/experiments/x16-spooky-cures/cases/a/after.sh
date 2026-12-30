#!/bin/bash
# after.sh VARIANT CASES "optcases" "huntcases" : wait for the build, then run cases, own programs, ports, e2e
v=$1; cd /tmp/fix/a; while [ ! -x /tmp/fix/v/$v/eco ] || pgrep -f "eco-boot-native /tmp/fix/v/$v/x.mlir" >/dev/null; do sleep 8; done; sleep 2
export ECO=/tmp/fix/v/$v/eco
{ [ -n "$2" ] && python3 /tmp/fix/h.py /tmp/rel/opt/cases.py run-$v $2; [ -n "$3" ] && python3 /tmp/fix/h.py /tmp/rel/hunt/cases.py run-$v $3; } > cases-$v.txt 2>&1
python3 mine.py $v > mine-$v.txt 2>&1
python3 mv/gen.py $ECO > mv-$v.txt 2>&1; python3 mv/gen2.py $ECO letrec letrec2 >> mv-$v.txt 2>&1
[ -n "$4" ] && python3 ports.py $ECO $v > ports-$v.txt 2>&1
flock /tmp/fix/a/e2e.lock python3 /tmp/fix/e2e.py $v --jobs 3 > e2e-$v.txt 2>&1
echo done > after-$v.done
