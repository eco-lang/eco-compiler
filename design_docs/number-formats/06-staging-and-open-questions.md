# 06: Staging and open questions

## Stage 0: new formats inside `number`, no new core

In `eco/experimental` (`experimental-kernel-cpp/`), add `Int8`, `Int16`, `Int32`, `Word8`,
`Word16`, `Word32` and `Float32` as types, and let `atomMatchesSuper Number` and `Comparable`
(`compiler/src/Compiler/Type/Unify.elm:716`) accept them.

- `+ - * negate abs compare < max …` then work on the new types at once, with no change to Basics,
  because they are already typed over `number` or `comparable`.
- Per-type modules (`Int8.fromInt`, `Int8.toInt`, `Int8.div`, `Float32.sqrt`, …) supply what
  Basics types concretely today (`//`, `/`, `toFloat`, `round`).
- Native only (05, "JavaScript backend").

**What it proves:** SSA widths through monomorphization and codegen, heap widening and the Char
trap, kernel widening, the literal range check after monomorphization, and the JVM path. All of it
without touching elm/core, the naming rules or the two-core machinery.

**Gate:** the existing E2E suite and self-compile produce identical MLIR (nothing uses the new
types), and new E2E tests cover each format's wrapping, division, comparison, hashing, `Dict` keys
and Debug printing.

## Stage 1: eco/core and the `int`/`float` classes

- The eco.json project file, and eco/core beside a namespaced elm/core (01): type identification
  (T1, T3), one runtime (T2), elm-package functions at eco types (T5).
- The `int` and `float` classes, naming rule N1, the unification table, float literals as `float`,
  defaulting order, and the eco/core Basics signatures (02).
- Explicit conversions (`toInt`, `toIntChecked`, `toFloat`, `toFloatN`).

**Gate:** an existing application ported from elm.json to eco.json compiles to identical MLIR
(every `int`/`float` variable defaults to `Int`/`Float`), on the E2E suite and on self-compile,
with no compile-time regression. That last part matters: making Basics polymorphic sends every
arithmetic call site through the `number` machinery.

## Stage 2: automatic widening

Section 03, if real eco/core code shows explicit conversion is too much friction.

**Gate:** the example set in 04 as type-checker tests (accepted, rejected, and the inserted
widenings), and a test that permutes constraint order and checks the inserted widenings do not
change.

## Stage 3: typed arrays

Unboxed arrays of the narrow formats (05, "Narrow types save memory only in arrays"), where the
formats start to pay for themselves in memory.

## Independent: JS-exact mode

The elm.json build mode that reproduces Elm on node (01, rule T4). It does not depend on any stage
above and is useful on its own for differential testing.

## Open questions

1. **`String.toInt`**: `Maybe Int`, or `Maybe int` with a range-checked parse?
2. **`Word64`**: a fourth unboxed kind, or a third kind bit? Deferred until there is a use.
3. **Defaulting order**: is "`float`, then `int`, then `number`" always enough, or are there
   programs where defaulting one class re-opens another after Prune?
4. **Let-generalization of float literals**: `pi = 3.14159` becomes polymorphic `float`. Is the
   extra specialization (one CAF per format used) acceptable, or should a module-level float
   literal default to `Float` when unannotated?
5. **Interface files**: exposed values change type (`float` instead of `Float`). Does anything
   downstream (docs.json, elm-doc-preview) care?
6. **Tooling**: elm-test-rs (Stage 1 of the bootstrap), elm-review and the doc tools run stock Elm
   0.19.1, which cannot type-check eco/core code. eco.json projects need eco's own test path, and
   the compiler itself cannot use the new formats while stock Elm builds it.
7. **Error placement for T5**: a literal range error from inside an elm package must be reported at
   the eco call site that chose the type. Which site, when the choice passes through several
   generic functions?
8. **Phase 2 of W4** demotes edges with an unconstrained variable to equality, so a lambda-bound
   `a` used at `Int8` and `Int16` becomes `Int16` (04, "Coherence"). Is that the most useful
   answer, or should such variables also take the least solution?
9. **Duplicate code across cores**: is merging identical specializations needed before two-core
   programs ship, or only as an optimization later?
