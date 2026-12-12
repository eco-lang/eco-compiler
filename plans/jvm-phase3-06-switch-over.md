---
status: done
updated: 2026-12-12
---

# JVM phase 3 — 06: class assembly, switch-over, peepholes

Parent: [jvm-phase3-00-master.md](jvm-phase3-00-master.md) (F3, F4, F11). Needs 05.

## Work

1. `jvm-assemble-classes`: move converted methods into `jvm.class` ops (program classes, `K`,
   `G`, `Main`, CAF fields, closure entries, interned closures, the type-table initialiser),
   deterministic partitioning as today.
2. Make the conversion path the only path. Delete the bridge, `FunctionLowerer` and the direct
   op lowerings. `eco-jvmc --direct` and `--pipeline` go away.
3. `jvm` → `jvm` peepholes on SSA form: box/unbox cancellation, dead pure ops, redundant
   `checkcast`. Each has a fixture and a size/behaviour check.
4. Run every regression gate and `jvm-bootstrap` (fixed point) on the final pipeline.
5. Update `runtime/src/codegen/jvm/README.md`.

## Done when

Master acceptance items 1 and 4 hold for the pipeline without shapes; lowering time and memory
on the compiler reported.

## As built (2026-12-12)

1. **`jvm-assemble-classes` not needed (deviation).** `convert-eco-to-jvm` creates the
   `jvm.class`, `jvm.field` and `jvm.method` ops itself, in their final order (program classes in
   symbol-map order, `K`, `G`, `Main`; CAF fields, closure entries, interned closures and the
   type-table initialiser beside their functions), with the partition as before
   (`runtime/src/codegen/jvm/EcoToJvmModule.cpp`). A separate assembly pass would only move ops
   the conversion can create in place. The constant-pool-overflow re-partition retry went with the
   bridge (in 05's conversion path it could no longer fire, since its sink emitted nothing): classes
   are now emitted after the conversion, and an overflow would be an emission error naming the
   class. Nothing comes near the limit: the largest constant pool over the 2,096 compared programs
   and the compiler (M1) is 6,048 entries (M1 `P148`), against 65,535.
2. **One path.** The bridge (`RecordingMethod` stack mode, `BridgeClass`), the direct
   `ClassWriter`/`CodeBuilder` sinks, `eco-jvmc --direct`, `--pipeline` and
   `$ECO_JVM_PIPELINE`, and the lowering's own scheduling and local allocation
   (`computeForwarding`, `allocateLocals`, push-time rematerialisation, sinking and wide-argument
   reads) are deleted; `test/scripts/jvm-bridge-identity.sh` and the target
   `jvm-lowering-test-conversion` went with them. The retained per-op code is named for what it is:
   `EcoToJvmModule/Function/Scalar/Heap/Call/List.cpp`, class `FunctionConverter`, written
   against `ClassBuilder`/`MethodBuilder` (`JvmSsaBuilder.h`), whose one implementation builds SSA
   form. `test/scripts/jvm-compare-pipelines.sh` now compares with a saved reference binary
   (`--reference BIN`).
3. **`jvm-peephole`** (`dialect/JvmPeephole.h`): unbox-of-box cancellation, redundant `checkcast`,
   dead pure ops (and unused boxes, and unboxes of their matching box). Fixture
   `test/jvm/dialect/peephole.mlir`; size: total code 89.77% -> 89.63% of the bridge's over the 2,096
   programs; behaviour: every gate below.
4. **Streaming, parallel emission.** For a jar, the conversion hands each finished class to the
   driver, which takes it out of the module and runs `jvm-peephole`, `jvm-stackify`, verification
   and the emitter on it as one task of a thread pool (a `PassManager` anchored on `jvm.class`), then
   erases it; jar order is the conversion's, so output is independent of the thread count (M1 jar
   identical on 1, 4 and 12 threads). `--emit=jvm-mlir`/`jvm-stack-mlir` keep the whole module.
   The two passes are generic: parallel over methods on a module, sequential on one class.
5. **eco-jvmc on jvm input** continues the same pipeline from `jvm-peephole` (master condition 2).
   `test/jvm/dialect/eco-jvmc-input.mlir` now checks that SSA-form input is stackified and emitted
   (it used to check that it was refused); jvm-stackify gained the `<init>` case where the
   superclass constructor's result is the receiver (local 0).

Results (final binary): jvm-lowering-test 15/15, jvm-dialect-test 18/18, fixtures 243/243, E2E
1,913 pass / 6 skip, stress 115/115, jar-output 9/9, kernel ABI 77/77, fixtures self-test
4030/4030; `jvm-compare-pipelines.sh --reference` (05's bridge binary) over 2,390 inputs: 2,096 with
identical symbol maps and member lists, 294 rejected by both, code 89.63% of the bridge's, largest
method 52,455 bytes. Compiler M1 (12 threads): 3.9–4.0 s, 410 MB peak (bridge 5.1 s, 382 MB; 05's
conversion 6.7 s, 1.16 GB); per class, summed over threads: peephole+stackify 3.3–3.6 s, verify
0.6 s, emit 1.2–1.3 s, all hidden behind the 3.0 s conversion. `jvm-bootstrap`: M1 == M2,
jar1 == jar2 == jar3 (the JVM-hosted `make --output=.jar`).

## Owner

The C++ track owner.
