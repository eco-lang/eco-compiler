---
status: not-started
updated: 2026-12-13
---

# JVM backend phase 3 — master plan: a `jvm` dialect and per-layout classes

Phase 2 (`plans/jvm-phase2-00-master.md`) made the JVM a complete target. Phase 3 changes how
the backend is built and what it generates:

1. JVM bytecode becomes an MLIR dialect, `jvm`. Eco is lowered to it by conversion passes, and
   class files are emitted from it one op per instruction.
2. Heap objects stop being generic shapes with boxed fields. Each layout the monomorphized
   program defines gets a class with `long`, `double` and `int` fields for Int, Float and Char.

Phase-1 decisions D1–D11 and phase-2 decisions E1–E12 hold unless a decision below replaces one
(F5 replaces the "heap fields uniformly boxed" half of D4).

| # | Sub-plan | Delivers |
|---|---|---|
| 01 | [jvm-phase3-01-layout-attribute.md](jvm-phase3-01-layout-attribute.md) | Compiler: `layout` on projection ops behind a JVM-profile switch |
| 02 | [jvm-phase3-02-accessor-api.md](jvm-phase3-02-accessor-api.md) | Java: every user of the generic shapes goes through an accessor API (no behaviour change) |
| 03 | [jvm-phase3-03-dialect-and-emitter.md](jvm-phase3-03-dialect-and-emitter.md) | The `jvm` dialect, its verifier, the stack-form emitter, fixtures |
| 04 | [jvm-phase3-04-bridge.md](jvm-phase3-04-bridge.md) | The current lowering routed through the dialect; byte-identical jars |
| 05 | [jvm-phase3-05-conversion.md](jvm-phase3-05-conversion.md) | eco → `jvm` conversion passes, control flow, stackify |
| 06 | [jvm-phase3-06-switch-over.md](jvm-phase3-06-switch-over.md) | Class assembly, switch-over, deletion of the direct lowering, peepholes |
| 07 | [jvm-phase3-07-shape-runtime.md](jvm-phase3-07-shape-runtime.md) | Java: shape class hierarchy, fixed families, registry, kernel factories |
| 08 | [jvm-phase3-08-shape-lowering.md](jvm-phase3-08-shape-lowering.md) | Lowering: generated shape classes, typed construct, project and case |
| 09 | [jvm-phase3-09-gates-and-measure.md](jvm-phase3-09-gates-and-measure.md) | Burn-down of every gate, benchmarks, bootstrap |
| 10 | [jvm-phase3-10-close-out.md](jvm-phase3-10-close-out.md) | Invariants, theory, docs, native regression |

Research: `design_docs/jvm-backend/research3/RA-shapes.md` (layout facts, statistics, Java
inventory, baseline benchmarks in `RA-method/`), `RB-jvm-dialect.md` (dialect design, validated
mini-dialect, migration steps).

## Requirements (from the user, 2026-12-13)

1. Use the monomorphized eco dialect to generate specific classes for each kind of object, with
   unboxed native fields for Int, Float and Char, from the layouts eco already computes.
2. Model JVM bytecode ops as an MLIR dialect; lower eco to it; generate bytecode from it 1:1.
3. Fully implement and test.

## Decisions

**F1. One `jvm` op set, two forms.** A method is in SSA form or stack form, marked on the
method. SSA form is free SSA with block arguments; it is where conversion and optimisation
happen. Stack form is the same ops constrained to operand-stack order, with explicit
`jvm.load`/`store`/`dup`/`pop` and a locals table, no block arguments, each value used once from
the top of the stack, and an empty stack at every block end. A pass, `jvm-stackify`, takes SSA
form to stack form.

**F2. "1:1" is defined on stack form.** The emitter accepts stack form only and emits exactly
one instruction per op, in order. It decides encoding and nothing else: short or wide forms,
`ldc` variants, constant-pool indices, branch offsets and relaxation, switch padding, stack-map
frames, `max_stack`. Anything that chooses *which* instructions exist is a pass.

**F3. Classes, fields and methods are ops.** `jvm.class` (a symbol table), `jvm.field`,
`jvm.method`; member order is class-file order. References name owner and member with a
descriptor; the verifier checks them against in-module definitions and trusts external owners
(`eco.runtime.*`, kernels). Types: builtin `i32`/`i64`/`f32`/`f64`, `!jvm.ref<"Name">`,
`!jvm.array<T>`. The ops are generated from one TableGen table shared by dialect, verifier and
emitter.

**F4. The refactor is proven by byte identity, then by behaviour.** First a bridge makes the
existing lowering build stack-form ops instead of calling the class-file writer; the jars must be
byte-identical to today's for the whole corpus, the fixtures and the compiler. Only then is the
lowering rewritten as eco → `jvm` conversion patterns. That rewrite cannot be byte-identical; its
gate is every functional gate, the bootstrap fixed point, an unchanged symbol map and member
lists, total code size within 102% and no method over 60 KB.

**F5. One class per layout.** A layout is the ordered list of slot kinds (boxed, Int, Float,
Char) that `Types.elm` already computes. Records and custom constructors get one generated class
per distinct layout that appears in the program at a construct or a projection site
(`eco/program/shapes/…`, about 120 for the compiler, a median of 3 per test). List cells and
tuples use fixed families in the runtime (4 cons classes by head kind, 16 pair classes, 64
triple classes). Classes are keyed by layout, not by type: keying by type would multiply them
fifteenfold for no gain in field access.

