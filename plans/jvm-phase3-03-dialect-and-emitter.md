---
status: done
updated: 2026-12-13
---

# JVM phase 3 — 03: the `jvm` dialect and its emitter

Parent: [jvm-phase3-00-master.md](jvm-phase3-00-master.md) (F1, F2, F3). Research:
`design_docs/jvm-backend/lowering.md §2` (design, TableGen skeleton, pitfalls at this LLVM commit; validated scratch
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

## As built (checked at the close-out, 2026-12-13)

`runtime/src/codegen/jvm/dialect/` (its `design_docs/jvm-backend/strings-bytes-lists.md §4` is the reference). Item 1 differs in one respect:
only the 74 simple instructions (arithmetic, conversions, comparisons, array loads and stores,
`arraylength`, `nop`) are generated from the one instruction table (`SimpleInsns` in `JvmOps.td`: mnemonic,
`CodeBuilder` `Op`, opcode, operand and result types; `jvm-dialect-tool --check-insn-table` checks it
against `CodeBuilder`); constants, locals and stack ops, fields, invokes, objects, control flow and the
module ops are hand-written ops, each with its emitter row and verifier. `!jvm.uninit` and
`jvm.invokespecial_init` model object construction. Verifier rules and their negative fixtures:
JVM_DIALECT_001/003/004; the emitter contract: JVM_DIALECT_002. `jvm-dialect-test`: 20/20 at the
close-out (the conversion, stackify, peephole and shape fixtures of sub-plans 05, 06 and 08 included).
