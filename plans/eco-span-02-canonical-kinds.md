---
status: partial
updated: 2026-12-03
remaining: "G2 for compiled lambdas specialized under an erased type variable: closure-result conversion (deliverPrimitiveFromBoxed and the kernel result unboxing) kept in release code; see §Implementation P4/P5. task-chain workload not added."
---

# eco.span 02: Int, Float and Char always unboxed in containers, callbacks, Tasks and Decoders

**Outline.** Series: `plans/eco-span-*.md`. Design: `design_docs/span-fusion.md` §3.7 (line ~290).
Plan 01 is done (2026-12-02); this plan does not depend on it. Plans 03–05 depend on this one.
Reviewed adversarially against the code on 2026-12-02 (§Review log); every file:line below was checked
that day and may drift.

## Goal

Make two representation guarantees hold everywhere, check them, and let the runtime rely on them. The
span templates of plans 03–05 assume both: one loop body per element width, no conversion body, no
boxing at the callback.

- **G1, canonical element kinds.** Every list cell (`Cons`), list backing slot (`ListBacking`, through
  a `ConsChunk`) and JsArray slot (`ElmArray`) that holds an Int, Float or Char has that primitive's
  slot kind (01, 10 or 11). A kind-00 slot of these objects never holds a boxed `ElmInt`, `ElmFloat` or
  `ElmChar`.
- **G2, canonical closure kinds.** For every closure value of Elm type `T1 -> … -> R`, at every stage,
  each parameter and the result have the kind of their Elm type: i64, f64 or i32 for Int, Float or
  Char, and boxed for everything else, Bool included (REP_ABI_001).

And, decided 2026-12-02 (user): **G3, raw Task and Decoder payloads.** `Task.succeed`/`fail` and
`Json.Decode.succeed`/`null` hold an Int, Float or Char payload raw with its kind, and the Json decoder
interpreter carries values with their kinds instead of boxing each decoded number.

The rule behind G1 needs no static type. Under MONO_028 no number variable is ever erased to
`CEcoValue`, so a boxed `ElmInt` only ever has the static type Int. A kind-00 slot holding a
primitive-tagged object is therefore always a violation, whatever the container's element type. This is
the rule HEAP_046 already applies to JsArray (F5a, `validateArrayKind`).

## What it achieves

- **Correctness made checkable.** Compiled list loops already *assume* G1: the list-cursor expansion
  (`EcoListCursor.cpp:92–94` → `expandListCursorMarker`, `EcoBackend.cpp:2077–2226`) loads a head raw
  with no kind test, so a boxed Int there would be read as pointer bits. Today nothing checks G1; after
  this plan validate builds abort at the first violating store or copy.
- **Closures typed by construction.** G2 becomes a compile-time assertion, so plans 03–05 can call any
  callback with one fixed kind per width.
- **Dead conversion code removed** from release builds (P5): the kind-00 head unboxing and the
  boxed-result delivery paths.
- **Fewer allocations:** one box less per `Task.succeed`/`fail` of a primitive, and per Int/Float
  decoded by Json (`D.list D.int` today allocates an `ElmInt` per element, then rewraps).

## Current state (verified 2026-12-02)

**Compiled code never creates a boxed primitive in a container or closure:** construction kinds follow
SSA types (REP_BOUNDARY_002); `Expr.generateList` (`Expr.elm:1025`) takes each head's kind from the
static layout; compiled lambdas are specialized at their types.

**Polymorphic kernels** have one boxed implementation per instantiation, their type variables crossing
the ABI as `!eco.value` (REP_ABI_001); the compiler boxes with `Expr.boxToEcoValue` (`Expr.elm:1317`).
Exceptions are the suffix-selecting kernels (`Compiler/IR/Kernel/Abi.elm:62`): `List.cons`,
`List.map2`–`map5`, `Utils.compare`/`equal`/`notEqual`/`lt`/`le`/`gt`/`ge`, `Json.wrap`,
`JsArray.singleton`/`push`/`unsafeSet`, `MVar.put`, `Basics.add`/`sub`/`mul`/`pow`,
`String.fromNumber`. (`JsArray.initialize*` get their suffix differently: from the Int index parameter
plus `callInstanceResultType`, `GenerateMlir/KernelAbi.elm:310–313, 431`.)

**List store points** (all in `runtime/src/allocator/HeapHelpers.hpp` unless noted):
- `alloc::cons(Unboxable, HPointer, u8 kind)` `:578` (primary); `cons(…, bool head_is_boxed)` `:596`
  maps `false` to kind 1, so it can only express boxed or Int;
- `ListChainWriter` `:962` (`put` `:972–985`), `ListChainReverseWriter` `:1077` (write `:1108`),
  `listChunkChain` `:919`;
- `listFromUnboxables` `:1206` and the STL-vector overload `:1251`; `listFromInts`/`listFromFloats`
  `:1158/1180` (always raw);
- `eco_alloc_cons` (`RuntimeExports.cpp:486`), the compiled `eco_store_cons_head*` route
  (`EcoToLLVMHeap.cpp:452–468`), and inline cons allocation in lowered code (no C++ store point);
- `eco_scratch_finish` / `_fwd` (`RuntimeExports.cpp:4908/4867`). The chunk path stores every element
  under the caller's single `kind` and ignores the per-entry `s.kinds[]` (`:4922–4930`).

**Layouts and where the kind lives** (`Heap.hpp`): `Cons` `:666` (head kind in `header.unboxed`
bits 1:0); `ConsChunk` `:682` (element kind in `header.unboxed`, duplicating its backing's, agreement
unchecked); `ListBacking` `:697` (`header.unboxed`); `ElmArray` `:1206` (`header.unboxed`).

**Where the runtime tolerates a boxed primitive** (the paths P4 asserts and P5 removes):
- List heads: `listFirstElem` (`RuntimeExports.cpp:4668`) and `eco_cons_head_i64/_f64/_char`
  (`:4688/4705/4722`) unbox a kind-00 head. `ListHeadOpLowering` (`EcoToLLVMHeap.cpp:491–545`) uses
  them only for head reads outside list-cursor loops; the cursor path is already non-tolerant.
- Closure results: `deliverPrimitiveFromBoxed` (`RuntimeExports.cpp:2353`), called from
  `tryInvokeSaturatedDirect` (`:2435`) and `invokeSaturatedTyped` (`:2983`).
