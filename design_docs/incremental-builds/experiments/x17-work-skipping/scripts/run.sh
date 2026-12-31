#!/bin/bash
# run.sh <P> <compiler binary> <tag> <base|warm> <edit|none> [config json file] [keep]
# One build of the frozen workload (the compiler's own source of 2026-12-26, optimized mode) in P/wl. Holds the build lock.
#   base: a clean build (no eco-stuff); its caches are kept as P/stuff.
#   warm: starts from a copy of P/stuff, with test/incremental/edits/<edit>.patch applied (none: no edit).
#   keep (7th argument): after a warm build, P/stuff is replaced by this build's caches (for chains of edits;
#        note that the next build then patches the pristine source again, so chains need your own source handling).
# Writes P/log/<tag>.log (the --stats output), P/log/<tag>.time and P/log/<tag>.mlir (bundle; KEEPMLIR=1 keeps it,
# otherwise only its md5 is printed and it is deleted).
. /work/local-dev/incremental-dev/env.sh
P=${1:?P}; [ -d "$P/home" ] && export ECO_HOME=$P/home;   # a private package home for YOUR compiler, if the workspace has one
_P=$P; C=${2:?compiler}; tag=${3:?tag}; mode=${4:?base|warm}; e=${5:-none}; cfg=$6
W=$P/wl; L=$P/log/$tag
rm -rf $W/src $W/eco-stuff; cp -a $K/src.orig $W/src
[ $mode = warm ] && cp -a $P/stuff $W/eco-stuff
if [ $e != none ]; then (cd $W/src && patch -p1 -s -f --no-backup-if-mismatch -r - < $R/test/incremental/edits/$e.patch) || { echo "patch failed"; exit 1; }; fi
CF=""; [ -n "$cfg" ] && CF="--config $cfg"
cd $W && flock $LOCK /usr/bin/time -f "wall=%e rss_kb=%M" -o $L.time timeout 600 $C make --optimize --stats $ECO_ARGS $CF --output=$L.mlir src/Terminal/Main.elm > $L.log 2>&1
rc=$?
echo "$tag rc=$rc $(tr '\n' ' ' < $L.time) $(grep -o 'CACHE hits=[0-9]* misses=[0-9]*' $L.log) md5=$(md5sum < $L.mlir 2>/dev/null | cut -c1-12)"
if [ $mode = base ] || [ "$7" = keep ]; then rm -rf $P/stuff; cp -a $W/eco-stuff $P/stuff; fi
[ -n "$KEEPMLIR" ] || rm -f $L.mlir
exit $rc
