---
status: partial
updated: 2026-12-12
remaining: "Part D of sub-plan 08: `eco make --output=x.jar` as an output kind (Terminal/Make.elm Output variant selecting the JVM profile, hand-off to the lowering, runtime jar bundled or on Class-Path; today `.jar` still gives a native executable) and adding `jvm-e2e` to `full` with the `_full_*` optional-suite pattern. Everything else is done: G1 961/961 and G2 78/78 on JDK 27, JVM_* invariants, theory page, user doc."
---

# JVM backend — master plan

A new Eco backend that lowers eco-dialect MLIR bytecode directly to JVM class files, with a
minimal Java kernel for elm/core, proven by running the elm/core-only E2E tests on a JVM.

This file is the master plan. It fixes the scope, the architecture decisions every sub-plan
obeys, the phase order and the orchestration protocol. Each phase has its own sub-plan:

| # | Sub-plan | What it delivers |
|---|---|---|
| 01 | [jvm-backend-01-toolchain.md](jvm-backend-01-toolchain.md) | Pinned JDK 27, directory layout, CMake targets |
| 02 | [jvm-backend-02-profile-and-corpus.md](jvm-backend-02-profile-and-corpus.md) | JVM compiler-config profile, in-scope test manifest, fresh MLIR corpus, op census |
| 03 | [jvm-backend-03-runtime.md](jvm-backend-03-runtime.md) | Java runtime core: values, closures, apply, equality, compare, typed debug printer, program entry |
| 04 | [jvm-backend-04-classfile.md](jvm-backend-04-classfile.md) | C++ class-file and jar writer |
| 05 | [jvm-backend-05-lowering.md](jvm-backend-05-lowering.md) | C++ lowering eco dialect → JVM bytecode, tool `eco-jvmc` |
| 06 | [jvm-backend-06-kernel.md](jvm-backend-06-kernel.md) | Java elm/core kernel, `VirtualDom.text` stub, Platform/Scheduler |
| 07 | [jvm-backend-07-e2e-runner.md](jvm-backend-07-e2e-runner.md) | JVM E2E runner and CMake target |
| 08 | [jvm-backend-08-burn-down-and-integration.md](jvm-backend-08-burn-down-and-integration.md) | Failure burn-down to green, invariants, theory docs, `--output=x.jar` |

Research behind this plan (read the relevant one before implementing a phase):
`design_docs/jvm-backend/research/R1-dialect.md` (every op, types, control flow, attributes),
`R2-e2e.md` (harness, directives, test classification), `R3-kernel.md` (kernel surface and exact
semantics), `R4-handoff-build.md` (bytecode hand-off, `ecogen` template, CMake, pinning), plus the
TSVs beside them.

## Requirements (from the user, 2026-12-12)

1. A minimal kernel for Java, elm/core only for the first pass, written in Java.
2. The existing eco-dialect MLIR bytecode stays the starting point of the lowering.
3. Eco dialect lowers to JVM bytecode directly, not through Java source.
4. The E2E tests that consume only elm/core or pure Elm run and pass on a JVM.
5. Target the latest available Java: **Java 27** (GA; Temurin `jdk-27.0.1.1+4`), class-file major
   version 71.

## Scope

In scope: programs whose compiled MLIR references only elm/core kernels, plus the one
`Elm_Kernel_VirtualDom_text` call that every `main = Html.text "..."` test makes (its result is
discarded; a stub suffices). R2 counts 986 such tests across the suites, 655 of them in
`test/elm`.

**Gate G1 (the deliverable):** every in-scope `Html.text` test in the suites the `test` binary
registers compiles under the JVM profile, lowers, runs on JDK 27 and passes its directives. The
authoritative list is the manifest produced by sub-plan 02.

**Gate G2 (stretch, after G1):** `Platform.worker` programs without ports whose fresh MLIR
references no non-core kernel. R2 found 109 workers whose only Json use is compiler-generated
flags or port codecs; whether any is Json-free under the current compiler is decided by the
manifest. Workers that need Json are out of scope for this pass.

