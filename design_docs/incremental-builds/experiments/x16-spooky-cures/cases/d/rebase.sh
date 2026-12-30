#!/bin/bash
ulimit -c 0
# Builds the cures on top of /work as it is now (4 files changed there at 17:31). Runs under the lock.
cd /tmp/fix/d
[ -s size/all.nm ] || { echo "size of all not done"; exit 3; }
D=tree/build-native/runtime/src/codegen
for b in eco-run ecoc eco-native-lower-check eco-boot-native; do [ -e $D/$b-2 ] || ln $D/$b $D/$b-2; done
for f in dialect/EcoOps.cpp dialect/EcoOps.h EcoBackend.cpp EcoProgramParts.cpp; do cp applynow/runtime/src/codegen/$f tree/runtime/src/codegen/$f; done
cd tree && nice ninja -C build-native -j4 eco-run eco-native-lower-check eco-boot-native ecoc
