#!/bin/bash
ulimit -c 0
# copy changed files of edit/codegen into the build tree, then build
cd /tmp/fix/d/edit/codegen && find . -type f | while read -r f; do cmp -s "$f" "/tmp/fix/d/tree/runtime/src/codegen/$f" || cp "$f" "/tmp/fix/d/tree/runtime/src/codegen/$f"; done
cd /tmp/fix/d/tree && flock /tmp/fix/heavy.lock nice ninja -C build-native -j4 eco-run eco-native-lower-check eco-boot-native ecoc > /tmp/fix/d/build1.log 2>&1; rc=$?
grep -E "error:|FAILED" /tmp/fix/d/build1.log | head -20; tail -1 /tmp/fix/d/build1.log; exit $rc
