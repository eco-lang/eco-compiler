---
status: done
updated: 2026-12-12
---

# JVM phase 3 — 03: the `jvm` dialect and its emitter

Parent: [jvm-phase3-00-master.md](jvm-phase3-00-master.md) (F1, F2, F3). Research:
`RB-jvm-dialect.md` (design, TableGen skeleton, pitfalls at this LLVM commit; validated scratch
dialect in `/tmp/jvm3/rb/`).

## Work

1. `runtime/src/codegen/jvm/dialect/`: `JvmOps.td` generated from one instruction table
   (mnemonic, operand kinds, result kind, the `CodeBuilder` call it encodes to), `JvmDialect`,
   types `!jvm.ref`, `!jvm.array`, `!jvm.uninit`, module ops `jvm.class`, `jvm.field`,
   `jvm.method`, the form marker and `locals` table on methods, the `jvm.main_class` module
   attribute.
2. Verifiers: per-op operand kinds and descriptor agreement; in-module member lookup from the
   module (nested refs resolve from the nearest table); SSA-form rules (terminators, block
   argument typing); stack-form rules (stack order, single use from the top, empty stack at
   block ends, fall-through successor is the next block, no block arguments). Negative fixtures
   for each rule.
3. `JvmEmitter`: stack form → `ClassWriter`/`CodeBuilder`, one call per op; nothing but
   encoding decisions (F2). Class by class, streaming.
4. `eco-jvmc`: `--emit=jvm-mlir|jvm-stack-mlir|classes|jar`; a `.mlir` whose top-level ops are
   `jvm.class` is accepted as input and emitted.
5. Fixtures (`test/jvm/dialect/`, run by `run-jvm-fixtures.js` or a sibling target
   `jvm-dialect-test`): hand-written stack-form modules covering every op, run on the JVM under
   `-Xverify:all`; parse/print round trips; verifier negatives; determinism.

## Done when

`jvm-dialect-test` passes; every instruction the current lowering uses has an op and an emitter
test; existing gates are untouched (nothing uses the dialect yet).

## Owner

One agent on the C++ track.
