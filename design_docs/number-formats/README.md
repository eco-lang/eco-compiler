# Number formats: a richer numeric scheme for eco

**Status: design sketch (2026-12-16).** No code exists yet; nothing here is decided beyond the
direction. The sketch came out of a design discussion and records what is known about how
workable the idea is, where it breaks, and the rules it needs.

## The idea

Elm has two number types, `Int` and `Float`, joined by the pseudo-typeclass `number`. In eco both
are 64-bit. This sketch adds more integer and float formats (`Int8` … `Int32`, `Word8` …
`Word32`, `Float32`) through a new core, **eco/core**, used by projects with an `eco.json`:

- eco/core adds two pseudo-typeclasses, `int` and `float`, both inside `number`, and types the
  math functions over them (`(//) : int -> int -> int`, `sqrt : float -> float`), so one function
  serves every width.
- `Int` and `Float` stay as the 64-bit defaults; an `int` or `float` variable left open after
  monomorphization defaults to them, as `number` defaults to `Int` today.
- elm/core stays, namespaced beside eco/core. Everything built on it (existing applications and
  every published package) is type-checked and compiled exactly as today, and calls between the
  two cores work wherever the types at the boundary match.
- An optional extension lets values widen implicitly, losslessly, at value-flow sites, with rules
  that keep the program's meaning independent of the type checker's solving order.

## Files

| File | Contents |
|---|---|
| [01-two-cores.md](01-two-cores.md) | Namespaced elm/core and eco/core in one program: type identity, the per-application `Int` mapping, a JS-exact mode, calling across |
| [02-types-and-classes.md](02-types-and-classes.md) | The numeric types, the `int`/`float` classes, naming, unification, literals, defaulting, Basics signatures, run-time semantics |
| [03-automatic-widening.md](03-automatic-widening.md) | Implicit lossless widening: why naive casting is incoherent, and a sound, coherent rule set |
| [04-examples.md](04-examples.md) | eco/core code under those rules, including the rough edges |
| [05-representation-and-codegen.md](05-representation-and-codegen.md) | SSA/ABI/heap representation, slot kinds, kernels, and the JS and JVM backends |
| [06-staging-and-open-questions.md](06-staging-and-open-questions.md) | A staged path, what each stage proves, and the open questions |

## Summary of findings

**Workable:**

- **The type system stays sound without casts.** `(+) : int -> int -> int` makes
  `Int16 + Int32` a type error, which is the wanted behaviour; explicit conversion plus polymorphic
  literals is the baseline (as in Rust, Haskell, OCaml).
- **The monomorphizer already does the hard part.** It carries an undecided `number` variable
  (`Mono.CNumber`) through specialization and closes leftovers to `MInt` in Prune
  (`compiler/src/Compiler/IR/Mono.elm:192-210`). `int` and `float` are two more such classes.
- **The heap needs almost nothing.** Narrow types live at their real width in SSA and widen into
  the existing 64-bit slots and 2-bit kinds at the heap boundary. The GC only tests kind `== 0`.
- **elm/core code is untouched**, because it keeps its own namespaced core and its own rules.
- **Implicit widening can be made coherent** by restricting it to lossless, shallow widening
  between numeric atoms, solved as a least solution over a finite order after unification.

**Hard, or needing a decision:**

- Two cores can coexist only if their **type constructors are identified** (`Maybe`, `List`,
  `Cmd`, …), with only functions namespaced, and `Int`/`Float` identified per application.
- **Making all of Basics polymorphic** sends every arithmetic call site through the `number`
  machinery, historically eco's most bug-prone area (`plans/let-number-*`,
  `plans/number-quiescence-*`).
- **The JavaScript backend is untyped** (it generates from `Opt`, before monomorphization), so it
  cannot wrap `Int8` arithmetic without typed generation.
- **Narrow types save no memory** until arrays store unboxed elements; today JsArray is all-boxed.
- **Third-party tooling runs stock Elm** (elm-test-rs Stage 1, elm-review, doc tools), which
  cannot type-check eco/core code.
- **`Word64`** needs a fourth unboxed kind; it is deferred.

## Related documents

- `design_docs/float-semantics.md`: eco's IEEE `Float` model, which `Float32` follows.
- `design_docs/elm-divergence.md`: where eco's `Int` already differs from Elm on JS
  (`x // 0 == 0`, 64-bit wrapping).
- `design_docs/invariants.csv`: REP_ABI_002, REP_BOUNDARY_001/002, REP_HEAP_002, HEAP_019,
  CGEN_026, MONO_006, MONO_028 are the invariants this design touches.
