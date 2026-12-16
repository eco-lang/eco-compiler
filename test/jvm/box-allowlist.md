# JVM box allow-list

The causes of primitive boxes (a boxed Int, Float or Char) that the JVM backend may keep, each with
its reason and evidence, and the causes still present that a phase-4 sub-plan is to remove.
Native's target is REP_BOX_002 (no program boxes a primitive at all); phase 4 aims for the same on
the JVM (`plans/jvm-phase4-00-master.md`, G14), so this list starts short and only shrinks.

Read by three tools (patterns in the fenced `box-allowlist` blocks below; the prose is not read):

| Block | Read by | Subject a pattern must match (glob: `*` any text, `?` one character) |
|---|---|---|
| `box-allowlist runtime` | the census agent's forbid mode (`run-jvm-e2e.js --box-forbid`, agent option `forbid`), `check-jvm-kernel-boxing.sh` | `<cause> @ <class>.<method>` (causes: `test/jvm/tools/boxcensus/README.md`) |
| `box-allowlist static` | `test/scripts/jvm-box-census-static.py` (exits 1 on a count outside it) | `<box\|unbox> <code> <cause>` (codes: the script's header) |

Evidence numbers are the phase-4 box census's baseline of 2026-12-13 unless a section gives the
final run's (eco-jvmc `36fc7136…`, runtime jar `e1fd272c…`); the phase-4 report they came from was
removed from design_docs/ (git history keeps it). The design behind this list is
`design_docs/jvm-backend/values-and-shapes.md` §8.

## 1. Legitimately unavoidable on the JVM

### W1/W2: layouts and functions wider than the JVM allows

A record or constructor with more than 125 slots has no generated shape class (JVM_SHAPE_003: a
constructor descriptor has at most 255 slots and a `long` or `double` takes two); it is a
`GenericRecord`/`GenericCustom` over an `Object[]`, built by `Rt.record/custom` (W1, a box per
primitive field) and read by unboxing (W2). A function with more than 255 parameter slots takes
one `Object[]` (JVM_CGEN_004): its callers box every primitive argument and its body unboxes them.

- Evidence: static, corpus W1 4,560 boxes and W2 2,249 unboxes, all in five test programs
  (`WideRecord600/1100Test`, `WideCtor1100Test`, `WideClosureArity2047Test`,
  `WideRecordDecoder300Test`); the compiler (M1) has none. Run time: 6,240 boxes in four of those
  programs, none anywhere else.
- Critically: not strictly unavoidable. A wide object could keep parallel typed arrays
  (`long[]`, `double[]`, `int[]`, `Object[]`, the slot's kind deciding which), and a wide function
  could take one array per kind. Not planned: no real program has such a layout, and the
  representation would add a second wide path to printer, equality and hashing. Revisit if a
  program outside the test suite shows one.

### W3: the array convention for wide applications

A closure stage of more than 8 parameters has no typed entry (R stops at 2 arguments, the program set P
at 8, design_docs/jvm-backend/closures-and-calls.md §5): its callers pass its arguments in one `Object[]` (`Closure.apply`, the target's
`sat`, design_docs/jvm-backend/closures-and-calls.md §6.8), boxing each primitive argument once. The same holds for a saturating
application that reaches such a stage through a generic `Pap`, and for a guarded program-entry site
(`Fn.call_S`, 5–8 arguments) whose receiver turns out to be a generic `Pap` (the slow path
`Fn.boxed_S`, e.g. `WideClosurePap27bTest`'s `boxed_JJJJJJJ_O`): the Pap holds boxed values (G5) and
concatenates into the wide target's `sat`.

- Evidence (final run, README.md §6.4): run time E2E 1,484 boxes in 4 programs
  (WideClosureArity2047/300/63Test, WideClosurePap27bTest), stress 0, the compiler run 0, the
  benchmarks 0; static corpus 1,566 (the same wide-closure tests), M1 2 (sites never run by the
  HashTypedTest compile).
- Critically: removable by entries taking one array per kind (`long[]`, `double[]`, `int[]`,
  `Object[]`), the same change W1 would need; not planned for the same reason (test programs only).

### U1: under-application through a typed entry

A typed entry (a kernel's or the base's `call_<sig>`) given fewer arguments than the closure's stage
takes builds a generic `eco.runtime.Pap`, which holds boxed values (G5): each raw Int/Float/Char
argument is boxed once (`Closure.holdJ/D/C`, the census's `U1 under-application`). It arises where
staging eta-expands a callback past the kernel's call arity, e.g. a fold whose accumulator is a
function (`KernelCallOverAppliedTest`: `String.foldl (\_ acc -> acc) String.reverse "x" "abc"`, a stage
of three called with two). Natively the PAP keeps the Char unboxed.

- Evidence (final run): run time E2E 485 boxes in 24 programs (KernelCallOverAppliedTest 1; the most in
  the wide-record decoder, GC-report and wide-closure tests, whose curried constructors and steps
  are applied one Int at a time), stress 0, the compiler compiling HashTypedTest 418
  (all `Closure.holdJ`: an Int given to a curried closure through `call_J_O`), the benchmarks 0.
  Static: none (the box is in the runtime).
- What would remove it: a generic Pap with typed held slots — parallel primitive storage (`long[]`)
  plus a per-slot kind mask, and typed tails (`sat_<x>_<y>`, design_docs/jvm-backend/closures-and-calls.md §7.1) that read held
  primitives raw. Not built in phase 4 (coordinator's ruling): a known, sized gap.

### K3: kernels applying a callback of three or more arguments

A kernel applying a callback of three or more arguments passes them in one `Object[]` (generic apply:
`Closure.apply`/`sat`); each primitive argument is boxed once per call. R has typed entries for one
and two arguments only: three arguments would need 4³ = 64 signatures per result kind (256 with
results), and every closure class would carry them in its vtable. Sites: Json `map3..map8`
(`Decoders.runDecoder`), `List.map3..map5` (`ListOps.mapN` with three or more lists).

- Evidence (final run): stress 150 boxes in 2 programs (JsonRoundtripIndex, JsonRoundtripObject:
  Json `map3+`), E2E 23 in 3 programs, the compiler run 0, the benchmarks 0. `ListOps.mapN` applies a
  curried callback stage by stage through typed entries and reaches `ApplyArgs` only for a stage of
  three or more arguments.
- What would remove it: a raw-bits apply convention, as native's words plus kinds: the kernel passes a
  `long[]` of raw bits and a kind mask (or the callback's generated class exposes
  `satRaw(long[] bits, Object[] refs)`), and generated classes read primitives from the bits.

```box-allowlist runtime
W1 * @ *            # layouts over 125 slots, functions over 255 parameter slots (JVM_SHAPE_003, JVM_CGEN_004)
W3 * @ *            # the array convention: stages over 8 parameters, wide stages through a generic Pap (§1 W3)
U1 * @ *            # under-application through a typed entry: raw arguments held by a generic Pap (G5, §1 U1)
K3 * @ *            # a kernel applying a callback of three or more arguments: one Object[] (§1 K3)
```

Nothing else is allowed at run time: forbid mode fails every other box. The JVM runner's `-- BOXES: n`
bound counts only the boxes outside this block (`run-jvm-e2e.js --help`, `--enforce-boxes`).

## 2. Examined and not allowed

| Candidate (`design_docs/jvm-backend/values-and-shapes.md` §8.3) | Why it is not on the list |
|---|---|
| An erased type variable (a join, a return, a direct call through `!eco.value`) | MONO_028/029: an Int never flows through one. Static census: **0** boxes at joins, returns, direct calls, globals and heap slots (codes J1, R1, C1, G1, F1) in the corpus and the compiler; run time: none. Allowing it would only hide a regression. |
| `Debug.log`/`Debug.toString` of a primitive (D1, the printer's boxed view) | Native prints through typed entries. Removed by sub-plan 05 (`Rt.dbg2J/D/C`, the printer's typed slot reads) with 03's lowering: run time 1,548 → 0. |
| The printer, equality, hashing and Json walking shapes generically (S1 `get(i)`/`head()`) | A walker can ask `kind(i)` and call the typed getter, as most already do (`design_docs/jvm-backend/values-and-shapes.md` §8.1); FORBID_LAYOUT_001 is native's equivalent. Sub-plan 05. |
| Port and flags codecs (`PortJson`, `Flags`) | Natively zero (PLAT_MSG_001, HEAP_046: payloads and messages are a word plus a kind). Run time: a handful per port test. Sub-plans 05 and 08. |
| Java-internal tables (KI: `Map<Long, …>`, `ArrayDeque<Long>`, formatting) | Not Elm values, but they allocate and natively do not exist. Removed by sub-plan 05: `eco.runtime.LongMap`/`LongSet`/`LongDeque`/`LongLongMap` (E2E 1.89 M → 55). |
| Host API (`PortHost`: a Java host receives `Object`) | A documented boxed contract natively (REP_BOX_001 (2)), but no box was measured there (the E2E port tests' boxes are all elsewhere). Add it here only with a measured site. |

## 3. Present today, to be removed

The run-time causes of the baseline, by owner. The forbid mode fails on all of them; the static
block below lists the generated-code ones so that the static gate passes today and is tightened by
deleting a line when its sub-plan lands.

| Cause (run time) | E2E boxes (share) | Compiler run | Removed by |
|---|---:|---:|---|
| `A1 apply-arg`, `E1 entry-result`, `P1 pap-capture` (closure application, entry stubs, captures) | 69.2 M (44.5%) | 12.0 M (78%) | 02 closure runtime, 03 closure lowering |
| `KJ elm.String` (Char to `String.foldl/foldr/any/all/map/filter` callbacks) | 33.3 M (21.4%) → **7** (04: typed entries `call_C_C`/`call_C_O`/`call_C?_?`; the 7 are the final box of a fold whose boxed Int accumulator was folded raw, one per call) | 0.27 M | 04 kernel callbacks — **done** |
| `KJ elm.Json` (`addEntry_Int/_Float/_Char` boxed the entry for the encoder callback) | 0.12 M → **0** (`call_J_O`/`call_D_O`/`call_C_O`) | | 04 kernel callbacks — **done** |
| `K1 kernel-arg[String.foldl / FNV.hash / JsArray.foldl…]`, `L1`, `RJ ListOps` | 10.3 M → **127** K1 (JsArray.foldl/foldr 106: `Array.foldl` chains, see the static block; String.foldl/foldr 7), L1 14, `RJ ListOps` 14 (the final box of `ListOps.foldl` over a boxed Int accumulator folded raw: one per call) | 0.08 M (compiler jar of 01:39 is pre-twins) | 07 kernel twins (design_docs/jvm-backend/closures-and-calls.md §14), 04 — **done** but for the rows named |
| `S1 shape-get` residue after 05 and 06 | 0.38 M → 29.9 K E2E, stress 0.54 M → 37.7 K → **0** (08: the printer reads typed slots raw, `Printer.toStringTypedSlotRaw`; `dynamic.Walker` slots are (kind, bits, ref); io kernels read arguments by kind, `eco.kernel.system.io.Args`; the platform reads `(model, cmd)` by kind; Json `Decoders.payload` by kind) | 4,848 | 08 state holders — **done** (design_docs/jvm-backend/values-and-shapes.md §6) |
| `KJ elm.Parser` (`isSubChar`: the Char to the predicate), `KJ elm.Bytes` (`decode`: the offset 0 to the decoder) | 0.62 M → **0** (`call_C_O`, `call_OJ_O`) | | 04 kernel callbacks — **done** |
| `KJ elm.JsArray` after 06 (callback arguments: `callIndex`, `callIndexed*`, `foldStep*`, `callElem*`) | 0.48 M → **134** (typed entries per array kind × result kind; the 134 are the final box of `foldl/foldr` with a boxed Int/Float accumulator folded raw, one per call) | 0.45 M → 0 | 04 kernel callbacks — **done** |
| `RJ JsArrays` (`JsArrays.get` under `JsArray.unsafeGet`: its declared `Object` result boxed a primitive element, cause K2) | 32.6 K → **43** (twins `unsafeGet_Int$JO_J/_D/_C`; the 43 are in two programs at `JsArrays.get:102`, not attributed further (an `unsafeGet` whose result stays boxed, or a generic walker)) | 151 K (compiler jar of 01:39, pre-twins: falls with the next bootstrap) | 07 kernel twins — **done** |
| `KJ elm.Scheduler`, `eco.MVar`, `elm.Platform`, `eco.Dynamic`, `eco.FNV`, `elm.time.TimeManager`, `platform.Flags`/`PortJson`, `eco.Stream`, `io.stream.StreamTable`, `eco.FileSystem`, io/Http/Ws leftovers (Task payloads, MVar contents, port leaves, flags, Dynamic/Hashed payloads, stream queues, messages, model) | ~16 K E2E, ~31 K stress → **0** (a `KSlot` word-plus-kind; Task `kind`+`bits`; `SlotRow` for kernel-built aggregates; typed `PortListener`/`Ports.sendInt..`) | 0.5 K | 08 state holders — **done** (design_docs/jvm-backend/values-and-shapes.md §6) |
| `KI elm.regex.Engine`, `KI elm.http.HttpKernel` (`Map<String, Long>` intern and tracker tables: one box per compiled pattern or tracked request) | 55 → **0** (`eco.kernel.system.io.StringLongMap`) | 0 | 08 — **done** |
| `KJ elm.Debug` (`toString_typed_Int/_Float/_Char` box the raw value for the typed printer's boxed slot path) | 57 → **0** (raw-slot entry `Printer.toStringTypedSlotRaw`) | | 08 — **done** |
| `RJ SlotRow` (a kernel-built layout of 4–125 slots that the program has no class for, F9: `Dict String Int` flags build `RBNode` layout `C:OOJOO`, which the program never constructs or projects typed, so `Shapes.custom(tag, SlotRow)` falls back to `GenericCustom` over boxed values) | 4 (eco-divergence/FlagsNativeTypesTest) → **0** | | **closed** (README.md §6.4, §6.4): `eco-jvmc` emits a shape class for every layout the module's `eco.type_table` names (JVM_SHAPE_003) |
| `RC Closure` (base typed entries boxing for a closure that does not override them) | 16.7 K (16.4 K `call_J_O` from GENERATED code, `ParserRopeSourceTest` 16 K: a `J_O` site calling a closure of another stage) | 0.96 K | 03 (generated call sites), not a kernel callback: kernels call the entry of the kinds they hold (G8) |

```box-allowlist static
# Legitimately unavoidable (section 1)
box W1 *             # layouts over 125 slots
unbox W2 *           # functions over 255 parameter slots; reads of wide generic objects
# What remains after sub-plans 03-07 (README.md §6.4), each with its reason
# 03 landed (design_docs/jvm-backend/closures-and-calls.md): what remains of A1/A2/E1/E2/T2 is the generic path every closure keeps
# (G2): a closure class's boxed entry call<N>/sat unboxes its arguments and boxes its result (E1/E2,
# one per class, reached only through Closure.apply, the base entries and kernels); the entry choice
# boxes at a site of more than four arguments (Closure.apply: the wide-closure tests) or of a
# signature outside R and P, and eco/program/Fn's entries box for their base (A1/A2); a template
# reading a capture of a generic Pap unboxes heldValue (T2). P1 is gone (typed capture fields).
# Their run-time counts are in README.md §6.4, §6.4.
box W3 *             # the array convention (section 1 W3): elements of the Object[] given to Closure.apply by generated code (stages over 8; Fn's default above 4); corpus 1,566 (wide-closure tests), M1 2
box A1 *             # entry choice: a signature outside R and P; Fn's typed-entry defaults (corpus 48, M1 20)
unbox A2 *           # idem, results
box E1 *             # boxed entries call<N>/sat of closure classes (the generic path)
unbox E2 *           # idem, arguments
unbox T2 *           # eco.project.closure of a generic Pap (heldValue)
# 07 and 08 landed (design_docs/jvm-backend/closures-and-calls.md §14): K1/K2 fell from corpus 384/344, M1 106/28 to 0/0 (the last
# 7 String-fold sites take their twin since a Debug.log of a typed result is lowered raw); L1/L2 to
# 0/0 (ListOps.foldlJ/D/C, foldrJ/D/C take a primitive accumulator raw). Neither is allowed now.
box S1 *             # the generic get(i) of generated shapes: per slot, a static count only (the accessor exists for walkers; 05 moved its hot callers to typed getters)
unbox S2 *           # create(Object[]) of generated shapes: per slot, idem (kernels use typed factories)
unbox F2 *           # 2 sites, not closures: the compiler's own eco.unbox of a Just payload projected with layout [0] (O) from a constant Nothing (eco.constant Empty), in the Just branch of a case on that constant, which never runs (UnboxWrapperNothingTest, EmbeddedNothingInCustomTypeTest: `case Nothing of Just n -> n`); run time 0
```
