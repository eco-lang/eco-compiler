wa-merge: one compiler with the four prototypes of the first wave. PROTOTYPE. Nothing here is under /work.

src-m/   merged source: today's compiler + skipping (t5-stage3) + fast registry passes (t8-registry) + bulk install and
         end-early checks (t1-load) + the correctness fixes of t4-x12e4 and the t9 prefix rule. Start from this one.
src-A/   the same before the correctness fixes.
p/       workspace: p/src -> src-m. Build:  bash ../kit/build.sh <abs>/wa-merge/p <name> 120   (takes the build lock)

Switches (config file, --config x.json):  { "test": { "pm": N, "loopSample": N, "load": N } }   all 0 = today's compiler
  pm          sum of: 4 skip, 8+16 = 24 write the facts of a full build, 64 write the facts back after a skipping build,
              128 never give up. Use 24 for the first build, 68 for warm ones (196 in tests: no silent full build).
  loopSample  1 = fast registry passes on warm builds.
  load        sum of: 4 bulk install, 64 end early when no input changed, 128 end early when the program did not change.
              Do NOT use 2, 8, 16 (shared table): it leaves the stored names empty and breaks loopSample.
Ready files: cfg/base.json (first build), wb.json (warm), all.json (warm, no write-back), off.json, noearly.json.
A first build must be made with cfg/base.json; without facts a skipping build says "no stored facts" and builds in full.
The cache keys do not hold the executable's hash, so caches outlive a rebuilt compiler: after changing a format or a pass
make a new base.

Compiler kept: p/bin/m4 (built from src-m as it is). Base caches with facts: p/stuff2 (usable by m4; STUFF=stuff2 for batch.sh).
Own package home p/home and frozen packages pkgs/ are used by the scripts; p/home-build is for the builder.
Warm-up note: src-m is from before the rebase of 2026-12-28; base md5 of the workload 25bdda214fc1.

Tests: batch.sh (edits of test/incremental against ref.txt), chain.sh (edits on top of each other), small.py, fuzz.py,
chain.py (random chains with write-back), t9/pm.py, t9/pmrel.py (MECO=<compiler> BITS=132), facts.py (compare two sets of facts).
They print NOSKIP / full / GAVEUP when a build did not skip: equal bundles alone prove nothing.