Out of scope: elm/json, elm/bytes, elm/html beyond the text stub, eco/system, ports, the
bootstrap (self-compiling to the JVM), performance work, Windows and macOS packaging.

## Architecture decisions

Every sub-plan obeys these. A sub-plan that needs to change one stops and reports to the master.

**D1. The lowering is C++, beside the existing backend** (`runtime/src/codegen/jvm/`). It reuses
the MLIR bytecode parser, the eco dialect and its verifiers, so there is one reader of the
bytecode and one definition of the dialect (THEORY.md: one fact, one derivation; one `eco` tool).
The rejected alternative is a Java lowering with a second MLIR bytecode reader: MLIR bytecode is
not a stable interchange format outside MLIR's own libraries, and a second reader drifts.
The cost is a hand-written class-file writer (sub-plan 04), which the JVM specification pins
exactly and the JVM's own verifier checks.

**D2. First a standalone tool, then an output kind.** `eco-jvmc in.mlir -o out.jar` (template:
`ecogen`, which links only EcoDialect + MLIR IR/Parser, no LLVM lowering). The front end already
produces bytecode from the JS-hosted compiler with no C++. `eco make --output=x.jar` is the last
phase (sub-plan 08), because today that name silently builds a native executable.

**D3. A JVM compiler-config profile, not a second dialect.** The compiler's default configuration
emits ops that expose the native value word (`eco.tag_word`, `untag`, `word_tag`, `is_word`,
`constant.spare`, `hashed.view`), `$sret` multi-result functions, chunked lists and span
templates. A JVM reference cannot carry tag bits. The JVM path compiles with a named profile that
switches those options off (`repr.taggedUnions`, `nullableMaybe`, `nullableUser`,
`eraseWrappers`, `hashedSpine`, `hashIntrinsic`, `sretResults`/`psplitParams`/`sretFresh`/
`sretTailFuncs`, `list.chunks`, span/bytes fusion, and whatever else sub-plan 02's census shows).
Switches are existing compiler config and already key the settings hash, so this fits the theory:
the compiler decides, the backend transcribes. The lowering **rejects** any op outside its
supported set with an error naming the op and the config switch that produces it. It never
skips one silently.

**D4. JVM representation model.** The four native models (ABI, SSA, heap, logical) collapse on
the JVM to two, and the plan names them so nobody infers one from the other:

| Elm value | In a method (SSA) and at calls (ABI) | In an object field, closure slot, array element (heap) |
|---|---|---|
| Int | `long` | `java.lang.Long` |
| Float | `double` | `java.lang.Double` |
| Char | `int` (code point) | `eco.runtime.ElmChar` |
| Bool | `int` 0/1 for `i1`; `!eco.value` Bool is `Boolean.TRUE`/`FALSE` | `Boolean.TRUE`/`FALSE` |
| everything else (`!eco.value`) | `java.lang.Object` | `java.lang.Object` |

- Heap fields are uniformly boxed in this pass. `slot_kinds`, `unboxed_bitmap` and `head_kind`
  are not read for layout; a construct boxes a primitive operand and a projection unboxes to its
  result type. Specialized unboxed classes are a later optimization.
- `Boolean.TRUE`/`FALSE` are the only Bool objects: always `Boolean.valueOf`, never `new`.
- `eco.constant` Empty is one singleton, `eco.runtime.Empty.INSTANCE`, shared by `()`, `{}`,
  `[]`, `Nothing` and `""`, exactly as the native word `0x6` is. No zero-length `String`, empty
  record or zero-field object ever exists beside it: every producer returns the singleton.
  String kernels convert at their boundary (`Empty` ↔ `""`).
- Nullary constructors (`eco.constant.null_cons tag`) are interned singletons per tag
  (`NullCons.of(tag)`), never heap `Custom` objects with zero fields.
- `eco.get_tag` is a runtime call returning the same numbers as native: Custom → its tag,
  `TRUE` → 1, `FALSE` → 0, `NullCons` → index, `Empty` → 0xFFFD.
- Strings are `java.lang.String` (UTF-16, same as Elm). Lists are `Cons(head, tail)` ending in
  `Empty`. Tuples, records and customs are small final classes over `Object` fields / `Object[]`.
- SSA aggregates (`!eco.tuple2` etc., `eco.make.*`, `to_heap`, `from_heap`) are lowered as the
  heap objects themselves; `to_heap`/`from_heap` are identity.
- Objects are immutable once published, as natively. Closures are never mutated after
  construction except for `self_capture_indices`/`papCreateGroup` wiring before publication.

**D5. Closures.** One runtime class `eco.runtime.Closure` holding a `MethodHandle` to a generated
static "generic entry" (`Object entry(Object[] slots)`), the stage arity, and the applied values.
The lowering emits one generic entry per closure target that unboxes each slot to the target's
parameter type and calls the typed static method (the JVM analogue of
`__closure_wrapper_typed_*`). All applications go through one runtime `Closure.apply` that
handles under-, exact and over-saturation from the closure alone (generic apply is always
correct). A stamped or arity-proven fast path is an optimization that this pass may decline;
`_fast_evaluator`, `_capture_abi`, `remaining_arity` and `_stage_hint` may be ignored when the
result is still correct. Kernels apply closures only through `Closure.apply`.

**D6. Control flow.** Function bodies are single blocks with region ops only (`eco.case`,
`scf.while`, `scf.if`); there are no joinpoints, jumps or `cf` ops in compiler output. Every SSA
value gets its own local variable slot. All locals are initialised at method entry, so every
branch target has the same stack-map frame (full locals, empty stack). That makes
`StackMapTable` generation trivial and independent of liveness. `scf.while` lowers to a loop, so
Elm tail recursion does not grow the Java stack. Non-tail recursion runs on a dedicated thread
with a large stack (`-Xss`-independent: `new Thread(group, r, name, stackSize)`).

**D7. Class layout.** A whole program is partitioned deterministically into classes of bounded
size (constant pool and method count limits), with a symbol → (class, method, descriptor) map
built before any body is lowered. CAF memo slots (`eco.global __eco_caf$…` + `eco.caf_memo`
thunks) become lazily initialised static fields. Kernel symbols bind mechanically:
`Elm_Kernel_<Module>_<name>[_Int|_Float|_Char]` → `eco.kernel.elm.<Module>.<name>[_Int|…]` with
the descriptor derived from the declaration's MLIR signature (KERN_006: the compiler alone
decides the calling convention; the Java kernel must match it, and a mismatch is a link-time
`NoSuchMethodError`, which the runner reports as such).

