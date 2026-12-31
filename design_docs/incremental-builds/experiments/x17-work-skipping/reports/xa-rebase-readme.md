xa-rebase: the merged skipping prototype (wa-merge/src-m, with both late fixes) on the REBASED compiler source.
PROTOTYPE. Nothing here is under /work.

p/src      ported source (29 files differ from /work/compiler/src; CHANGED.md says what each is for)
theirs     the copy of /work/compiler/src it is based on (taken about 23:03 on 2026-12-28)
p/bin/x4   compiler built from p/src as it is
p/stuff    base caches with facts, made by x4 (cfg/base.json)
Check types without the lock:  bash ../kit/check.sh <abs>/xa-rebase/p 60
Build (takes the build lock):  bash bld.sh <name>   -> bld-<name>.txt, p/bin/<name>

Switches (config file):  { "incremental": true, "test": { "pm": N, "loopSample": N, "load": N } }
  incremental  must be on. It is off by default with --optimize in the rebased source; then the switches count for nothing
               and the build is an ordinary full one.
  pm           sum of: 4 skip, 8+16 = 24 write the facts of a full build, 64 write the facts back after a skipping build,
               128 never give up. 24 for the first build, 68 for warm ones, 196 in tests.
  loopSample   1 = fast registry passes on warm builds.
  load         sum of: 4 bulk install, 64 end early when no input changed, 128 end early when the program did not change.
               Never 2, 8, 16.
cfg/: base (first build), all (warm, no write-back), wb / wbnever (warm, write-back), never, noearly, off.
A first build must be made with base.json. The cache keys do not hold the executable's hash: after changing a pass or a
format make a new base.

Tests (local packages of /work; own package homes p/home, smallhome, boothome, refhome):
  batch.sh <compiler> <prefix> <edit:cfg>...   workload, takes the lock; compared with ref.txt ($BOOT_ECO's full builds)
  chain.sh <compiler> <prefix> <cfg> stuff <edit>...   edits on top of each other, each against a full build
  small.py <eco> 132, small196.py <eco> 196, t9/pmrel.py (MECO, BITS=132), fuzz.py <eco> <bits> from to (IMPORTS=1),
  chain.py <eco> from to (MULTI=1, IMPORTS=1), bootcmp.py (full builds against $BOOT_ECO)
  smalls.sh <compiler>   all of the small ones; results in t-*.out
They print NOSKIP / full / GAVEUP when a build did not skip: equal bundles alone prove nothing.
facts.py, factchain.py: NOT adapted to the new formats.
Removed at the end: refhome and boothome (copy /work/local-dev/incremental-dev/home to refhome before 'batch.sh boot'; bootcmp.py makes boothome itself), all run folders of the small tests.
