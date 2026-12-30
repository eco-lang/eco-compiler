#!/bin/bash
# V1 dumps are in dumps-v1
# extract.sh TAG... : for each tag ("base" or an edit id) a clean-of-global-caches build with all per-spec dumps.
# The front end's .ecot files are those of the unedited source, so only edited modules are parsed again.
set -u
S=/tmp/ic/scale; T=/tmp/ic/tree; export ECO_HOME=/tmp/ic/eco-home
P=$S/project
for tag in "$@"; do
  D=$S/dumps/$tag; [ -e $D/DONE ] && continue; mkdir -p $D
  cat > $D/cfg.json <<J
{"names":{"unitCache":"off","specState":"off","slicesDump":"$D/slices","unitsDump":"$D/units"},
 "test":{"loopCheck":136,"loopDump":"$D/loop"}}
J
  if [ $tag != base ]; then (cd $P/src && patch -p1 -s -f --no-backup-if-mismatch < /work/test/incremental/edits/$tag.patch) || { echo "PATCH FAIL $tag"; exit 1; }; fi
  s=$(date +%s.%N)
  ( cd $P && flock /tmp/ic/heavy.lock bash -c "date +%s.%N > $D/start; /usr/bin/time -v /tmp/ic/scale/eco-dump make --optimize --stats --config $D/cfg.json --kernel-package eco/compiler --local-package eco/kernel=$T/eco-kernel --local-package eco/system=$T/system-kernel --output=$D/out.mlir src/Terminal/Main.elm" ) > $S/logs/$tag.log 2>&1
  rc=$?
  e=$(date +%s.%N)
  if [ $tag != base ]; then (cd $P/src && patch -R -p1 -s -f --no-backup-if-mismatch < /work/test/incremental/edits/$tag.patch) || { echo "UNPATCH FAIL $tag"; exit 1; }; fi
  [ $rc = 0 ] && touch $D/DONE
  python3 -c "print('$tag rc=$rc build %.1f s, waited %.1f s' % ($e-$(cat $D/start), $(cat $D/start)-$s))"
done