**D8. Typed debug output.** `Debug.log` is the `eco.dbg` op, printed through the module's
`eco.type_table`. The lowering serialises the type table into the program (a static initialiser
calling `TypeTable.register`), and the Java printer walks values with it, reproducing native
output byte for byte (R3 §5). Float formatting is JavaScript `Number.toString`, hand-written.

**D9. Exactness over convenience.** Where Java's built-ins differ from Elm's semantics the
runtime carries its own implementation: Float printing, `//`/`modBy`/`remainderBy` by zero,
`String.trim`/`words` whitespace, `String.toInt`/`toFloat` grammar, per-code-point case mapping
with eco's Unicode tables, stable merge sort, IEEE Float equality, `compare` total order on
NaN. R1 §2.1 and R3 §§5–9 are the specification; the C++ kernel is the reference.

**D10. Java code is plain Java 27, no build tool and no third-party library.** `javac` driven
from CMake; tests of the Java runtime are small `main` programs. No Maven, Gradle or JUnit.

**D11. Where things live.**

| Path | Contents |
|---|---|
| `runtime/src/codegen/jvm/` | C++: class-file writer, lowering, `eco-jvmc.cpp` |
| `jvm/runtime/src/eco/runtime/` | Java runtime core |
| `jvm/kernel/src/eco/kernel/elm/` | Java elm/core kernel (+ `VirtualDom` stub) |
| `jvm/test/` | Java self-tests for runtime and kernel |
| `test/scripts/run-jvm-e2e.js` | E2E runner |
| `test/jvm/` | manifest of in-scope tests, JVM config profile, class-file writer tests |
| `build/jvm/` | all JVM build output (`eco-runtime.jar`, classes, per-test jars) |
| `design_docs/jvm-backend/` | research and design notes |