- Kernel callback results and list heads unboxed with `DirectCall::unbox`
  (`elm-kernel-cpp/src/DirectCall.hpp:131–139`): `kernelListMapN` head `ListExports.cpp:331`, result
  `:337`; `JsArrayExports.cpp:221`; `StringExports.cpp:315` and the String fold accumulators
  `:437/444/471/478`.
- JsArray `initializeFromList_Int_Int`/`_Int_Float`/`_Int_Char` (`JsArrayExports.cpp:1085–1095`)
  unbox a boxed list head at `JsArray.cpp:27`.

**What stays (D5):** argument conversion from a caller's kind to a closure slot's kind —
`spliceArgsForSaturatedCall` (`RuntimeExports.cpp:2722`), `convertArgToSlotKind` (`:2614`, used by
`eco_pap_extend_l`, REP_CLOSURE_002) — and `DirectCall::box` (`:143–150`). Kernels holding genuinely
boxed values (`eco_apply_closure`/`_typed` with `desired_kind` 0) keep calling through them.
`arrayKindOf`/`convertToKind`/`arrayPushConverted` (`HeapHelpers.hpp:1941/1957/1983`) stay: they are
how a polymorphic kernel stores an `a` into an array. `ListOps::SpineShape` (`ListOps.cpp:12–40`) is
not a tolerance: a non-uniform spine just falls back to cons cells.

**Task** already supports raw payloads: `allocTaskUnboxed` (`HeapHelpers.hpp:2067`) stores one with
its kind in `header.unboxed`; `Scheduler::taskSucceedKind` (`Scheduler.cpp:205`) builds one (callers:
eco/system `Core.cpp:60`, `eco-kernel-cpp/src/eco-kernel/KernelHelpers.hpp:178,185`). The stepper
delivers a raw `Succeed` or `Fail` payload through one shared branch (`Scheduler.cpp:945–992`) with
`eco_apply_closure_eval` and the payload's kind. Every other reader handles `header.unboxed`: GC scans
(`NurserySpace.cpp:1704`, `NurseryParallel.cpp:562`, `NurseryChildWalk.hpp:100`,
`HeapChildWalk.hpp:127`, `OldGenSpace.cpp:3279/6739`); `PlatformRuntime.cpp:293–296, 425–427, 643–645`
(effect-manager state) already `assert(kind == 0)`; `Debug.toString` prints `<task>` without reading
it. But `Elm_Kernel_Scheduler_succeed`/`fail` (`SchedulerExports.cpp:16/23`) call the boxed
`taskSucceed`/`taskFail`, and there is no `taskFailKind`.

**Json decoders** (`elm-kernel-cpp/src/json/JsonExports.cpp`; `runDecoder` `:1137–1629`, ~490 lines)
are interpreted with every value boxed:

| Ctor | Today |
|---|---|
| STRING, BOOL, VALUE | `makeOk` (`:165`) of a boxed value |
| INT, FLOAT (`:1183/1205`) | `allocInt`/`allocFloat`, then `makeOk`: one box per number |
| NULL, SUCCEED (`:1461`) | `makeOk(decoder->values[0].p)`; payload stored boxed by `makeDecoder1` (`:1022`) |
| LIST (`:1232`) | kind from `decodedSlot` (`:1002`, reads the tag); chunk path finishes with the last element's kind |
| ARRAY | `decodedSlot` of `elements[0]`, then `jsArrayFromSlice` (`:615`) unboxes per kind |
| FIELD, INDEX, ONEOF | pass the inner result through |
| KEYVALUE | `decodedSlot`; tuple field b kinded |
| ANDTHEN, MAP1–MAP8 | callback via `eco_apply_closure`, all args boxed (`getAllBoxedLayout`), result boxed |

Helpers assuming a boxed payload: `isOk`/`getOkValue` (`:520/528`), `firstFailingElement`/`Field`,
the `results` roots in MAP3–8 and the LIST/ARRAY root masks; `addEntry` (`:2549`) applies a callback to
a boxed entry. Kinds are restored only where a result escapes: `rewrapEscapingResult` (`:2272`, called
at `:2335/2366`); `decodeFlags` (`PlatformRuntime.cpp:764`) and port receive (`PortRuntime.cpp:703`)
already read a kinded `Ok` with `boxElement`. `JsonRead.cpp` keeps its own copies of the ctor
constants. Two Json value families exist (ENC_* 0–6 encoder-built, CTOR_JSON_* 100–107 decoder-side);
`Json_run` converts the former (`:2324–2330`).

## Findings (2026-12-02, before P0)

Checked by reading the kernels and by native probes (scratch files, not in the tree; outputs correct in
every case).

**G1: no producer found.**
- Every kernel list builder takes a static kind (`List.map2`–`map5`, JsArray variants), derives it from
  the tag (Json `list`/`keyValuePairs`), copies slot kinds (`sort*`, `append`, `reverse`), or stores
  genuinely boxed values (`listFromPointers` in String split, Regex, ports, eco/system;
  `alloc::cons(…, true)` for `[""]`, VirtualDom taggers, tuples).
- `List.map`, `filterMap`, `unzip`, `partition`, `foldl`, `indexedMap` are compiled Elm in eco's
  elm/core (the C++ `ListOps::map`/`filterMap`/`unzip` have no callers outside tests). They read
  `Just`/tuple fields by static layout and `cons` at the static kind, so their lists are canonical by
  construction; a kernel-built aggregate with a boxed field where the layout says Int would show as a
  wrong value (a HEAP_046 bug), not as a boxed list element.
- A probe of 20 such paths gave correct values: `String.toInt`/`toFloat`/`uncons`, `Bytes.decode`
  (kernel path; Int, Float, `map2 Tuple.pair`; it copies the tuple's field kind,
  `BytesExports.cpp:492–494`), Json `decodeString`/`decodeValue`/`maybe`/`keyValuePairs`/
  `list (map2 Tuple.pair …)`, Regex `.index`, `Dict.get`/`toList`, `Array.get`, `List.head`/
  `maximum`, `filterMap (Debug.log "m")`, `map2 Debug.log`, `map2 Tuple.pair`.
- Lead for P1: `eco_scratch_finish`'s chunk path (above). Correct as long as every caller passes the
  static element kind; P1's check settles it.

