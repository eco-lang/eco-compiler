---
status: done
updated: 2026-12-13
---

# JVM phase 3 — 04: the bridge and the byte-identity gate

Parent: [jvm-phase3-00-master.md](jvm-phase3-00-master.md) (F4). Needs 03. Research:
`design_docs/jvm-backend/lowering.md` §2

## Work

1. A drop-in replacement for the `CodeBuilder`/`ClassWriter` interface the lowering uses, which
   records stack-form `jvm` ops instead of bytes. The existing `FunctionLowerer` and module code
   run unchanged on top of it; the emitter then replays the ops.
2. `eco-jvmc` runs lowering → dialect → emitter by default; the old direct path stays behind
   `--direct` for the comparison only.
3. The gate, scripted (`test/scripts/jvm-bridge-identity.sh`): for every program in the E2E and
   stress corpus, the 235 fixtures and the compiler's MLIR, the jar from the bridge equals the
   jar from `--direct` byte for byte. Report counts; any difference is a bug in the dialect or
   the emitter.
4. Measure lowering time and memory on the compiler module, both paths.
5. All regression gates on the bridge path.

## Done when

Identity holds for every input; gates green; then `--direct` and the direct calls are no longer
reachable from the default path (deleted in 06).

## Result (2026-12-12)

Identity (test/scripts/jvm-bridge-identity.sh, bridge vs --direct, also --via-mlir and against the
pre-bridge binary): 2,390 inputs (1,859 corpus incl. stress, 530 fixtures, M1), 2,096 identical,
294 rejected by both, 0 different; M2 identical too. Gates on the bridge: jvm-lowering-test 15/15,
jvm-classfile-test 81/81, 243/243 fixtures, E2E 1,913 pass / 6 skip, stress 115/115, jar-output 9/9,
kernel ABI 77/77. jvm-bootstrap deferred to after 06 (M1/M2 identical). The unified `eco`/`eco-quick`
link lines already carry libEcoJvmEmitter, libEcoJvmDialect and their MLIR components (transitively
through EcoJvmDriverStatic; checked in build.ninja); not linked here, the close-out `full` run is the
test. Compiler lowering: bridge 4.9 s (record ~2.9, verify 0.77, emit 1.19) vs direct 1.56 s.

## Owner

The C++ track owner.
