#!/bin/bash
# check.sh <P> [lines]: type-check P/src with STOCK Elm 0.19.1. Needs NO build lock (about 1.5 GB, a few CPUs).
# Use it to find compile errors (names, types, shadowing, missing cases) BEFORE queueing for the lock with build.sh.
# The first run in a workspace compiles everything (2 to 4 minutes); later runs only what changed (seconds).
# It proves that the source type-checks, not that eco compiles it: build.sh stays the real build.
P=${1:?P}; X=$P/xhr; B=/work/build/compiler/build-xhr
mkdir -p $X
[ -e $X/elm.json ] || cp $B/elm.json $X/
ln -sfn $P/src $X/src
[ -e $X/src-stage1 ] || cp -a $B/src-stage1 $X/src-stage1
ln -sfn /work/build/compiler/version $X/version
cd $X && /usr/bin/time -f "wall=%e rss_kb=%M" -o $X/check.time /work/build/toolchain/bin/elm make src/Terminal/Main.elm --output=/dev/null > $X/check.out 2>&1; rc=$?
echo "check rc=$rc $(cat $X/check.time)"
[ $rc = 0 ] || tr '\r' '\n' < $X/check.out | grep -v "^Compiling\|^Verifying\|^\s*$" | head -${2:-80}
exit $rc
