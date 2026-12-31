#!/bin/bash
# build.sh <P> <name>: compile P/src with the bootstrapped eco into P/bin/<name>. Holds the build lock.
# About 130 s the first time, about 60 s after an edit. Prints compile errors on failure.
. /work/local-dev/incremental-dev/env.sh
P=${1:?P}; [ -d "$P/home-build" ] && export ECO_HOME=$P/home-build;   # a private package home for the BUILDER, if the workspace has one
_P=$P; n=${2:?name}; cd $P/cbuild
[ -e .failed ] && { rm -rf eco-stuff .failed; }
t0=$(date +%s)
flock $LOCK timeout 600 $BOOT_ECO make --optimize $ECO_ARGS --output=$P/bin/$n src/Terminal/Main.elm > $P/log/build-$n.log 2>&1; rc=$?
echo "build $n rc=$rc $(( $(date +%s)-t0 )) s"
[ $rc = 0 ] || { touch .failed; sed '/gc-stats/,$d' $P/log/build-$n.log | grep -v 'Compiling (' | grep -v '^\s*$' | head -${3:-70}; }
exit $rc
