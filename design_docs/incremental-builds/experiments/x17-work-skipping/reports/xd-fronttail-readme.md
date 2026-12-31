xd-fronttail: front per module, tail, and first key without positions, in a copy of xa-rebase/p/src (merged skipping prototype, REBASED source).
PROTOTYPE. Nothing here is under /work.

p/src        the source. CHANGED.md: files changed against xa-rebase/p/src (made by mkchanged.py)
p/bin/d4     compiler built from p/src as it is
p/stuff0     base caches made with my bits off (cfg/base0.json); p/stuff: with all bits on (cfg/base.json)
Type check without the lock:  bash ../kit/check.sh <abs>/xd-fronttail/p 60
Build (takes the lock):       bash bld.sh <name>      builds a snapshot of p/src into p/bin/<name>

Config file:  { "incremental": true, "test": { "pm": N, "loopSample": N, "load": N, "front": N } }
  pm, loopSample, load: see ../xa-rebase/README. All count for nothing when incremental is off.
  front   sum of: 1 front file, bodies on demand      2 timing lines "FRONT <step> <ms>"
                  4 pool of type descriptors looked up under one key
                  8 first key (end-early check 1) without source positions
                  16 check mode: loads the program whole too and crashes if the two fronts differ in any row
          15 = everything, 31 = everything and the check
  The FIRST build must have bit 1 already, with pm 24 (cfg/base.json), or there is no front file.
What the log says:
  FRONT not used: <why>                  built whole. "there is none" is right for a clean build, wrong for a warm one
  FRONT again with N more modules whole  users of a changed global were added
  notLoaded=N (STATE line)               modules whose bodies were never decoded
  FRONT CHECK ok rows=N                  the check ran and agreed
cfg/: base0, base (first builds: my bits off, on); skip, all (warm: off, on); skipne, allne (the same without end-early checks);
  wb, wbnever (write-back); check; off (all switches off); heap-often.json for ECO_HEAP_CONFIG (many major collections: shows the live set)

Tests (own package homes: p/home, p/home-build, smallhome)
  batch.sh <compiler> <prefix> <edit:cfg>...     workload, takes the lock, md5 against ../xa-rebase/ref.txt; STUFF=stuff0 for bits off
  chain.sh <compiler> <prefix> <cfg> <stuff> <edit>...   edits on top of each other (-edit takes one back)
  B.sh, C.sh                                     the batches of the report
  runs.py <eco>         137 small programs (holes/plain 24, test/relations 57, xa-rebase/small 56), edit, then chain edit/back/edit.
                        CHECK=1 check mode; REV=1 from the edited program back; SET=holes,relations,small
  comments.py <eco>     edits of comments between real ones (24 programs)
  debugcase.py <eco>    Debug.* with --debug, check mode
  ffuzz.py <eco> from to   random programs with point-free definitions; STEPS=6 chains; CHECK=1, MULTI=1, IMPORTS=1, POINTFREE=0
  bg.sh <command>       runs one of these so that batch.sh can stop it while it measures. Only one at a time.
  They print NOSKIP / GAVEUP / WHOLE / NOFRONT / NOCHECK when a build did not do what it was to do: an equal bundle alone proves nothing.
np.py   makes OptimizedNP.elm. Run it again after a change of IR/Typed/Optimized.elm.
live.py live set at the major collections of a log.