**G2: the non-canonical closures.** A kernel can form one when it is used as a function value and its
type has a bare type variable as a top-level parameter or result. A scan of every installed package
found 53 such kernels behind point-free aliases (`f = Elm.Kernel.M.f`); a probe used each
user-reachable one at Int, Float or Char:

| Kernel (as a value) | Closure built | Mismatch |
|---|---|---|
| `Json.Decode.succeed`, `null` | alias wrapper `Json_Decode_succeed_$_N(!eco.value) -> !eco.value` | param |
| `Task.succeed`, `fail` (`= Elm.Kernel.Scheduler.succeed`/`fail`) | alias wrapper, `(!eco.value) -> !eco.value` | param |
| `Hash.hashed` (eco/system) | alias wrapper, `(!eco.value) -> !eco.value` | param |
| `Hash.value` (eco/system) | alias wrapper, `(!eco.value) -> !eco.value` | result |
| `String.foldl`, `foldr` (`b` = Int/Float) | alias wrapper, all params and result boxed | acc param and result |
| `Debug.todo` | `papCreate` naming `Elm_Kernel_Debug_todo`, no `_result_kind` | result |
| `Platform.sendToApp router`, `sendToSelf router` (partial; `System.elm:728`) | `msg` boxed; only for an Int/Float/Char `msg` | param |
| `VirtualDom.lazy`–`lazy8` | not probed; bare `a`… arguments | param |

How the alias wrappers arise: `PreMono.AliasForward` keeps a value reference to a kernel alias
(`AliasForward.elm:569`); the solver specializes the alias at the use's type, but `defineFrom`
(`Solver/Monomorphize.elm:4255–4261`) takes the node's type from the body, whose kernel ABI is
`canTypeToMonoType_preserveVars` (`Translate.deriveKernelAbiTypeWith`, `Translate.elm:4060–4110`), all
variables boxed; `RepresentationMeets.elm:61–66` excuses it as a `ViaKernelAlias` meet; then
`GlobalOptimize.ensureCallableForNode` (`GlobalOptimize.elm:395–409`) wraps the body in a closure with
the kernel's ABI parameter types. So the use-site type exists only at the reference.

Already canonical: `Basics.add`/`sub`/`mul`/`pow` and the `Utils` comparisons (suffix-selected);
`List.cons`; `Debug.log`/`toString` (as a side effect of `PreMono.TypedDebugValues`, which
eta-expands them for typed printing); `Eco.Crash.crash` (the alias has a parameter); `Basics.append`
(`appendable` is never primitive). Not reachable as values from user code: `Elm.JsArray.*` (called
saturated in `Array.elm`), `FNV.hash` (unexposed), eco/system's `k*` kernels, `SeqDictTrie.remap`.

Today a param mismatch is converted by the apply path (REP_CLOSURE_002) and a result mismatch by
`deliverPrimitiveFromBoxed`; both are correct, just not canonical.

## Decisions

