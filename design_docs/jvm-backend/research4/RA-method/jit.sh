#!/bin/bash
# Prints C2's inlining decisions for the hot method of a configuration.
# usage: jit.sh JDK_BIN PATTERN VARIANT POLL METHOD-REGEX
J=$1; shift; P=$1 V=$2 N=$3 M=$4
B=${BENCH_CLASSES:-/tmp/jvm4/ra/bc}
"$J/java" -Xms1g -Xmx1g -XX:+UnlockDiagnosticVMOptions -XX:+PrintCompilation -XX:+PrintInlining -cp "$B" Bench "$P" "$V" "$N" 2500 200 3 > /tmp/jvm4/ra/jit-$P-$V-$N.log 2>&1
# The last C2 (tier 4) compilation of METHOD and its inlining tree
python3 - "$M" /tmp/jvm4/ra/jit-$P-$V-$N.log <<'PY'
import sys, re
pat, f = sys.argv[1], sys.argv[2]
lines = open(f, errors='replace').read().splitlines()
starts = [i for i, l in enumerate(lines) if re.search(r'^\s*\d+\s+\d+\s+[%sbn! ]*4\s+' + pat, l)]
if not starts: print('no C2 compile of', pat); sys.exit()
i = starts[-1]; print(lines[i])
for l in lines[i + 1:i + 60]:
    if re.match(r'^\s*\d+\s+\d+\s', l) and 'made not entrant' not in l: break
    if '@' in l: print(l)
PY
grep RESULT /tmp/jvm4/ra/jit-$P-$V-$N.log