## Phases and dependencies

```
01 toolchain ──┬─► 03 runtime (Java) ──┬─► 06 kernel (Java) ─────────┐
               │                       │                             │
               ├─► 02 profile+corpus ──┼─► 05 lowering (C++) ────────┼─► 07 runner ─► 08 burn-down
               │                       │        ▲                    │
               └─► 04 class-file (C++) ─────────┘                    │
                                                                     └─► G1 green ─► integration
```

- 01 first, alone: everything needs a JDK.
- Then 02, 03 and 04 in parallel: they touch disjoint directories.
- 05 needs 04's writer and 03's runtime interface (the class and method names in sub-plan 03 §
  "Interface the lowering targets" are fixed there so 05 can start once 03's skeleton exists).
- 06 needs 03. It runs beside 05.
- 07 can be written against 02's manifest as soon as `eco-jvmc` produces any jar.
- 08 is a loop: run the gate once, bucket failures by cause, hand each bucket to an agent.

## Orchestration protocol

The master (Fable) plans, briefs, reviews and decides. Opus agents do all implementation.

- **One owner per directory at a time.** `git` does not work in this container, so there are no
  worktrees: parallel agents work in the one tree and must stay inside the directories their
  brief names. Shared files (`CMakeLists.txt` files, `deps/versions.env`,
  `design_docs/invariants.csv`) have a single owning agent per phase.
- **One C++ build at a time.** Only one agent runs `cmake --build build` at any moment. Java
  agents compile with `javac` into their own `build/jvm/<component>` directory.
- **Never two `test/test` binaries at once**; the JVM runner uses its own shadow tree
  (`build/test-jvm/`), never `build/test/`.
- **Scratch under `/tmp/jvm/<task>/`.** Never `rm -rf` a glob or a relative path.
- **Run a test command once**, tee to a file, then grep the file (CLAUDE.md).
- **Each agent reports**: what changed (files), the commands run and their real results, what it
  was unsure of, and any decision it needs. The master reads the diff before accepting.
- **Stop conditions for an agent:** an architecture decision above looks wrong; a change is
  needed outside its directories; an existing invariant in `design_docs/invariants.csv` would be
  broken; the compiler (Elm) would need changing beyond the config profile.
- Existing native behaviour must not change. No sub-plan edits the LLVM lowering, the runtime's
  allocator, or existing kernels. Before touching any codegen-adjacent file, read
  `design_docs/invariants.csv`.
- No commits unless the user asks; no commit-message files.

## Acceptance

1. `cmake --build build --target jvm-e2e` compiles, lowers and runs every test in the G1
   manifest on the pinned JDK 27 and reports all passing, with the count and the list.
2. Class files are emitted at major version 71 and pass the JVM's bytecode verifier
   (`-Xverify:all`).
3. `cmake --build build --target check` (the native gate) still passes: the new backend changed
   nothing native.
4. New invariants (`JVM_*`) are in `design_docs/invariants.csv`, and a theory page
   `design_docs/theory/backend/jvm-backend.md` describes the backend.
5. The master plan and sub-plans carry accurate `status`/`remaining`.

## Risks

| Risk | Mitigation |
|---|---|
| The JVM profile cannot switch off an op the tests need | Sub-plan 02 measures first; the lowering then supports that op, or the op's runtime model is designed explicitly (reported to master) |
| 64 KB method-size limit, 65,535 constant-pool limit | Partition classes (D7); for an oversized method, report it by name; splitting large bodies is a later step unless an in-scope test hits it |
| Deep non-tail recursion | Large-stack main thread (D6); a test that still overflows is reported, not hidden |
| Debug output drift from native | The printer is specified from the C++ code (R3 §5) and tested against the native runner's actual output on the same programs |
| Stale research numbers (the cached corpus is from 2026-11-30) | Sub-plan 02 regenerates the corpus with the current compiler; counts in research are relative weights only |
| Test sources ahead of the built compiler (26 compile failures seen) | The manifest records each exclusion with its reason; nothing is dropped silently |

## As built (2026-12-12)

The code is the authority; these notes record where it differs from the decisions above.
Theory: `design_docs/theory/backend/jvm-backend.md`. Invariants: `JVM_*` and SPAN_020 in
`design_docs/invariants.csv`. User guide: `docs/jvm-backend.md`.

- **Scope.** G1 is 961 `Html.text` programs and G2 is 78 `Platform.worker` programs without ports
  (`test/jvm/manifest.tsv`; 1,131 tests excluded, each with a reason). G2 exists because the current
  compiler registers worker flags by type id (`Elm_Kernel_Platform_registerFlagsType`) instead of
  generating a Json decoder, so workers use no Json kernel. Both gates pass in full on Temurin
  27.0.1.1+4 (class-file major 71, every class run with `-Xverify:all`).
- **D3 amended.** The profile is `test/jvm/eco-jvm-profile.json`. It keeps `list.chunks` **on**:
  eco's `List.map` calls its callback first to last (SPAN_014/015) only through the `eco.list.*`
  templates, which the lowering runs over plain Cons lists through `eco.runtime.ListOps`
  (JVM_LIST_001). It turns `aggPromote` off (on the JVM an aggregate is the heap object, so it buys
  nothing) and also `kernelGcLeaf`, `arrayTemplates` and the new switch `spanIntrinsics`. That switch
  is the one compiler change of the project (`Compiler/Config.elm`, `GenerateMlir/Expr.elm`
  `gateIntrinsic`/`spanIntrinsic`), default on, hash token `span=0` only when off, so native output
  and cache keys are unchanged (SPAN_020). The String `eco.span.length` left by `stringLengthOp` is
  lowered.
- **D5 amended.** A capture-free closure of arity at most 20 is one interned object per target,
  as natively (JVM_CLOSURE_002). A function with more than 255 parameter slots takes one `Object[]`
  (JVM_CGEN_004). `apply1..apply4` are the same logic as `Closure.apply`.
- **D6 amended.** "Every SSA value gets its own local" became: locals are shared by values of one
  JVM type whose live ranges do not overlap (linear scan), constants are re-emitted at each use, a
  projection used once is emitted at its use, and a single-use value consumed first by the next op
  stays on the operand stack. The frame is still uniform (JVM_CGEN_002). Method size is handled by
  these measures alone; no method is split (largest about 55 KB; JVM_CGEN_005).
- **D7 amended.** Partition budget: 40,000 estimated pool slots and 2,000 methods per class, halved
  and redone on a pool overflow. CAF memo slots are private static fields `<method>~caf` in the
  thunk's own class, not a `Globals` class (JVM_CGEN_006). Kernels used as values get their generic
  entries in class `eco/program/K`. Method names escape `~` and `. ; [ / < >` as `~XX`; no Java-keyword
  escape is used (no kernel needs one). The kernel ABI check is `test/scripts/jvm-check-kernel-abi.sh`.
- **D8.** As planned; `arg_type_ids` are plain type ids and are passed through unchanged
  (JVM_DBG_001). Worker flags arrive through `-Deco.flags=<json>` or `-Deco.flags.file=<path>`.
- **Targets:** `jvm-jdk`, `jvm-runtime`, `jvm-selftest`, `jvm-classfile-test`,
  `jvm-lowering-test`, `eco-jvmc`, `jvm-e2e` (G1; G2 with `node test/scripts/run-jvm-e2e.js --gate G2`).

**Acceptance status.** 1: done (`jvm-e2e` 961/961). 2: done. 3: the JVM work changed shared files
(the compiler switch, `cmake/EcoVersions.cmake`, root `CMakeLists.txt`,
`runtime/src/codegen/CMakeLists.txt`, `test/CMakeLists.txt`, `deps/versions.env`, `scripts/deps.sh`,
`docker/eco-dev.Dockerfile`); `elm-tests` and `full` were run on 2026-12-12 (results in sub-plan 08,
Part E). 4: done. 5: done. Not done: sub-plan 08 Part D (`eco make --output=x.jar`, `jvm-e2e` in
`full`).