**F6. The compiler tells the backend the layout at projections.** Today a projection carries
only a field index and a result type. The compiler knows the full layout at every site, so it
attaches it as a `layout` attribute on `eco.project.record`, `.custom`, `.tuple2`, `.tuple3`,
behind a config switch that is off by default and on in `Config.jvmProfile`. Default MLIR and its
settings hash do not change. The backend does not reconstruct layouts.

**F7. Typed sites are strict.** A typed projection is `checkcast` to the layout's class and a
`getfield`. There is no generic slow path. Soundness rests on two rules that become invariants:
every Java construction of a record, constructor, tuple or cons goes through the shape factory,
which picks the class from the runtime classes of the fields (`Long` → Int slot, `Double` →
Float, `ElmChar` → Char, anything else boxed); and a `Long`, `Double` or `ElmChar` only ever
stands for a value whose static type is Int, Float or Char (MONO_028). A violation is a
`ClassCastException`, loud, and the E2E suite and the bootstrap are the net. If the burn-down
finds a legitimate case where one value needs two layouts, it comes to the master with evidence.

**F8. Generic code uses accessors.** The printer, equality, comparison, hashing, port and flags
codecs, Json.Auto and Dynamic walk values through an abstract API on the shape bases: `tag`,
`arity()`, `kind(i)`, `get(i)` (boxes on demand), `getLong(i)`, `getDouble(i)`, `getChar(i)`.
Their output must not change by a byte.

**F9. Programs register their shapes; the factory falls back.** A program's class initialiser
registers each generated class by layout key. The factory returns an instance of the registered
class, or of a generic class implementing the same base when the program has no such layout
(then no typed site for it exists, so the generic class is never cast).

**F10. Out of scope, recorded with numbers.** Closures keep `Object[]` slots: argument and slot
arrays of closure application are 27.5% of the compiler's allocation, the largest single item,
and need a calling-convention phase of their own. `JsArray` stays `Object[]`. Bool stays
`Boolean.TRUE/FALSE` (it is boxed in every native layout too).

**F11. Determinism and the bootstrap are gates throughout.** Jar output stays deterministic;
`jvm-bootstrap` must reach its fixed point after the switch-over and again after shapes.

**F12. Measure.** The three micro-benchmarks and the compiler allocation profile in
`research3/RA-method/` are re-run after shapes land. The report states the change in time and
allocated bytes for each; no target number is promised in advance.

## Order

```
wave 1:  01 layout attribute (Elm + Ops.td)      │ 02 accessor API (Java)
wave 2:  03 dialect + emitter → 04 bridge        │ 07 shape runtime (Java, behind the accessor API)
wave 3:  05 conversion → 06 switch-over
wave 4:  08 shape lowering → 09 gates and measure → 10 close-out
```

01 goes first on the C++/Elm side because it edits `Ops.td`, which everything else links.
The C++ track (03 → 04 → 05 → 06 → 08) has one owner at a time. The Java track (02 → 07) runs
beside it; 07's classes stay unused by generated code until 08 lands.

## Orchestration

As phases 1 and 2 (`/tmp/jvm3/COMMON.md` carries the rules): Fable plans and reviews; Opus
agents implement; one owner per directory; every `cmake` call under `flock /tmp/jvm/cmake.lock`;
heavy jobs under `flock /tmp/jvm2/heavy.lock`; no test edited or weakened; native behaviour
unchanged and proven so.

Regression gates, all of which must hold at each step that changes generated code:
`jvm-selftest` (42 self-tests), `jvm-classfile-test` (81), `jvm-lowering-test` (15),
`run-jvm-fixtures.js` (235), `run-jvm-e2e.js --tier e2e` (1,913 pass, 6 skip), `--tier stress`
(115), `run-jar-output-tests` (9), kernel ABI checks, `jvm-bootstrap`.

## Acceptance

1. `eco-jvmc --emit=jvm-mlir` and `--emit=jvm-stack-mlir` print the dialect; `eco-jvmc` accepts
   stack-form `jvm` MLIR as input; the direct lowering is deleted.
2. The bridge step produced byte-identical jars (recorded with counts).
3. Records, constructors, tuples and list cells are instances of layout classes with primitive
   fields; no `Object[]`-backed record or constructor is created for a layout the program names.
4. Every regression gate above passes; `jvm-bootstrap` reaches its fixed point.
5. Benchmarks and the allocation profile are reported before and after.
6. `elm-tests` and native `full` pass; default MLIR is byte-identical.
7. Invariants, theory, docs and plan front matter are current.

## Risks

| Risk | Mitigation |
|---|---|
| The conversion rewrite regresses behaviour | Bridge first (byte identity), then rewrite against all gates; fixtures per stage |
| A value reaches a typed site in a generic or wrong-layout class | F7's two rules as invariants; a source guard that only the factory constructs shapes; E2E and bootstrap |
| Generic walkers change output | F8; printer/equality/hash self-tests and the full suite are byte-exact oracles |
| Lowering time or memory grows on the compiler module | Measured at each step (today about 4 s); emission streams class by class |
| 64 KB method limit after the rewrite | Size gate in F4; stackify keeps the current scheduling tricks |
| Class count and start-up | About 120 classes for the compiler; measured in 09 |