- **D1. The G1 check needs no static type** (MONO_028), as `validateArrayKind` already does for arrays.
- **D2. Producers are fixed statically, only if P1 finds any.** A kernel that knows its element kind
  takes it from a suffix or a `kind` argument (as `kernelListMapN`'s `wantedKind`). A polymorphic
  kernel storing an `a` it received boxed uses a new `alloc::consConverted`, modelled on
  `arrayPushConverted` (one header load per kind-00 store; never where the element is known boxed).
  If P1 finds none, P2 is empty and `consConverted` is not added.
- **D3. G2 is fixed in the front end by a "typed kernel values" pass (option (a)), decided now.**
  - An MLIR adapter in `instanceClosureResult` (the old option (b)) cannot work: the alias wrappers are
    not kernel `papCreate`s, and the `MonoVarKernel` there carries only the kernel's ABI type.
  - The pass generalises `TypedDebugValues`: a value reference to a kernel whose ABI is not fixed
    becomes a lambda whose body is the saturated kernel call; monomorphization types the lambda's
    parameters at the use, and the existing call path boxes for the kernel.
  - Partial applications (`Debug.log "x"`, `sendToApp router`) let-bind their supplied arguments first,
    so those are evaluated exactly when they are today.
  - The box moves into the lambda; it is not removed (except for the G3 kernels, whose variants take
    the raw value).
  - **Suffix variants are not the G2 fix.** They cost C++, tables, kernel facts and a licence re-audit
    per kernel and cannot cover `lazyN` (4⁸ variants for `lazy8`). They are used only where the kernel
    itself benefits from the raw value: the G3 kernels (D6). `String.foldl`/`foldr` `_Int`/`_Float`
    variants typed by the accumulator (a box less per character) are a measured follow-up, out of
    scope.
- **D4. Assert before deleting.** Each tolerance path first aborts under `ECO_HEAP_VALIDATE`; it is
  removed from release code only after a green heap-validate gate.
- **D5. Kernel-internal conversions stay.** Only conversions that G1–G3 make dead are removed (P5).
- **D6. G3 is done with suffix variants plus, for Json, a kind-aware interpreter.**
  - Task: `Scheduler.succeed`/`fail` `_Int`/`_Float`/`_Char` variants build raw-payload Tasks.
  - Json: `succeed`/`null` variants store the payload raw, and `runDecoder` carries each result with
    its kind. Never store `succeed`'s payload raw without the interpreter change: the box would move
    from decoder construction (once) to every run of the decoder.
  - Making these four kernels suffix-selecting also makes their alias references typed (AliasForward
    then treats the ABI as fixed), so after P3b/P3c the D3 pass leaves them alone.
- **D7. Validate checks stay permanently** in validate builds (store and evacuation), not just for the
  census.

## Phases

Each phase ends with targeted tests only; the full gate and heap-validate gate run once at the end
(user rule). Kernel C++ edits need the licence re-audit (`compiler/src/Compiler/Monomorphize/Solver/
kernel-license-audit.csv`: add a line per changed kernel stamped with `date -u +%Y-%m-%dT%H:%M:%S`,
then `test/scripts/check-kernel-license-manifest.sh /work --update`).

### P0. Tests first

Expected output recorded from node with `run-js-e2e.js --project elm-conformance --record <Test>` (only
the `elm-conformance` and `eco-system` projects can be recorded). Results are read by compiled code
(`List.sum`, `x :: _`, `Array.get`, `case`). Int, Float and Char variants of each.

1. `test/elm-conformance/src/KernelValueCallbackTest.elm`: each stock-package kernel of the Findings G2
   table (`Json.Decode.succeed`/`null`, `Task.succeed`/`fail` run via `Task.perform` in a worker,
   `String.foldl`/`foldr` at Int and Float, `Debug.todo` built but not called, `Debug.log` as a
   control) as the callback of `List.map`, `Array.map`, `List.foldl`, `List.indexedMap` and
   `List.map2`.
2. `test/eco-system/src/HashValueCallbackTest.elm` (recorded the same way): `Hash.hashed`/`Hash.value`
   as `List.map` callbacks.
3. `test/elm-conformance/src/KernelBuiltFieldsTest.elm`: the 20 Findings G1 probe cases (the probe
   source is the starting point: decoders chosen at runtime so the kernel path runs).
4. `test/elm-conformance/src/TaskRawPayloadTest.elm` and `JsonRawPayloadTest.elm` for G3:
   - Task: `succeed`/`fail` saturated and as callbacks, through `andThen`, `onError`, `map`, `map2`,
     `sequence`, `perform`, `attempt`;
   - Json: `int`/`float` under `list`, `array`, `field`, `index`, `oneOf`, `map`, `map2`…`map8`
     (mixed Int/Float/String args), `andThen`, `keyValuePairs`, `dict`, `maybe`, `nullable`;
     `succeed`/`null` saturated and as values; `decodeValue` over encoder-built values.
   - Flags and ports with Int/Float payloads: in `test/eco-system` if the elm-conformance harness
     cannot drive flags/ports.

These are expected to pass today (the runtime tolerates or converts); they pin behaviour before P5.

### P1. Census: validate checks and a front-end report

1. **One check helper** in `HeapHelpers.hpp`, compiled only under `ECO_HEAP_VALIDATE`:
   `validateListHeadKind(Unboxable v, u8 kind, std::source_location loc = current())` aborts when
   `kind == 0`, `v.p` is not a constant, and the resolved header tag is `Tag_Int`, `Tag_Float` or
   `Tag_Char`, printing `loc` (`file:line function`). Use `std::source_location`, not
   `__builtin_return_address` (`alloc::cons` is inline, so the return address names the caller's
   caller, often JIT code; `eco_cons_site_tally` is unsuitable for the same reason).
2. **Store checks** — call the helper at every store point in Current state: `alloc::cons` (u8 path;
   the bool overload forwards), `ListChainWriter::put` (read the backing's kind from
   `lb->header.unboxed`), `ListChainReverseWriter`, `listChunkChain`, both `listFromUnboxables`,
   `eco_alloc_cons`, `eco_store_cons_head*`, `eco_scratch_finish`/`_fwd`. In `eco_scratch_finish`'s
   chunk path also abort if any `s.kinds[i] != k`.
3. **Evacuation checks** (catch inline compiled cons allocation and anything the store checks miss):
   - serial minor GC: `NurserySpace::scanObject` cases `Tag_Cons` (`:1643`), `Tag_ListBacking`
     (`:1685`) and `Tag_Array` (`:1716–1744`) — note the existing blocks there check the opposite
     direction (an unboxed slot holding a pointer);
   - parallel minor GC (the default, `chooseMinorWorkers` `:489–494`): `scanEntryP`
     (`NurseryParallel.cpp:533/546/575`) and the heads pass of `spineRunP` (`:416`), which spine runs
     take instead of `scanEntryP`;
   - old-gen mark (`OldGenSpace.cpp`, the Cons/ListBacking/Array cases near `:3279`), for old-born and
     young-large objects that are never copied;
   - every `ConsChunk`: its kind equals its backing's kind.
4. **Front-end report** `ECO_REPORT_KERNEL_VALUES`: in the solver's `Translate` value arms
   (`Translate.elm:607–615` for `TOpt.VarKernel`/`VarDebug`; `VarGlobal` with `kernelAliasOf` set) and
   the subst-engine twin (`Subst/Specialize.elm`, kept equivalent), compare the kernel ABI's top-level
   parameter and result MLIR types with `monoTypeToAbi` of `meta.tipe`; on a difference record
   `(kernel, use type)`. Print grouped by kernel next to the `ECO_REPORT_STAGING` census
   (`Builder/Eco/Config.elm:~303`, `Builder/Generate.elm`). Treat as equal: `boxedAbiKernels`
   (`sameTopLevelAbi`, `Monomorphize/KernelAbi.elm:133`).
5. **Run** the census: build `build-validate`, run its E2E suite and GC-pressure stress; run the report
   over the E2E corpus and a normal self-compile (no validator self-compile, user rule).
6. **Record** the producers and the report's kernels in this plan (§P1 results). If a producer is
   found, write a failing test for it first (`expose bugs as tests first`).

### P2. List producers (only if P1 found any)

- Fix each with a static kind or `consConverted` (D2); its P0/P1 test turns green.
- If `eco_scratch_finish` was a producer: pass per-entry kinds through, or make the callers pass the
  static kind.

### P3. Typed kernel values pass (G2)

1. **New module `Compiler.PreMono.TypedKernelValues`**, run in `Steps.preMono` right after
   `TypedDebugValues` (`Pipeline/Steps.elm:188–230`), always on. `TypedDebugValues` is left as it is.
2. **Targets** (a reference not in call-head position, or under-applied):
   - `VarGlobal g` where `AliasForward.aliasMap` gives `ToKernel k` and the kernel's ABI is not fixed
     (not in `suffixSelectingKernels`, has a type variable);
   - a direct `VarKernel`/`VarDebug` with such a type;
   - and only when the kernel's canonical type has a bare type variable (incl. `number`/`comparable`)
     as a top-level parameter or as the result. Skip `Debug.log`/`toString` (done by
     `TypedDebugValues`).
3. **Rewrite:** arity `n` = number of top-level arrows of the kernel's canonical type. A bare
   reference becomes `\_kv1 … _kvn -> K _kv1 … _kvn` with `Fresh.freshenType` types, as
   `TypedDebugValues` does. An under-applied `K a1 … ak` (k < n) becomes
   `let _kva1 = a1 … in \_kv(k+1) … _kvn -> K _kva1 … _kvn`, binding only non-trivial arguments (as
   `partialLog` does). `K` is the direct kernel reference, so the call does not go through the alias
   wrapper.
4. **Compile-time check:** turn the P1 report comparison into a crash (`Utils.Crash`, naming kernel
   and use type) in both engines. Expected to fire nowhere after the pass.
5. **Tests:**
   - `compiler/tests/Compiler/PreMono/TypedKernelValuesTest.elm`: bare, partial, saturated (untouched),
     `Debug.todo`, `lazy2`, a no-type-variable kernel (untouched);
   - `test/eco-mlir/src/TypedKernelValueTest.elm` with `CHECK-MLIR` pinning a typed lambda
     `(i64) -> !eco.value` for `List.map Json.Decode.succeed ints` and `(f64)` for `String.foldl` at
     Float, and `CHECK-MLIR-NOT: function = @Elm_Kernel_Debug_todo`;
   - the P0 tests stay green.
6. **LSS:** run `ECO_REPORT_LIST=1 ECO_LIST_MAP_TEMPLATE=1` before and after on the self-compile and
   the benchmarks. Kernel `k|` members become lambda members (`MemberArity` `Known n` instead of
   `KernelFlat`, `MemberArity.elm:41/215/277`); check `declinedNoStamp` does not rise (the lambdas
   need an `AbiCloning` `CalleeLambda` stamp) and that self-compile wall stays within noise.

### P3b. Raw Task payloads (G3)

Worked example to copy: `MVar.put_Int` / `List.map2_Int`.

1. `runtime/src/platform/Scheduler.hpp:77`/`.cpp:205`: add `taskFailKind(Unboxable, u8)` mirroring
   `taskSucceedKind` with `Task_Fail` (the stepper branch already serves both).
2. `elm-kernel-cpp/src/core/SchedulerExports.cpp` and `elm-kernel-cpp/src/KernelExports.h`:
   `Elm_Kernel_Scheduler_succeed_Int(int64_t)`, `_Float(double)`, `_Char(uint32_t)`, same for `fail`,
   each calling `taskSucceedKind`/`taskFailKind` with kind 1/2/3. Provide all three per kernel: a
   missing one silently declares the root symbol with a primitive parameter
   (`test/scripts/check-kernel-abi-bool.sh` scans these).
3. `runtime/src/codegen/RuntimeSymbols.cpp`: `KERNEL_SYM` lines for the six symbols (JIT).
4. `compiler/src/Compiler/IR/Kernel/Abi.elm`: add `("Scheduler","succeed")`, `("Scheduler","fail")` to
   `suffixSelectingKernels` (not `boxedAbiKernels`); update the docstring.
5. `compiler/src/Compiler/GenerateMlir/KernelAbi.elm`: `kernelInstanceSymbol` cases
   `[Mono.MInt] -> "_Int"`, `[Mono.MFloat] -> "_Float"`, `[Mono.MChar] -> "_Char"` for both.
6. Kernel facts: `Facts.lookupSymbol` strips the suffix, so the variants share the root's row; confirm
   its `gcAlloc`/`cppAlloc`/`gcLeaf` hold (they allocate). Visibility needs no change.
7. Licence re-audit (`Elm.Scheduler.succeed`/`fail` pin `SchedulerExports.cpp` and `Scheduler.cpp`).
8. Tests: `compiler/tests/Compiler/GenerateMlir/KernelAbiTest.elm` (symbol cases),
   `Compiler/PreMono/AliasForwardTest.elm` (the alias is now forwarded), `Compiler/IR/Kernel/
   FactsTest.elm` (`lookupSymbol`), `test/eco-mlir/src/TaskSucceedIntTest.elm`
   (`CHECK-MLIR: Elm_Kernel_Scheduler_succeed_Int`), P0's `TaskRawPayloadTest`.
9. JS/Stage 1: nothing (JS kernels keep unsuffixed names). The self-compile uses `Task.succeed`
   heavily: run `--target bootstrap` in the final gate.

### P3c. Kind-aware Json decoder (G3)

All in `elm-kernel-cpp/src/json/JsonExports.cpp` unless noted. Do the steps in order; each keeps the
P0 Json tests green.

1. **Find every consumer** of a decoder result: `grep` callers of `runDecoder`,
   `Elm_Kernel_Json_run`/`runOnString`, `isOk`, `getOkValue` across `elm-kernel-cpp`, `runtime`,
   `system-kernel-cpp`, `eco-kernel-cpp`. List them in this plan; each must read the `Ok` payload with
   its kind (`decodeFlags` and port receive already do).
2. **Kinded results:** `makeOkKinded(Unboxable, u8 kind)` (sets the `Ok` Custom's slot-0 kind; root
   mask excludes a raw slot); `makeOk(HPointer)` becomes `makeOkKinded(…, 0)`. Replace `getOkValue`
   with `getOkSlot(HPointer result, Unboxable& v, u8& kind)`; keep `isOk`.
3. **Leaves:** DEC_INT/DEC_FLOAT return `makeOkKinded` raw (no `allocInt`/`allocFloat`).
4. **Containers:** LIST takes each element's kind from its `Ok` slot instead of `decodedSlot`, and on
   the chunk path asserts all kinds equal (finish with that kind, not the last element's); ARRAY
   likewise, with `jsArrayFromSlice` taking kinded inputs; KEYVALUE sets tuple field b from the slot
   kind. Fix the LIST/ARRAY root masks so raw slots are not rooted. FIELD/INDEX/ONEOF pass the inner
   `Ok` through unchanged.
5. **Callbacks:** MAP1–MAP8 and ANDTHEN apply the closure with `eco_apply_closure_eval`, an eval param
   layout built from the argument kinds (`Elm::makeEvalParamLayout`, as `Elm_Kernel_Bytes_decode`
   does), and `desired_kind` = the closure's `result_kind` (canonical by G2); wrap the result with
   `makeOkKinded(result, result_kind)`. ANDTHEN's result is a decoder (kind 0). Root only the boxed
   entries of MAP3–8's `results`. `addEntry` (`:2549`) gets the same apply change.
6. **SUCCEED/NULL raw:** `makeDecoder1Kinded(ctor, Unboxable, kind)` sets the decoder Custom's slot-0
   kind; DEC_SUCCEED/DEC_NULL return `makeOkKinded` with that slot and kind.
7. **Variants:** `Elm_Kernel_Json_succeed_Int/_Float/_Char` and `Elm_Kernel_Json_null_Int/_Float/_Char`
   calling `makeDecoder1Kinded`; then P3b steps 3–8 for `("Json","succeed")`, `("Json","null")`
   (symbols, `suffixSelectingKernels`, `kernelInstanceSymbol`, facts, licence, tests,
   `test/eco-mlir/src/JsonSucceedIntTest.elm` with `CHECK-MLIR: Elm_Kernel_Json_succeed_Int`).
8. **Escape:** `rewrapEscapingResult` no longer rewraps; under `ECO_HEAP_VALIDATE` it checks that a
   kind-0 `Ok` payload is not a primitive-tagged object (and aborts if so).
9. `JsonRead.cpp`: unchanged unless a ctor constant changes (it keeps its own copies).

### P4. Validate gate with the tolerance asserted

Under `ECO_HEAP_VALIDATE`, each of these aborts with its location instead of converting:
- `listFirstElem` / `eco_cons_head_i64/_f64/_char` reaching the kind-00 branch for a primitive-tagged
  head;
- `deliverPrimitiveFromBoxed` at both call sites (`RuntimeExports.cpp:2435/2983`);
- `DirectCall::unbox` of a list head in `kernelListMapN` (`ListExports.cpp:331`) and of a callback
  result at `ListExports.cpp:337`, `JsArrayExports.cpp:221`, `StringExports.cpp:315/437/444/471/478`
  (assert the closure returned the primitive raw);
- `JsArray.cpp:27`, the boxed-head unboxing in `initializeFromList_Int_*`.

Then run the heap-validate gate: `build-validate` unit tests, E2E, GC-pressure stress (default config
for the socket tests, which time out under the pressure config in any tree).

### P5. Remove the tolerance from release code

- Each P4 path keeps its validate abort and loses its release conversion: `eco_cons_head_*` become
  plain loads; `deliverPrimitiveFromBoxed` is deleted (callers take the raw result); the listed
  `DirectCall::unbox` sites read the raw value.
- Keep (D5): `spliceArgsForSaturatedCall`, `convertArgToSlotKind`, `DirectCall::box`,
  `arrayPushConverted`/`convertToKind`, `eco_apply_closure`/`_typed`.
- Benchmarks (`examples/benchmarks`, recorded via `local-dev/bench-history/`): `list-map`,
  `list-fold`, `kernel-callbacks`, `hot-lambda`, the `dc-*` workloads, `string-callbacks`, and for
  P3b/P3c `json`, `json-decoders`, `json-dict`, `json-shapes`, `float-sum`; plus a self-build. Expect
  the first group flat, the Json group faster. There is no Task-chain workload: add `task-chain`
  (a `Task.succeed`/`andThen` loop over Ints) to `Bench.elm` before P3b to measure G3's Task half.

### P6. Invariants and docs

- **HEAP_046:** extend to every `Cons`, `ListBacking`, `ConsChunk` (chunk kind = backing kind); state the
  type-free rule (D1) and the checks (P1, P4); narrow the kernel-internal clause: Task and Json decoder
  payloads are held raw with their kind (G3); `rewrapEscapingResult` is a check.
- **REP_CLOSURE_003 (new):** a closure's stage kinds equal the ABI of its Elm type;
  `PreMono.TypedKernelValues`; the compile-time check in both engines.
- **REP_CLOSURE_002:** argument conversion remains only for kernel callers holding boxed values.
- **Docs:** `design_docs/theory/value-representation.md`, `design_docs/theory/closures-and-calls.md`,
  `design_docs/theory/compiler/lambda-set-specialization.md` (kernel members become lambdas),
  `design_docs/span-fusion.md` §3.7 and `design_docs/theory/compiler/span-fusion.md` (implemented).

## Tests and gate

- The P0 tests, the `test/eco-mlir` CHECK-MLIR tests, the new elm-test unit tests, the validate checks.
- At the end: full gate (`full`, `bootstrap`, AOT, stress, `elm-tests`), then the heap-validate gate
  once (user rule), then benchmarks and self-build against the pre-plan baseline.

## Risks

- **Hidden producers on untested paths** (eco/system kernels, ports, decode loops). Evacuation and mark
  checks catch what survives a collection; release code keeps no silent fallback, only the validate
  abort.
- **Inline compiled cons allocation** has no C++ store point; only the evacuation/mark checks see it.
- **The typed-kernel-values pass changes LSS member sets** (P3 step 6): member counts, stamps and
  compile time need checking.
- **Json interpreter rewrite** (~490 lines, many root masks): GC-safety mistakes. Run the P0 Json tests
  under the GC-pressure config and the validate build after each P3c step.
- **Mixed-kind MAP callbacks** depend on G2 holding for compiled closures; P3 must land before P3c.

## Done when

- G1, G2 and G3 hold and are checked: validate aborts at the stores, at evacuation and mark, and on the
  retired tolerance paths; the compile-time check in both engines.
- The P5 tolerance paths are gone from release code.
- HEAP_046, REP_CLOSURE_002 and REP_CLOSURE_003 are updated; the docs are updated.
- The full gate and the heap-validate gate are green; benchmarks and self-build are recorded.

## Implementation (2026-12-03)

All phases implemented in one pass. Measurements and gate results are in §Results.

**P0.** `test/elm-conformance/src/{KernelValueCallback,TaskRawPayload,JsonRawPayload,KernelBuiltFields}Test.elm`
and `test/eco-system/src/HashValueCallbackTest.elm`, recorded from node (Task/Json results with `CHECK-DAG`:
the scheduler's message order differs between node and native). All passed before any change.

**P1 census and checks.**
- `runtime/src/allocator/ListKindCheck.hpp`: `validateListSlotKind` (store points, naming the site through a
  `SiteLoc` default argument built from `__builtin_FILE`/`LINE`; `<source_location>` is unavailable with this
  toolchain; the argument exists only under `ECO_HEAP_VALIDATE` (`ECO_G1_SITE_PARAM`/`ECO_G1_SITE`): in release
  it stopped `alloc::cons` and `ListChainWriter::put` inlining and cost 10–41 % on list-building workloads) and `validateCanonicalKinds` (collectors). Hooked at `alloc::cons`, both chain writers,
  `listFromUnboxables`, `listFromPointers`, `eco_alloc_cons`, `eco_store_cons_head`, `eco_scratch_finish(_fwd)`
  (which also checks per-entry kinds against the chain kind), the serial minor (`scanObject`, the list-spine
  heads pass, promoted objects), the parallel minor (the PM to-space walk) and the region minor (both
  survivor walks, and its every-64th old-generation walk).
- **Deviation:** the old-gen check is in the region old-gen walk (stop-the-world), not in the concurrent mark:
  `isYoungLarge` there is an `unordered_map` lookup the mutator may modify, which the TLA canary flagged (H8).
  The parallel-minor hook needed an AUDIT.md verdict in M2 and M3 ("no model change needed").
- **Census result:** one real producer, the scheduler mailbox (`Scheduler::mailboxPushBack`, a FIFO of `Cons`
  cells that never reaches compiled code), fixed with the new `alloc::consConverted` (D2) and a pop that copies
  kinds and boxes a raw message again where it is handed out. `eco_scratch_finish` was clean. Every other hit
  was a GC unit-test fixture building lists or arrays of boxed Ints as synthetic heaps; those tests open a
  `G1SyntheticHeapScope` (thread-local, so no shared state for the canary), as do the two kernel tests that
  exercise the mixed-kind compare arm and `initializeFromList`'s unboxing on purpose.
- **Front-end report:** not added as a separate env report; the compile-time check (P3) covers the same
  comparison and crashes instead.

**P2.** Only the mailbox (above). `consConverted` exists for it.

**P3.** `Compiler.PreMono.TypedKernelValues` (after `TypedDebugValues`, always on), as planned: value
references and under-applied calls, never alias nodes or saturated calls (`EtaExpand` declines kernel aliases
because later passes treat them as the kernel). **Bug found while implementing:** a reference's type is its
use's instantiation, so `List.map Json.Decode.succeed ints` (concrete `Int -> Decoder Int`) has no type variable
left; the pass reads the kernel's declared type from the alias node body (`declaredKernelTypes`, alias chains
followed). The compile-time check is `checkKernelValueAbi` in both engines (`KernelAbi.keepsUsePrimitives`: only a
concrete `Int`, `Float` or `Char` slot of the use type is compared, since the substitution engine reaches some
kernel values while a `number` variable is still unresolved; `sameTopLevelAbi` failed 6 elm-tests there),
exempting a kernel alias node's own body via the engine's current global. Tests:
`compiler/tests/Compiler/PreMono/TypedKernelValuesTest.elm`, `KernelAbiTest` (5 cases),
`test/eco-mlir/src/KernelValueCanonicalTest.elm`.

**P3b/P3c.** As planned: `Scheduler::taskFailKind`; `Scheduler.succeed`/`fail` and `Json.succeed`/
`decodeNull` `_Int`/`_Float`/`_Char` variants (C++, `KernelExports.h`, `RuntimeSymbols.cpp`, `Abi.elm`,
`GenerateMlir/KernelAbi.elm`); the Json interpreter carries kinds (`makeOkKinded`, `getOkSlot`,
`okSlotCanonical`, `applyDecoderCallback` through `eco_apply_closure_eval` with a runtime layout,
`makeDecoder1Kinded`, `jsArrayFromValues` over `RootedElems`); `rewrapEscapingResult` is a validate-only check.
`Json.Decode.null` used as a value is now typed by its variant (its alias wrapper takes an `f64`).
Kernel licences re-audited (95 + 56 + 56 lines).

**P4/P5 and a G2 gap found.**
- List heads (G1): done. `eco_cons_head_*` read the slot raw; the boxed-head conversions in `kernelListMapN`
  and `JsArray.initializeFromList` are replaced by `canonicalKindDefect`, which aborts in every build (no
  silent fallback). The String fold accumulator unboxing stays: it converts an accumulator the kernel holds
  boxed (D5); the plan listed it wrongly.
- Closure results (G2): **not removed.** With the result conversion replaced by an abort, 10 tests failed:
  8 hand-written codegen fixtures whose `papCreate`s omit `_result_kind`, and
  `ListMapNKernelClosureKindTest`/`ListMapNFunctionValueKindTest`, where real compiled code does it:
  `List.map3 (\_ -> Debug.log) … [1.5, 2.5]` specializes the inner `Debug.log` lambda with its type variable
  erased (`(!eco.value, !eco.value) -> !eco.value`), so a closure whose Elm result is a Float returns it
  boxed. G2 therefore holds for kernel values (checked at compile time) but not for the lambdas the
  pre-mono passes build for `Debug` values (§P7: a user-written lambda of the same shape is typed). `deliverPrimitiveFromBoxed` and the boxed-result unboxing in
  `kernelListMapN`, JsArray's `directResultToSlot` and `String.map` are kept. Fixed by §P7.

**P6.** HEAP_046 and REP_CLOSURE_002 amended, REP_CLOSURE_003 added (with the known gap),
`value-representation.md`, `closures-and-calls.md`, `lambda-set-specialization.md`, `span-fusion.md` §3.7.

**Not done:** the `task-chain` benchmark workload (P5) — adding it now would have no pre-plan baseline.

## Results (2026-12-03)

- **Heap profile** (`heap-profile.py --compiler-mlir`, `ECO_INLINE_ALLOC=0`, self-compile): boxed Int 75,969
  → 75,568 (−0.5 %) of ~3.04 B objects; boxed Float and Char 0 before and after; none promoted.
  `/work/heap-profiles/ws-dev-01/2026-12-03T00-53-44Z__boxed-prims-noinline-span02` (before:
  `2026-12-02T23-11-25Z__boxed-prims-noinline`). The remaining boxed Ints are not list or closure slots.
- **Suite** `20261203-011945-span02-canonical-kinds2` vs `20261202-213633-span01-fusion2`: 154 workloads,
  median 0.0 %, geometric mean −0.2 %. Re-timed at 15 runs: `json-encode` +8 % (292 → 315 ms, in four
  measurements), `json-decoders` +3 %; merkletrees, seqset-prefixkey-rounds, string-search-indexes-flat noise.
  The earlier run `20261203-010008-span02-canonical-kinds` is superseded (it had the release `SiteLoc`
  regression).
- **Self-build** `20261203-012158-span02-canonical-kinds2`: median 60.45 s vs 60.37 s (span01), flat; fixed
  point, deterministic.
- **Gate** (`/tmp/gate-span02`): full (JIT E2E 3,232, eco-system 271, elm-conformance 44, node-addon,
  driver-cli), bootstrap through 9b with the 8c fixed point, AOT 1,548, stress 115, validate E2E 3,233 and
  validate stress 115 (only the six negative-control `[heap-validate]` lines), elm-tests 22,262 after the
  `keepsUsePrimitives` fix.

## Review log

**2026-12-02, adversarial review against the code** (two independent passes, runtime and compiler).
Errors fixed in this revision:
- "Independent of plan 01, in parallel": plan 01 is done.
- `JsArray.initialize…` is not in `suffixSelectingKernels` (suffix comes from the index parameter); the
  list also omitted `Json.wrap`, `JsArray.singleton`, `MVar.put`, the `Utils` comparisons and
  `Basics` arithmetic.
- `deliverPrimitiveFromBoxed` is at `:2353` (calls `:2435/2983`); REP_CLOSURE_002's argument conversion
  is in `spliceArgsForSaturatedCall`/`convertArgToSlotKind`, not in `eco_apply_closure_eval`.
- The list-cursor head reads are not tolerant; compiled loops already assume G1. The tolerance list
  was both too broad (cursor) and too narrow (missed `listFirstElem`, `kernelListMapN`'s
  `DirectCall::unbox`, the JsArray/String callback-result unboxing).
- `SpineShape.uniform` is not a tolerance (fallback to cons cells); removed from P4.
- JsArray variant names are `initializeFromList_Int_Int/_Float/_Char`.
- `eco_cons_site_tally`/`__builtin_return_address` cannot name a kernel store site (inlined); use
  `std::source_location`.
- The `NurserySpace.cpp` validate blocks check the opposite direction and run only in the serial minor
  GC; the default parallel path (`scanEntryP`, `spineRunP`) and the old-gen mark need their own checks.
- Missing store points added: `ListChainReverseWriter`, `listChunkChain`, `eco_alloc_cons`,
  `eco_store_cons_head*`, `eco_scratch_finish(_fwd)` (which ignores per-entry kinds: a P1 lead).
- The `PlatformRuntime.cpp` Task-state assert already exists; `taskSucceedKind` also has callers in
  `eco-kernel-cpp`; `taskFailKind` does not exist.
- The Json alias wrapper is produced by `GlobalOptimize.ensureCallableForNode`, not by
  `instanceClosureResult`: option (b) could not fix it, so D3 is decided as (a), and the compile-time
  check moves from `instanceClosureResult` (where it compares the kernel ABI with itself) to the
  solver's `Translate` value arms and the subst twin.
- "What stays allowed" contradicted G3 (boxed Task/decoder payloads); rewritten.
- D3 rejected variants for `succeed`/Task yet G3 adds them: reconciled in D3/D6.
- Recording only works for `elm-conformance` and `eco-system`; `test/eco-elm-conformance` is
  native-only. P0 paths fixed.
- Benchmark names were module names; replaced by workload names; no Task workload exists (added to P5).
- `Debug.log`/`toString` are canonical as a side effect of `TypedDebugValues`, not by design.

## P7. Typed `Debug` value lambdas and the closure-result conversion removed (2026-12-03)

**Finding (corrects §Implementation P4/P5).** The G2 gap is not a monomorphization limit. Compiled over
`List.map3 … [1.5, 2.5]`, `\_ -> \s x -> x` and a local `pick _ = \_ x -> x` both give an inner lambda
returning `f64`; only `\_ -> Debug.log` gives `(!eco.value, !eco.value) -> !eco.value`. `TOpt.VarDebug`
carries the generic type of `Debug`'s annotation (`LocalOpt/Typed/Expression.elm`, "The annotation's
generic type, not the type at this use"), so `TypedDebugValues` freshens it and gives its lambda fresh
type variables, which monomorphization ties to the context only where the lambda is passed directly; a
lambda returned from another lambda stays erased. `TypedKernelValues` does the same for `Debug.todo`, and
freshens use-site types too, which disconnects a type that names the enclosing definition's variables.
`_Int`/`_Float`/`_Char` variants of `Debug.log` would not help: the lambda's body is an inline `eco.dbg`,
not a kernel call, and the missing piece is the lambda's own type.

**Steps.**
1. Test first: `test/eco-mlir/src/DebugValueKindTest.elm`. `Debug.log` and `Debug.log label` returned from
   lambdas at `Float`, `Int` and `Char`, and `Debug.toString` at `Int`; `CHECK-MLIR` pins the inner
   lambdas' raw signatures and forbids `(!eco.value…) -> (!eco.value)` for a `Main` lambda. Fails before.
2. `LocalOpt/Typed/Expression.elm`: `VarDebug` gets the use-site type (`tipe`), as `VarKernel` does. Both
   engines already type a saturated `Debug` call as a kernel call from that type, and `Debug`'s kernel ABI
   is boxed regardless (`deriveKernelAbiType`), so only the value lambdas change.
3. `TypedDebugValues` and `TypedKernelValues`: build the lambda from the reference's own type, not a
   freshened copy (its variables are the enclosing definition's, which is what connects them). For
   `Debug.todo`, the candidate check uses `Debug.todo`'s declared shape (`String -> a`) instead of the
   reference's type, which no longer has a bare variable. Docs of both modules updated.
4. Retire the closure-result conversion (P5 as planned): `deliverPrimitiveFromBoxed` and the boxed-result
   unboxing in `kernelListMapN`, JsArray's `directResultToSlot` and `String.map` call `canonicalKindDefect`
   instead; the 8 hand-written codegen fixtures get `_result_kind` on their `papCreate`s.
4b. **Found by the gate:** `DebugToStringAsValueTest` printed `List.map Debug.toString [ Box "x" ]` as
   `["\"x\""]`. With the Debug lambdas typed concretely, `EraseWrappers` now erases `Box` (it used to be
   kept because a type variable viewed it), and the `String` and `Box String` toString lambdas then differ
   only in their call's `printType`. `AbiCloning`'s instance fingerprint left `printType` out, so the two
   counted as interchangeable and the `boxes` site was stamped with the `strings` lambda: a silent
   miscompile, latent before P7. `fpCallInfo` now includes `printType`;
   `compiler/tests/Compiler/MonoOpt/AbiCloningFenceTest.elm` has a case for it (fails without the fix).
5. REP_CLOSURE_002/003 lose the known-gap wording; `closures-and-calls.md` and `span-fusion.md` §3.7
   likewise. Gates: elm-tests, `full`, bootstrap, AOT, stress, and the validate E2E + stress (the aborts
   are release-build aborts too, so the normal gate already exercises them).

