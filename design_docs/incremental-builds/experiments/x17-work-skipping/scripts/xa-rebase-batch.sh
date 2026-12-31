#!/bin/bash
# batch.sh <compiler name | boot> <prefix> <item>...   item = edit:cfg (edit = base: a clean build, keeps its caches as p/$STUFF).
# Holds the build lock for the batch. OK: the bundle has the md5 of $BOOT_ECO's full build of that edit (ref.txt).
# boot: today's rebased compiler with its own package home (refhome) and caches (stuffref); used to make ref.txt.
. /work/local-dev/incremental-dev/env.sh
D=/tmp/claude-1000/s/122492253417/scratchpad/inv/xa-rebase; P=$D/p; C=$P/bin/$1; export ECO_HOME=$P/home
[ "$1" = boot ] && { C=$BOOT_ECO; export ECO_HOME=$D/refhome; STUFF=stuffref; }
pre=$2; shift 2
exec 9>>$LOCK; flock 9
# my own small-program tests stand still while the lock is held
[ -s $D/small.pg ] && { kill -STOP -$(cat $D/small.pg) 2>/dev/null; trap 'kill -CONT -$(cat $D/small.pg) 2>/dev/null' EXIT; sleep 1; }
for it in "$@"; do
  e=${it%%:*}; cfg=${it##*:}; tag=$pre-$e-$cfg; W=$P/wl; L=$P/log/$tag
  rm -rf $W/src $W/eco-stuff; cp -a $K/src.orig $W/src
  if [ $e = base ]; then rm -rf $P/${STUFF:-stuff}; else cp -a $P/${STUFF:-stuff} $W/eco-stuff; fi
  if [ $e != none ] && [ $e != base ]; then
    (cd $W/src && patch -p1 -s -f --no-backup-if-mismatch -r - < $R/test/incremental/edits/$e.patch) || { echo "patch failed $e"; continue; }; fi
  (cd $W && /usr/bin/time -f "wall=%e rss_kb=%M" -o $L.time timeout 900 $C make --optimize --stats $ECO_ARGS --config $D/cfg/$cfg.json --output=$L.mlir src/Terminal/Main.elm > $L.log 2>&1 9>&-); rc=$?
  m=$(md5sum < $L.mlir 2>/dev/null | cut -c1-12); r=$(awk -v e=$e '$1==e{print $2; exit}' $D/ref.txt 2>/dev/null)
  v=DIFF; [ "$m" = "$r" ] && v=OK; [ -z "$r" ] && v=noref
  comp=$(grep -ao 'Compiled [0-9]* modules*' $L.log | tail -1)
  echo "$tag rc=$rc $v $m $(tr '\n' ' ' < $L.time) [$comp] $(grep -ao 'CACHE hits=[0-9]* misses=[0-9]*' $L.log) $(grep -a '^PROBE cutoff\|gave up\|no stored facts' $L.log | cut -c1-90 | tr '\n' ';') $(grep -a '^PM skip-round\|^PM write' $L.log | cut -c1-170 | tr '\n' ';')"
  [ $e = base ] && cp -a $W/eco-stuff $P/${STUFF:-stuff}
  [ -n "$KEEPMLIR" ] || rm -f $L.mlir
done
