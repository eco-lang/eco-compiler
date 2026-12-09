---
status: done
updated: 2026-12-08
---

# Primitive boxing elimination: no Int, Float or Char box the program does not need

An Int, Float or Char is *boxed* when it is copied into a 16-byte heap object (`ElmInt`, `ElmFloat`,
`ElmChar`) so that it can travel as an `!eco.value`/`HPointer`. Since the 2-bit kinds work
(plans/2-bit-unboxed-migration.md, plans/unboxed-primitive-return-values.md,
plans/intrinsics-int-float-char-unboxed-end-to-end.md) every heap container stores primitives unboxed and
compiled calls pass them raw, so a box is never needed *by the data*. The boxes that remain are made by
interfaces that speak only `HPointer`: kernel parameters and results that are type variables, the runtime's
closure-call API, and runtime state kept as one boxed word. Each costs an allocation and usually an unbox
straight after.

This plan removes every box that is not forced by a callee's own ABI, and records the ones that remain, with
their reasons, in a new invariant (REP_BOX_001).

Reviewed adversarially on 2026-12-08 (three reviews: compiler; runtime and kernels; tooling and docs). Their
corrections are folded in; the probe programs they compiled are in the session scratchpad (`probe*.mlir`,
`compile2.log`, `compile3.log`, `boxcount-*`), and the pre-review text in `plan-pre-review.md` there.

## 1. What is boxed today (measured 2026-12-08)

The box census (step 0) counts every boxed Int, Float or Char the runtime allocates, with its stack. Compiled
code allocates boxes inline unless it is lowered with `ECO_INLINE_ALLOC=0`, so the census needs that lowering.

Workload: the self-build command (`make --optimize --kernel-package eco/compiler --local-package
eco/kernel=... --local-package eco/system=... compiler/src/Terminal/Main.elm`), run by a compiler lowered from
**Stage 5's `eco-compiler.mlir`** (the subst engine), not from Stage 7a's (solver + LSS, what ships).

| Run | Cache | Int | Float | Char |
|---|---|---|---|---|
| 1 | warm bootstrap `eco-stuff` | 76,455 | 0 | 0 |
| 2 | warm | 76,568 | 0 | 0 |
| 3 | cold scratch project | 76,746 | 0 | 0 |

The differences between runs are all in one stack (the `newMVar` producer: 1,016 to 1,305). Run 3's census
total equals an independent uprobe count of `eco_box_census_note`, so the census loses nothing it hooks.

| Share | Boxes (run 1) | Producer | Cause |
|---|---|---|---|
| 58.5 % | 44,739 | `Elm_Kernel_List_sortBy` (`listToKindedVectors`), from the solver's `groundSetMembers` (28,874), `Patterns.computeFallbackTag` (15,220), `Patterns.firstUnusedIndex` (645) | The kernel boxes every Int element into a "boxed view" before calling the key function; its DirectCall path then unboxes each one again (`DirectCall::unbox`), and the result is rebuilt from the raw scalars. The boxes are made and dropped. `sortWith` does the same. |
| 40.1 % | 30,698 | `Ops.assertStageArity` (29,675), `CtorTag.checkNullConsCapacity` (1,023) | `if bad then crash msg else n`, `crash : String -> a` (`System.Crash` → `Eco.Crash` → `Eco_Kernel_Crash_crash`, both wrappers inlined). `generateIf` takes the **then** branch's SSA type for the `eco.case` (Expr.elm:4579-4586), here the kernel's `!eco.value`; the else branch boxes `n` and the function unboxes the case's result. (`generateCase` uses the Elm type instead, Expr.elm:6352, 6382-6385, so a `case` with a crash arm, or an `if` with crash in the else branch, only unboxes the crash result and allocates nothing.) |
| 1.3 % | 1,017 | elm/core `Task.map`'s continuation `\a -> succeed (func a)` with `func = Eco.MVar.MVar` (`Utils.Main.newMVar`) | Under the **subst** engine only (reproduced; the solver selects `succeed_Int` in the same shape): the argument's type at monomorphization is `MyVar a` with a phantom variable, `isFullyMonomorphicType` rejects the kernel type, the kernel keeps its boxed ABI, and after `EraseWrappers` the argument is an `i64` boxed into it. |
| 0 % | 1 | `Eco_Kernel_System_exitWithCode` | `makeBinding<...>(alloc::allocInt(code))`: an eco/system kernel captures its argument boxed in a Task binding's closure. |

Steps 1-3 remove all of it. The rest of this plan is every other place a box can still be made (§10), so that
programs other than the compiler, ports and hosts get the same.

**Measured by step 0.7 (2026-12-08):** the shipped compiler (Stage 7a MLIR, 76,172: the same producers, plus
`Eco.Kernel.MVar.put_Int` 734, step 6b) and the E2E corpus (311,554 boxes, Int 200,023, Float 1,040, Char
110,491; §8, and step 0.8 for what it added to the plan).

## 2. The rule this plan establishes (REP_BOX_001)

**A primitive is boxed only where the callee's own ABI demands a boxed value, never because an interface in
between speaks only `HPointer`.** After this plan:

- no kernel, runtime routine or generated code boxes a primitive to carry it through itself and unbox it again;
- a kernel or the runtime calls an Elm closure with each argument in its own kind and takes the result in its
  own kind (DirectCall; `eco_apply_closure_eval` with a layout and a `desired_kind`; the new `callClosureK`);
- runtime state that may hold a primitive (the program's model, MVar contents, Task binding captures, timer
  captures, port payloads and command slots, `Dynamic` payloads, `Hash.Hashed` wrapper values) is a word plus a
  kind, rooted by kind;
- the boxes that remain, listed in REP_BOX_001 with their reasons: a closure slot of kind 0 (the callee's ABI:
  `kernelListMapN`'s prebox, `directElementArg`, the JsArray fold element), a type-variable kernel parameter or
  result at a use with no typed variant (§10 lists them; step 7 adds variants where the census finds use), and
  the host API's documented boxed results.

**What this plan does and does not guarantee.** It does not eliminate every Int box: REP_BOX_001's listed boxes
remain by design (a closure slot of kind 0, a type-variable kernel parameter or result with no variant, an erased
type variable, a documented boxed host-API result). It removes every box the census has measured (§1: all of the
self-build's, steps 1, 2/2b and 3) and every box the code survey (§10) found outside that list. Three things are
not yet measured, and step 0.7 measures them before step 1 starts, so that the list in REP_BOX_001 rests on data:
the shipped compiler (Stage 7a MLIR; §1 was measured on Stage 5, and the engines already differ on the `succeed`
case), the E2E corpus (programs that reach Dynamic, Hashed, MVar, sockets and other kernels the compiler does not),
and the code-generation sites §10 judges reachable only on a type disagreement. Any producer those censuses find
that is neither removed by a step nor a listed box is added to the plan as a step before the plan is called done.

## 3. How kernel variants are chosen (the mechanism of steps 2, 3, 4, 6, 7, 7b)

A typed C++ variant (`..._Int`, `..._Float`, `..._Char`) is chosen **in code generation, at the call site, from
the call's own types**: the arguments' Mono types after wrapper erasure and the `MonoCall`'s result type. No
monomorphizer changes, so the subst and solver engines cannot disagree; `Compiler.IR.Kernel.Abi.
suffixSelectingKernels`, `AliasForward` and `TypedKernelValues` are untouched; nothing serialized changes (no
`.ecot` or artifact format bump); no Elm-level kernel name changes (Stage 1, `kernels.json` and the kernel
overrides are unaffected).

Why not the monomorphizer (the plan's first draft added `( "Crash", "crash" )` to `suffixSelectingKernels`):
the solver instantiates kernel call types isolated (`Store.loadTypeIsolated`, Translate.elm:4130-4132) and
unifies only parameters with arguments, so a type variable that occurs only in the result (`crash`, `todo`)
stays a fresh `CEcoValue` variable; subst would substitute it. The engines would generate different code (Stage 5
is subst, Stage 7a solver), and membership also changes `AliasForward.abiFixedBy` and
`TypedKernelValues.abiFixedKernel`.

Soundness: MONO_028 guarantees a value of Mono type Int is an Int; every variant depends only on the kind of the
value it actually receives, and every container it builds is read by static type or by its slot kind (HEAP_046).

In `compiler/src/Compiler/GenerateMlir/KernelAbi.elm`:

```elm
-- The suffix of a primitive type: "_Int", "_Float", "_Char", or "" for any other type.
primitiveSuffix : Mono.MonoType -> String
primitiveSuffix t =
    case t of
        Mono.MInt -> "_Int"
        Mono.MVar _ Mono.CNumber -> "_Int"   -- its ABI is i64
        Mono.MFloat -> "_Float"
        Mono.MChar -> "_Char"
        _ -> ""

isBoxedVar : Mono.MonoType -> Bool
isBoxedVar t =
    case t of
        Mono.MVar _ Mono.CEcoValue -> True
        _ -> False

-- Kernels whose variant is chosen by the call's result type (the type variable occurs only in the result).
selectsByResult : String -> String -> Bool
selectsByResult home name =
    List.member ( home, name ) [ ( "Crash", "crash" ), ( "Debug", "todo" ), ( "Dynamic", "unsafeValue" ) ]

-- Kernels whose variant is chosen by an argument's type.
selectsByArgument : String -> String -> Bool
selectsByArgument home name =
    ( EverySet.member Abi.comparePair ( home, name ) Abi.suffixSelectingKernels
        && not (EverySet.member Abi.comparePair ( home, name ) Abi.boxedAbiKernels)
    )
        || List.member ( home, name ) [ ( "Platform", "leaf" ), ( "FNV", "hashed" ) ]
```

- `callInstanceResultType` (KernelAbi.elm:450-470) gains, before its fallback:
  `else if selectsByResult home name && isBoxedVar abiResultType && primitiveSuffix callResultType /= "" then
  callResultType`.
- New exported `callInstanceArgTypes : KernelInstanceKey -> List Mono.MonoType -> List Mono.MonoType`:
  ```elm
  callInstanceArgTypes key callArgTypes =
      let
          refine abiT argT =
              if isBoxedVar abiT && primitiveSuffix argT /= "" then argT else abiT
          refined = List.map2 refine key.argTypes callArgTypes
          root = key.prefix ++ "_Kernel_" ++ key.home ++ "_" ++ key.name
      in
      if selectsByArgument key.home key.name
          && List.length key.argTypes == List.length callArgTypes
          && refined /= key.argTypes
          && kernelInstanceSymbol { key | argTypes = refined } /= root
      then refined
      else key.argTypes
  ```
  A refinement never changes a variant's result ABI: every argument-selected variant returns a container, as its
  root does.
- `Expr.genericKernelCall` (Expr.elm:4059-4073): build `key0` with `argTypes = elmSig.paramTypes` and the
  refined result type, then `keyArgs = KernelAbi.callInstanceArgTypes key0 (List.map Mono.typeOf args)` (the
  argument types are in scope at ~4036); box or unbox the arguments to `keyArgs` with
  `boxToMatchSignatureTyped` (which also unboxes an `!eco.value` argument to a primitive parameter,
  Expr.elm:1541-1569); use `{ key0 | argTypes = keyArgs }` for the symbol and the declaration.
- Update the module docstring ("the match is on ... the argument types") and the `callInstanceResultType`
  docstring.
- Kernel *values* need nothing: suffix-selecting values choose their variant in `instanceClosureResult`
  (Expr.elm:960-1000), and every other polymorphic kernel value with a bare type-variable parameter or result is
  rewritten by `TypedKernelValues` into a lambda around a saturated call (REP_CLOSURE_003, `checkKernelValueAbi`),
  which this mechanism handles.

**C++ side of a new variant.**
- `Elm_Kernel_*` variants need `KERNEL_SYM` entries in `runtime/src/codegen/RuntimeSymbols.cpp`: the elm kernels
  are not whole-archived, and the entry forces the link.
- `Eco_Kernel_*` variants (eco-kernel, eco/system) need none: the JIT finds them through
  `DynamicLibrarySearchGenerator` (EcoJIT.cpp:443), since those archives are whole-archived into the test binary
  with `ENABLE_EXPORTS` (test/CMakeLists.txt:303-359).
- `check-kernel-c-symbols.sh` needs nothing new (a prefix rule). `test/scripts/check-eco-kernel-guard.sh`
  requires every `Eco_Kernel_*` body in `eco-kernel/*Exports.cpp` to be one `ECO_KERNEL_GUARD(...)`.
- `Facts.splitSymbol` strips one `_Int`/`_Float`/`_Char`/`_typed` suffix, so a single-suffix variant keeps its
  root's facts (`eco.cse_safe`); a double suffix (`_Int_Int`) does not (step 7).
- `kernelInstanceSymbol` ignores `prefix`; none of the new homes (Crash, FNV, Dynamic, Platform, Debug) is shared
  across prefixes (check-kernel-homes.sh).

## 4. Order and dependencies

0 → 1 → 2 → 2b → 3 → {4, 6, 7b} → 5 → 7 → 8 → 9, with steps 4 and 6 using step 5's API where they call closures (do
5 before them if convenient). Step 3 is the argument half of §3 and is needed by 4, 6e, 6f and 7b; step 2 is the
result half and is needed by 6e's `unsafeValue` and 7b's `Debug.todo`. Each step is committed on its own, step 0
first (host-side git restores can revert uncommitted edits); the user commits, from one `commit.txt` per step
(GITSTYLE.md, no attribution trailers).

## 5. Steps

Each step lists errors to avoid, the implementation in order, and its tests. New E2E tests with eco-only
directives (`-- BOXES:`, `-- CHECK-MLIR:`) go in `test/eco-elm`, `test/eco-mlir`, `test/eco-system`,
`test/eco-kernel` or `test/eco-divergence`, **never in `test/elm`**, which is synced to the shared Elm suite
(`local-dev/sync.json`). New Elm test files are seen only after a CMake reconfigure (sources are globbed at
configure time). How every step is checked: §7.

### Step 0. The box census as a tool

Partly in the tree (uncommitted, 2026-12-08): `ECO_BOX_CENSUS_OUT=<file>` turns on
`eco_box_census_note(tag)` (`runtime/src/allocator/RuntimeExports.cpp`, declared in `RuntimeExports.h`), called
from `eco_alloc_int`/`float`/`char` and from `alloc::allocInt`/`allocFloat`/`allocChar` (HeapHelpers.hpp). It
records a 10-frame `backtrace` per box and writes `int float char stack` rows at exit, frames the dynamic symbol
table does not name as `module+0xoffset`. `<execinfo.h>` is guarded with `__has_include` (musl has none; no
stacks there).

**0.1 Runtime.**
1. `eco_box_census_note(tag)`: first `++g_boxCounts[i]` (a plain `uint64_t[3]`: one mutator, HEAP_007; an
   atomic or a mutex would fire the M1 census pin on RuntimeExports.cpp), then the stack record where
   `backtrace` exists.
2. Hook the paths the census misses, each with `if (__builtin_expect(eco_box_census_on, 0))
   eco_box_census_note(Tag_X);`:
   - `eco_init_int_at`/`_float_at`/`_char_at` (RuntimeExports.cpp:2135-2163): with `ECO_INLINE_ALLOC=0` a box
     grouped with other allocations is built through them (EcoGCPrepare.cpp:505-508, EcoToLLVMHeap.cpp:
     1457-1478); the note does no GC, so the gc-leaf contract holds;
   - `eco_alloc_int_fast`/`_slow` and the Float and Char ones (RuntimeExports.cpp:1978-2047);
   - `SnapshotStore::box` cases 1-3 (SnapshotStore.cpp:382-399), only when
     `Allocator::instance().getCurrentThreadHeap()` is non-null: a snapshot builder on a host thread stays
     uncounted (documented; counting it needs an atomic or a lock).
3. New exports in `RuntimeExports.h` (inside `extern "C"`):
   ```c
   // The boxes counted in this process so far: out[0] Int, out[1] Float, out[2] Char; zeros when off.
   void eco_box_census_totals(uint64_t out[3]);
   // Writes the stack table (header `int\tfloat\tchar\tstack`, most first) to `path` now. Returns 0, or -1 when
   // the census is off, keeps no stacks here, or the file cannot be written.
   int eco_box_census_write(const char* path);
   // Turns the census on in this process without an exit dump (unit tests).
   void eco_box_census_start(void);
   ```
   The exit handler becomes `eco_box_census_write(getenv("ECO_BOX_CENSUS_OUT"))`.
4. `docs/options.md`: `ECO_BOX_CENSUS_OUT` (near the other census variables, ~l.429) and a note on the
   `ECO_INLINE_ALLOC` row (~l.385) that the census needs it at 0.

**0.2 The `-- BOXES: n` directive.** It cannot read the census file: JIT test children end with `std::_Exit`
(test/main.cpp:844-852), which skips `atexit`. The child reads the counters itself.
1. `test/CheckPatterns.hpp` (and its directive comment block):
   ```cpp
   /// `-- BOXES: <n>`: at most n boxed Int/Float/Char allocations in the JIT child (process start to program end,
   /// flags building and port echo included). First occurrence; a malformed line throws.
   inline std::optional<long long> extractBoxesDirective(const std::string& c);
   /// `-- XFAIL-BOXES: <reason>`: only the BOXES check is expected to fail (XFAIL); a pass is XPASS. Requires
   /// `-- BOXES:`. AOT and JS ignore both directives.
   inline std::optional<std::string> xfailBoxesReason(const std::string& c);
   ```
   A separate XFAIL is needed: a test-first `-- BOXES: 0` marked `-- XFAIL-NATIVE` would pass under AOT (which
   ignores BOXES) and report XPASS.
2. `test/ElmE2ETestBase.hpp`:
   - `ElmSharedTestResult` gains `bool boxesRecorded; uint64_t boxes[3];`;
   - a test with BOXES is spawned with `ECO_INLINE_ALLOC=0` and `ECO_BOX_CENSUS_OUT=<mlirPath>.boxes.tsv` (stale
     file removed first): the child lowers the program in-process (`EcoRunner::runFile` → `runPipeline` →
     `runEcoBackend`), `inlineAllocEnabled()` reads the variable once into a static
     (EcoToLLVMInternal.h:1282-1288), and the spawn environment is added to the parent's
     (SpawnedChildren.hpp:229-233);
   - a test whose `-- ENV:`/`-- UNSETENV:` names either variable, or that has `XFAIL-BOXES` without `BOXES`, is a
     directive error;
   - child side, in `runElmChild` after either mode and in `detail::processOutputAtExit` (the `std::exit` path):
     `eco_box_census_totals(shared->boxes)`, `shared->boxesRecorded = true`,
     `eco_box_census_write(getenv("ECO_BOX_CENSUS_OUT"))`;
   - parent verdict, after the existing one and before `applyXfail`, when BOXES is set and the test passed:
     `!boxesRecorded` fails ("BOXES: no census recorded"); a total above n fails with `BOXES: N boxed (Int a,
     Float b, Char c), at most n`, the census file's path and top row (300 characters), the test MLIR's
     `eco.box` lines on `i64`/`f64`/Char operands (`readMlirAsText`; not `i1`), and the hint to run
     `scripts/box-census.py --binary test=<the test binary> <file>`; then `XFAIL-BOXES` turns a BOXES-only
     failure into XFAIL and a pass into XPASS; then `applyXfail` as today;
   - corpus mode: with `ECO_TEST_BOX_CENSUS_DIR` set, every child gets the two variables, path
     `<dir>/<testName with '/' as '__'>.tsv`, and no check.
3. `test/aot_e2e_main.cpp`: call both extractors (a malformed line fails the test), then ignore them; say so in
   the header comment. `run-js-e2e.js`: say in its header comment that both directives are ignored.

**0.3 `scripts/box-census.py`** (next to `scripts/ctor-census.py`):
```
box-census.py [--binary NAME=PATH ...] [--by producer|site|stack|file] [--top N]
              [--helpers REGEX] [--keep-ids] [--max N] [-o SYM.tsv] FILE.tsv [FILE.tsv ...]
```
- sums identical stacks across files;
- symbolizes `NAME+0xOFF` frames against `nm -n --defined-only PATH`: look up `OFF - 1 + base`, `base` being
  the lowest page-aligned `PT_LOAD p_vaddr` (0 for PIE); demangles with `c++filt`; raw `0x...` frames (JIT code)
  print as `<jit>`;
- unless `--keep-ids`, normalizes names: strip `_\$_\d+`, `\$sret`, `\$cap(_n\d+)?`, and map
  `__closure_wrapper_typed_F` and `__closure_sat_F` to `F` (their frames are F's body inlined);
- skips helper frames by default: `eco_alloc_(int|float|char)(_fast|_slow)?`, `eco_init_(int|float|char)_at`,
  `eco_box_census_note`, `Elm::alloc::(allocInt|allocFloat|allocChar|boxElement)`, `Elm::DirectCall::box`,
  `Elm::(HeapStore|DirectStore|SnapshotStore)::box`;
- `--by producer` (default): the first non-helper frame and its caller, with counts and shares; `--by file`: per
  test;
- always prints `total int float char`; exits 2 if the aggregate differs from the raw sum, 1 with `--max N` if
  the total is above N.

**0.4 `scripts/box-census-selfbuild.sh LABEL [ENV=VAL ...]`** (modelled on `scripts/ctor-census-selfcompile.sh`):
- `MLIR=${ECO_CENSUS_MLIR:-$BK/bin/eco-compiler.mlir}` (Stage 5, as the baseline); `bin/eco-compiler-boot.mlir`
  (Stage 7a) for the shipped compiler;
- `env "$@" ECO_INLINE_ALLOC=0 build/runtime/src/codegen/eco-boot-native $MLIR -o $OUT/census-bin`;
- a fresh project `$OUT/proj` (`cp $BK/elm.json`; `src -> $ROOT/compiler/src`; `version ->
  $ROOT/build/compiler/version`; verified: 294 modules), so the cache is cold and the bootstrap's own
  `eco-stuff` is untouched;
- `cd $OUT/proj && ECO_BOX_CENSUS_OUT=$OUT/boxes.tsv $OUT/census-bin make --optimize --kernel-package
  eco/compiler --local-package eco/kernel=$ROOT/eco-kernel-cpp --local-package
  eco/system=$ROOT/system-kernel-cpp --output=$OUT/workload.mlir $ROOT/compiler/src/Terminal/Main.elm`;
- `box-census.py --binary census-bin=$OUT/census-bin $OUT/boxes.tsv | tee $OUT/report.txt`, with the MLIR path
  and the cache state written into the report; output in `build/box-census/LABEL/`;
- after a compiler change the census needs a fresh `eco-compiler.mlir`
  (`ninja compiler/build-kernel/bin/eco-compiler.mlir`, Stages 1-5; ~20 minutes).

**0.5 TLA canary.** The census's `std::atexit` fires `grep F.atexit` (M6). Add an M6 AUDIT.md entry and the
box-census dump to M6 MAPPING.md's "other `std::atexit` handlers" row (MAPPING.md:148), then
`check-tla-manifest.sh . --update`. The entry says: the handler is registered from a static initializer, only
when the variable is set, so it runs after `stopAllAtExit`; it reads only counters and a map the mutator owns,
calls `dladdr` (the loader's lock), `__cxa_demangle` (malloc) and `fopen`, takes no gang, pool or allocator lock
and touches no heap object; in embedding, `atexitStopEcoThread` (registered later) joins the eco thread first;
verdict: no model change.

**0.6 Tests of the tooling.**
- `test/allocator/BoxCensusTest.cpp`, a case of an isolated suite (`kernelIsolated`, so the census state dies with
  the child): `eco_box_census_start()`; each of `allocInt`/`allocFloat`/`allocChar`, `boxElement(., 1..3)`,
  `eco_alloc_*`, `_fast`/`_slow` and `eco_init_*_at` (on memory from `eco_gc_alloc_region_fast`) adds exactly 1
  to its counter; a Bool box, `eco_alloc_cons` with a raw head and an `unboxedInt` slot add 0;
  `eco_box_census_write` writes rows whose sums equal the totals.
- E2E `test/eco-elm/src/BoxesDirectiveZeroTest.elm`, `-- BOXES: 0`: Int, record and list code that logs only
  Strings and lists (`Debug.log` of a bare primitive boxes until step 7b).
- E2E `test/eco-elm/src/BoxesDirectiveSortByTest.elm`, `-- BOXES: 0` and `-- XFAIL-BOXES: List.sortBy boxes
  elements until step 1` (three Int elements): exposes step 1's defect first; step 1 turns it into XPASS and
  removes the marker.

**0.7 Baselines** (recorded in §8; done before step 1, and any new producer they find becomes a step: §2):
`scripts/box-census-selfbuild.sh step0` on Stage 5 and on Stage 7a MLIR; the
benchmark suite and the self-build wall time, once (the reference for §7's final measurement); the E2E corpus
census (`ECO_TEST_BOX_CENSUS_DIR=... build/test/test > file 2>&1`, then `box-census.py --by file`), which is a
full corpus run: on the user's go.

**0.8 What the corpus census found (2026-12-08), and what it added.** By site (`box-census.py --by site`, the
corpus run's 938 census files):

| Boxes | Producer | Step |
|---|---|---|
| 110,526 | `listToKindedVectors` (`sortBy`/`sortWith`; 110,406 Chars in CharCaseFullRangeTest) | 1 |
| 119,074 | compiled code (`<jit>`): by the consumer of each primitive `eco.box` in the boxing tests' MLIR, `Json.addEntry` (106,133 in DecodeLargeArrayTest; 17 sites in 15 tests), `Stream.write`/`enqueue`/`custom` (~10,000, 13 sites), `FNV.hashed` (6f), `Debug.log` (`eco.dbg`, 1,324 sites in 690 tests) and `Debug.toString` (7b), `Dynamic.from_typed` (6e), `Platform.leaf` (4), `VirtualDom.lazy`-`lazy8` (37 boxes, 1 test) | 7, 7b, 6e, 6f, 4 |
| 79,709 + ~800 | Task-binding captures of ids (`Stream.read` and 19 other eco/system kernels, `exitWithCode`, `Process.sleep`) | 6c |
| 1,024 | `scheduleTimerTick` | 6d |
| 60 | `dynamicOfElem` | 6e |
| 36 / 41 | `gatherList` / `workerSendToAppEvaluator` + `initWorker` | 4 / 5, 6a |
| 12 | `MVar.put_Int` | 6b |
| 15 | `finish(HPointer*)`: `finishDirect` (9), `decodeAutoTape` (6) | 8 |
| 11 | Stream's `pushListOutputs`/`drive` (readQ) | 7 |
| 6 | `spliceArgsForSaturatedCall` (a boxed closure slot: the callee's ABI) | listed |

Added to the plan by this census: `Json.addEntry` variants and the Stream queue as slots (step 7: both were
census-gated, and both have hits), `decodeAutoTape`'s finish (step 8), and **`VirtualDom.lazy`-`lazy8` as a
listed box** (REP_BOX_001): each argument is an independent type variable stored in the lazy node, so variants
would number 4^n per arity, for 37 boxes in one test. No `if` or `crash` join box occurs outside the compiler.

The corpus run also exposed a defect of the census's own lowering mode: with `ECO_INLINE_ALLOC=0`,
`lowerAllocGroups` asserted ("expected group member after leader") on
CovBytesFusionEncodeWithEndiannessThatIsNotAConstructorTest, because SpanToLLVM (between EcoGCPrepare and the
lowering) puts an `unrealized_conversion_cast` of a group member's result right after it. Fixed in
EcoToLLVMHeap.cpp: such a cast stays inside the group (the members' fields are stored before the moved ops and
their results replaced), anything else cuts the group into a lowered prefix and Stage 2 singletons. Test:
`test/eco-elm-bytes/src/AllocGroupNoInlineSpanCastTest.elm` (`-- BOXES: 0`, so it runs without inline
allocation).

### Step 1. `List.sortBy` and `sortWith` never box

**Errors to avoid.**
- `kernelListMapN`'s prebox (ListExports.cpp:319, :441), `directElementArg` (JsArrayExports.cpp:236-238) and the
  JsArray fold element (:707) box only when the closure's own slot is boxed: the callee's ABI. Do not change
  them; fix their comments to say so (they are among REP_BOX_001's listed boxes).
- The JsArray fold *result* boxes (:714, :769) come from the kernel's `b` result: step 7, not here.
- When an element is raw and the closure slot is boxed, the generic path boxes the same value in
  `convertArgToSlotKind`; routing it there gains nothing. Box inline with `DirectCall::box` (a listed box).
- `listToVectorU64` has one caller (`Elm_Kernel_List_toArray`'s non-list fallback, ListExports.cpp:716-718),
  where the list is always empty: delete it.

**Implementation.**
1. `elm-kernel-cpp/src/DirectCall.hpp`: a test switch `#if ECO_TEST_HOOKS static inline bool testDisabled =
   false; #endif`; the constructor returns early when it is set, next to the `ECO_HEAP_VALIDATE` early return
   (DirectCall.hpp:45-47; validate builds always take the generic path already).
2. `ListExports.cpp`: replace `listToKindedVectors` with `void listToElems(HPointer list, alloc::RootedElems&
   out)`: walk with `alloc::ListCursor` into a local `std::vector<{Unboxable, u8}>` (no allocation), then
   `out.push(head, kind)` per element.
3. `listFromPermutation(const std::vector<size_t>& idx, const alloc::RootedElems& e)`: build
   `std::vector<std::pair<Unboxable,u8>>` from `e.get(idx[k])`, `e.kind(idx[k])` (no allocation in between), and
   return `alloc::listFromUnboxables(vec)` (HeapHelpers.hpp:1261).
4. `Elm_Kernel_List_sortBy`:
   - construct `RootedElems elems(n)` and call `listToElems` **before** `saved = rs.stackRangePoint()`, so the
     later `restoreStackRangePoint(saved)` (ListExports.cpp:855, :927) never pops its record; scope the
     `DirectCall` inside;
   - DirectCall path: `ak = dc.argKind(0)`, `keyKind = dc.resultKind()`; per element, with `k = elems.kind(i)`
     and `u = elems.get(i)`: `k == ak` passes the raw word (Char masked to 32 bits) or `encode(u.p)` for kind 0;
     `k == 0 && ak != 0` passes `DirectCall::unbox(encode(u.p), ak)`; `k != 0 && ak == 0` passes
     `DirectCall::box(raw, k)` (the callee's ABI); `k != 0 && ak != 0 && k != ak` is `canonicalKindDefect`;
   - generic path (`!dc.ok()`): read the closure once; `keyKind = result_kind` when `max_values - n_values ==
     1`, asserted (a key function `a -> comparable` is exactly saturated, since a comparable is never a
     function; `eco_apply_closure_eval` asserts `desired_kind == 0` on under-application, :2644-2648); per
     element an `EvalParamLayoutN<1>` with `kinds[0] = elems.kind(i)` and `eco_apply_closure_eval(cl, &arg, 1,
     asLayout(&lb), &slot, keyKind)`. It passes an equal kind through unchanged (RuntimeExports.cpp:2860) and
     returns the result unconverted when K equals `desired_kind` (:3096-3097);
   - keys: raw in `rawKeys` (never rooted) when `keyKind != 0`; boxed in the Nil-filled rooted `keys` vector as
     today; the three typed `stable_sort` arms and the `Utils::compare` arm unchanged.
5. `Elm_Kernel_List_sortWith`: the same argument rule for both arguments, read immediately before `dc.call`
   (DirectCall roots its own `args_`, so `aRoot`/`bRoot` go); the generic path with an `EvalParamLayoutN<2>`
   and `desired_kind = 0` (an Order is an embedded constant), which also covers a curried comparator
   (over-application carries each argument's kind into the next stage, RuntimeExports.cpp:2667-2699).
6. Delete `callUnaryClosure`, `callBinaryClosure` and `listToVectorU64`; `Elm_Kernel_List_toArray`'s fallback
   returns `alloc::allocArray(0)`.
7. Licence: ListExports.cpp is pinned by about 14 rows (`Elm.List.cons`, `fromArray`, `toArray`, `map2`-`map5`,
   `sortBy`, `sortWith`, `Elm.Kernel.List.fromArray`/`toArray`): one dated audit line each in
   `compiler/src/Compiler/Monomorphize/Solver/kernel-license-audit.csv` (newline line endings), then
   `test/scripts/check-kernel-license-manifest.sh /work --update`.

**Tests.**
- New `test/kernel/ListSortKernelTest.cpp`/`.hpp` (added to `test/CMakeLists.txt` near :204, included and
  registered in `test/main.cpp` near :696): `List Int`, `List Float`, `List Char` (built with
  `cons_Int`/`cons_Float`/`cons_Char`) and `List String`, mock evaluators with declared slot kinds (the
  `GenericApplyBoxingTest.cpp` `declareSlotKinds` pattern); with `eco_box_census_start()`: zero new boxes, a
  stable order, NaN ordered as `Utils::compareFloat` orders it, result cells keeping their kinds; each case with
  `DirectCall::testDisabled` true and false; a boxed-slot closure over an Int list gives exactly n boxes; a
  curried two-stage comparator for `sortWith`.
- E2E `test/eco-elm/src/SortByPrimitiveKeysTest.elm` (`-- BOXES: 0`): sortBy and sortWith over Int, Float and Char
  elements and keys, stable order, NaN keys; `BoxesDirectiveSortByTest`'s `XFAIL-BOXES` removed.

### Step 2. Unboxed `crash`: `crash_Int`, `crash_Float`, `crash_Char` (D1)

**Implementation.**
1. `KernelAbi.elm` (§3): `primitiveSuffix`, `isBoxedVar`, `selectsByResult`; the `callInstanceResultType`
   branch; in `kernelInstanceSymbol`, before `_ -> rootSymbol` (KernelAbi.elm:383), the arm
   `( "Crash", "crash", [ Mono.MString ] ) -> suffixed (primitiveSuffix key.resultType)`. `Expr.elm` needs no
   change for this step: `genericKernelCall` already passes the result type through `callInstanceResultType`
   (Expr.elm:4072), and `deriveKernelInstanceAbi` gives the call an `i64` result. `if bad then crash msg else n`
   then is an `eco.case` of `i64` branches. Do **not** add Crash to `suffixSelectingKernels` (§3).
2. C++, `eco-kernel-cpp/src/eco-kernel/CrashExports.cpp` and `eco-kernel-cpp/src/eco-kernel/KernelExports.h`
   (~:84):
   ```cpp
   /// Crash.crash at a call whose result is an Int (Float, Char); never returns.
   int64_t  Eco_Kernel_Crash_crash_Int(HPtr message);
   double   Eco_Kernel_Crash_crash_Float(HPtr message);
   uint32_t Eco_Kernel_Crash_crash_Char(HPtr message);
   ```
   Each body is one `ECO_KERNEL_GUARD( Crash::crash(message.toBits()); return 0; )` (`0.0` for Float;
   `Crash::crash` ends in `[[noreturn]] eco_terminate_process`). No RuntimeSymbols entry (whole-archived).
3. Licence: CrashExports.cpp pins `Eco.Crash.crash`: one audit line ("adds _Int/_Float/_Char; each calls the same
   Crash::crash and never returns; result never inhabited; no storage, no closure; B1-B3 unchanged"), then
   `--update`. Crash.cpp is pinned too: leave it unchanged.

**Tests.**
- `compiler/tests/Compiler/GenerateMlir/KernelAbiTest.elm` (hand-built keys): `{prefix="Eco", home="Crash",
  name="crash", argTypes=[MString], resultType=MInt}` gives `Eco_Kernel_Crash_crash_Int`, args `[!eco.value]`,
  result `i64`; `MChar` gives `_Char` and `i32`; `MString` the root and `!eco.value`; `callInstanceResultType
  "Crash" "crash" (MVar id CEcoValue) MInt == MInt`, and with `MString` the `MVar`.
- E2E `test/eco-kernel/src/CrashPrimitiveBranchTest.elm` (eco-kernel's elm.json has both local packages;
  eco-system's cannot import `Eco.Crash`): `assertI : Int -> Int` and `assertF : Float -> Float` of the
  `assertStageArity` shape, called many times; `-- CHECK: sum: ...`; `-- CHECK-MLIR: <{callee =
  @Eco_Kernel_Crash_crash_Int}> : (!eco.value) -> i64` and the Float one; `-- CHECK-MLIR-NOT: <{callee =
  @Eco_Kernel_Crash_crash}>`; `-- BOXES: 0`. CHECK-MLIR is unordered and has no working LABEL
  (CheckPatterns.hpp:28-34): pin callee and type strings, not function-local `NOT eco.box`.
- `test/eco-kernel/src/CrashPrimitiveExitTest.elm`: the `crash_Int` arm taken, `-- CHECK: Eco crash: boom`,
  `-- EXIT: 1`. `CrashExitPendingTimerTest` stays the boxed-type exit pin.

### Step 2b. `if` takes its result type from the Elm type, as `case` does, for Int, Float and Char (D1)

**What and why.** Off the result spine, `generateIf` declares its `eco.case`'s result type as the **then**
branch's SSA type (Expr.elm:4579-4586) and coerces the else branch to it, while `generateCase` always declares
`spineResultMlirType ctx resultMonoType` (Expr.elm:6352, 6382-6385), the ABI type of the Elm type. So an `if`
whose then branch is a type-variable kernel result (`!eco.value`) and whose Elm type is Int boxes its else branch;
the same code written as a `case`, or with the branches swapped, does not. This step aligns `if` with `case` for
primitive results. Together with step 2 it removes the crash-join boxes twice over (each change alone suffices for
`crash`); the alignment also covers every other type-variable result in a then branch (`Debug.todo` through a
polymorphic helper, F5; kernels step 7 has not given variants).

**Bool and aggregates stay as they are.** The Elm type's ABI is `!eco.value` for Bool (`monoTypeToAbi`,
Compiler/IR/Mono/Abi.elm:72-88) and for tuples and records, while their then branches usually give an `i1` or a
value aggregate: declaring the Elm type there would box Bools (a constant word, no allocation, but a select) and
materialize aggregates. So the rule applies only when the Elm type's ABI is a primitive.

**Implementation.**
1. `compiler/src/Compiler/GenerateMlir/Expr.elm`, `generateIf`, the `resultMlirType` binding:
   ```elm
   resultMlirType =
       case ctx.sretTailLayout of
           Nothing ->
               let
                   elmAbi =
                       Types.monoTypeToAbi resultMonoType
               in
               if Types.isPrimitiveAbi elmAbi then
                   -- An Int, Float or Char if: the Elm type's ABI, as generateCase declares, so that a then
                   -- branch of `!eco.value` (a type-variable kernel result) is unboxed instead of the else
                   -- branch being boxed.
                   elmAbi

               else
                   thenRes.resultType

           Just _ ->
               spineResultMlirType ctx resultMonoType
   ```
   `Types.isPrimitiveAbi` is true for `I64`, `F64` and the Char type (`ecoInt`, `ecoFloat`, `ecoChar`); add it to
   `Compiler/GenerateMlir/Types.elm` if no such helper exists (check `Types` for an equivalent first). The then
   branch is then coerced by the existing `coerceResultToType thenRes... resultMlirType` (an `eco.unbox` of a
   `!eco.value`, which for `crash` never executes), and the else branch as today.
2. `generateIf`'s docstring: "The case's result type is the Elm type's ABI type when that is Int, Float or Char (as
   `generateCase` declares it), else the then branch's SSA type, and the other branch is coerced to it; on the
   result spine it is the spine's type (`spineResultMlirType`)."
3. Nested `if`s: `generateIf` recurses for `else if` chains with the same `resultMonoType`, so every level takes
   the same primitive type; no other caller passes a different type.
4. Docs: `design_docs/theory/backend/` (or wherever the codegen of `if` is described: grep `eco.case` and `case_kind
   = "bool"`) gets the rule; no invariant row describes it today (none found), so none changes; add a sentence to
   CGEN's `if` row if one is found during implementation.

**Tests.**
- Compiler unit test `compiler/tests/Compiler/GenerateMlir/IfResultTypeTest.elm` (the `Pipeline.runToMlir` /
  `runToMlirStage5` pattern): `f n = if n > 3 then Eco.Crash.crash "x" else n` (before step 2's variants are
  selected, or with a kernel that has no variant) generates an `eco.case ... -> (i64)` with no `eco.box`; the
  same for Float and Char; a Bool-valued `if` keeps an `i1` result; a tuple-valued `if` keeps its aggregate.
  Under both engines.
- E2E `test/eco-kernel/src/IfPrimitiveJoinTest.elm`: the then-branch-kernel shape at Int, Float and Char through a
  polymorphic helper `myCrash : String -> a` (so no variant applies), called many times with the else branch taken;
  `-- CHECK: ...` results; `-- BOXES: 0`.
- The full E2E corpus at the end (the change touches every `if` with a primitive result that today has a
  non-primitive then branch; with the D1 variants in place it is rare, but every `if` is generated through it).

### Step 3. Typed variants chosen by the argument's type

**What the first draft got wrong.** It proposed seeing through erased wrappers in `kernelInstanceSymbol`. After
`EraseWrappers` no reachable type mentions an erased custom type (MONO_031; EraseWrappers.elm:28-31), and
`kernelInstanceSymbol` receives the kernel's ABI parameters (`elmSig.paramTypes`), never the arguments' types.
The box (subst only, §1) comes from the kernel keeping its boxed ABI parameter while the argument is an `i64`
after erasure. The fix is §3's argument half. ("Tagged or Nullable forms that are primitives at the machine
level" do not exist: both refuse primitive payloads, HEAP_085, HEAP_086.)

**Implementation.**
1. `KernelAbi.elm`: `selectsByArgument` and `callInstanceArgTypes` (§3); the docstrings.
2. `Expr.genericKernelCall`: `keyArgs` as §3 describes.
3. No change to Specialize, Translate, TypedKernelValues or AliasForward.

**Tests.**
- `KernelAbiTest.elm`: `callInstanceArgTypes` on `Scheduler.succeed` with ABI `[MVar 0 CEcoValue]` and argument
  `[MInt]` gives `[MInt]` (symbol `_Int`, parameter `i64`); with `[MString]` unchanged; `List.map2` never
  refined; `Basics.add` (CNumber) never refined.
- `compiler/tests/Compiler/GenerateMlir/KernelVariantSelectionTest.elm` (the `Pipeline.runToMlir` /
  `runToMlirStage5` pattern of TypedDebugValuesTest.elm:66-69): `type MyVar a = MyVar Int`, a polymorphic CAF
  `newEmpty : Task Never (MyVar a)` used at two types; `Elm_Kernel_Scheduler_succeed_Int` present and
  `callee = @Elm_Kernel_Scheduler_succeed}` absent, **under both engines** (adapt if the test environment lacks
  `Task`).
- E2E `test/eco-mlir/src/ErasedWrapperTaskTest.elm`: `-- CHECK-MLIR: @Elm_Kernel_Scheduler_succeed_Int`,
  `-- BOXES: 0` (solver only; the unit test covers subst).

### Step 4. Ports carry primitives raw end to end

**Errors to avoid.**
- `deliverOutgoing(PortInfo*, tg::Slot)` by value is unsafe: today's `const HPointer&` points into a rooted slot
  on purpose, because a direct build in one subscriber can collect and move the payload before the next
  subscriber runs (PortRuntime.cpp:455-458). Pass the rooted container and an index, and re-read per subscriber.
- `Cmd.map` over a port command calls `callClosure2(mapFn, applyFn, value)` (PlatformRuntime.cpp:514), where
  `mapFn` is `outgoingPortMapEvaluator`, the identity (PortRuntime.cpp:181), whose slots are all boxed.
- `listFromEncoded`'s tag-derived unboxing must stay for every other manager's command list and for leaves still
  made by the generic `leaf`.
- An erased-wrapper payload (`port p : MyId -> Cmd msg`) is `MCustom` at monomorphization and `MInt` only after
  `EraseWrappers`: select in code generation (§3), not by changing `Mono.portLeafValueType`.

**Implementation.**
1. Compiler: `( "Platform", "leaf" )` is in `selectsByArgument`; `kernelInstanceSymbol` arm
   `( "Platform", "leaf", [ Mono.MString, v ] ) -> suffixed (primitiveSuffix v)`. The monomorphizers stay; the
   `portLeafValueType` docstring says code generation selects `leaf_Int`/`_Float`/`_Char`.
2. `elm-kernel-cpp/src/core/PlatformExports.cpp`, `elm-kernel-cpp/src/KernelExports.h`: `HPtr
   Elm_Kernel_Platform_leaf_Int(HPtr home, int64_t v)`, `_Float(HPtr, double)`, `_Char(HPtr, uint64_t c_raw)`
   (masked to 32 bits): `fields[0].p = home`, `fields[1] = unboxedInt/Float/Char(v)`, `alloc::custom(Fx_Leaf,
   fields, kind << 2)` (the router's encoding, PlatformRuntime.cpp:233); the file's header comment ("whose fields
   are all boxed") changes. `KERNEL_SYM` x3 after RuntimeSymbols.cpp:1126. Licence: PlatformExports.cpp pins
   `Elm.Platform.batch`: one audit line.
3. `runtime/src/platform/PlatformRuntime.hpp`: `struct EffSlot { uint64_t bits; uint8_t kind; };`;
   `PerManagerEffects::cmdHPs` becomes `std::vector<EffSlot>` (`subHPs` stays boxed); the root scanner
   (PlatformRuntime.cpp:179) evacuates only `kind == 0` (a raw word given to `evacuate` is heap corruption);
   `ManagerInfo` gains `bool cmdMapIsIdentity`, set by `buildPortManager` for outgoing ports. `syncHeapGeneration`
   already clears the scratch (:114).
4. `gatherEffects`: `vk = customSlotKind(custom, 1)`; the value is `custom->values[1]` as an `Unboxable`. When
   `vk != 0`: with no taggers, or `cmdMapIsIdentity`, push `{bits, vk}`; otherwise call the map through
   `callClosureK` (step 5) with argument kinds `{0, vk}` (the box is then the callee's ABI). Root a value with a
   `StackRootGuard` only when its kind is 0.
5. `listFromEncoded(const std::vector<EffSlot>&)`: `kind != 0` → `elems.push(u, kind)`; `kind == 0` → the
   existing tag-derived conversion.
6. `PortRuntime.cpp`: `gatherList` fills an `alloc::RootedElems` (`push(head, kind)`, no box);
   `portOutgoingOnEffectsEvaluator` keeps a `RootedElems values` and calls `deliverOutgoing(port, values, i - 1)`.
   The incoming path's taggers are always kind 0: a `RootedSlots` overload stays.
7. `deliverOutgoing(PortInfo*, const alloc::RootedElems& vals, size_t i)`: the buffered retain is
   `snapshot::retain(tg::Slot{bits(vals.get(i)), vals.kind(i), type})` (retain keeps an unboxed root as it is,
   SnapshotSpace.cpp:299); each sink gets `callHostWithBoundary(*sink, port, vals, i, type)`, which re-reads
   `vals.get(i)` at entry, builds `tg::Slot s{bits, kind, type}` once after `captureHere` and before the
   `DeliveryFrame`, and uses it for the frame and both `borrowed(...)` cursors (replacing the hard-coded kind 0
   at PortRuntime.cpp:443, :478, :496, :502). Keep a `deliverOutgoing(PortInfo*, const HPointer&)` overload if a
   test or the embed API calls it (grep `deliverOutgoing(` in `test/`).
8. HEAP_096 is unaffected: no Elm code runs inside `callHostWithBoundary`.

**Tests.**
- `test/platform/PortRawPayloadTest.cpp` (new): an outgoing port of type Int, an `Fx_Leaf` from
  `Elm_Kernel_Platform_leaf_Int`, enqueued and dispatched: a subscriber reads 42 (`eco_value_int`); zero census
  boxes; a minor and a major GC forced inside the first subscriber through a direct build, after which the second
  subscriber still reads its payload (with a String payload: the regression test for the by-value hazard); a port
  with no subscriber buffers the raw payload and a later subscriber reads 42.
- `KernelAbiTest`: leaf key `[MString, MChar]` gives `_Char`, args `[!eco.value, i32]`.
- E2E `test/eco-elm/src/PortLeafRawIntTest.elm` (from PortEchoIntTest; `-- CHECK-MLIR: <{callee =
  @Elm_Kernel_Platform_leaf_Int}> : (!eco.value, i64) -> !eco.value`, `-- BOXES: 0`), and the same for Float,
  Char, an erased-wrapper payload, `Cmd.map` over an Int port, and a `Cmd.batch` of Int port commands (the order
  CmdBatchOrderTest checks).

### Step 5. Kind-aware closure calls from the runtime

**Errors to avoid.**
- `std::span<const Slot>` cannot be handed to `eco_apply_closure_eval`: it roots `typed_args` by kind and the
  collector rewrites that array in place (`pushRootsByKinds`, RuntimeExports.cpp:2624-2627). Copy into a mutable
  local array.
- `desired_kind` may be non-zero only when the arguments exactly saturate the closure (asserted :2644-2648):
  choose it from the closure.
- `runtime/src/platform/Scheduler.cpp` is licence-pinned (six `Elm.Scheduler.*` rows): put the new API in a new
  file.
- The command slot of `init`/`update` (PlatformRuntime.cpp ~726, ~864) never holds a primitive: only the model
  slot (~721, ~859) matters.
- The mailbox (Scheduler.cpp ~428) is half a path: the sender (`Platform.sendToSelf`, `captureSend`,
  PlatformExports.cpp:40-46) boxes first, and every effect manager is C++ and sends no primitive self-message.
  Likely zero boxes today: gated on the census.

**Implementation.**
1. New `runtime/src/platform/ClosureCall.hpp` (namespace `Elm::Platform`):
   ```cpp
   struct KSlot { uint64_t bits; uint8_t kind; };   // kind 0: an encoded HPointer
   // Applies `closure` to `n` arguments, each in its own kind. Returns the result in the closure's own result kind
   // when the arguments exactly saturate it, else boxed. May collect: the caller's HPointer locals are stale after
   // it, as with callClosureN; a raw slot is never put in a StackRootGuard.
   KSlot callClosureK(HPointer closure, const KSlot* args, uint32_t n);
   // As callClosureK, boxing a primitive result, for callers whose contract is an HPointer.
   HPointer callClosureBoxed(HPointer closure, const KSlot* args, uint32_t n);
   ```
   Body: copy `args` into `int64_t tmp[n]` and an `EvalParamLayoutN<8>` (heap-allocated above 8); resolve the
   closure; `want = (max_values - n_values == n) ? result_kind : 0`; `eco_apply_closure_eval(HPtr(encode(closure)),
   tmp, n, asLayout(&lb), &slot, want)`; return `{slot bits, want}`.
2. `PlatformRuntime::makeFlags` returns `KSlot` (~784: no box); `flagsInit_` (~763) through `callClosureK`.
3. `initWorker`: root the flags only when kind 0 (`ecoRoot1Push` conditionally); `init` through `callClosureK`;
   the model slot read without boxing (`initTuple->a` with its kind) and stored with `setModel` (step 6a); `cmd0`
   rooted as today; `subscriptions` through `callClosureK`.
4. `workerSendToAppEvaluator`: `callClosureK(updateFn, {{msgEnc, 0}, model()}, 2)`; the tuple's slot a read as
   `(Unboxable, kind)`, slot b as `.p`; `setModel(bits, kind)`; `subscriptions` through `callClosureK`.
5. `PortRuntime::drainPendingSends`: the payload stays a `KSlot`; the `StackRootGuard({&subs, &payload})` (~584)
   becomes a guard on `subs` plus one on `payload` only when its kind is 0; remove `boxElement` (~609); each
   tagger through `callClosureBoxed` (`deliverToApp` takes an HPointer; a tagger returning a primitive message is
   boxed there, the callee's contract).
6. `system-kernel-cpp/src/eco-system/Stream/Stream.cpp` (~437-459): the custom stream state is a slot
   (`customStateEnc` plus `customStateKind`), the step function called through `callClosureK`; the readQ (:409)
   hands values to Elm boxed through `read`'s type-variable result (step 7).
7. Mailbox (only if the census shows boxes): `MailboxPopResult` gains `Unboxable val; u8 kind` (remove :426-429),
   `selfMsgHandlers_` takes a `KSlot`, receive (:1118) through `callClosureK`; useful only together with typed
   `sendToSelf` variants. Scheduler.cpp re-audit (six lines) if done.

**Tests.**
- `test/platform/ClosureCallTest.cpp` (new): mock evaluators with Int, Float and Char slots: `callClosureK` passes
  raw words and returns raw results, zero census boxes; a boxed closure slot gets a box; over-application of a
  curried closure gives the right result; a minor GC inside the evaluator leaves the raw arguments as they were.
- E2E `test/eco-elm/src/WorkerIntModelTest.elm` (`-- BOXES: 0`): `Platform.worker` with an `Int` model and an Int
  flag (`-- FLAGS:`), an update counting port messages, an incoming port with an `Int -> msg` tagger fed by the
  harness echo; eco-elm copies of the `CovPortIncoming*` shapes with `-- BOXES: 0`.

### Step 6. Runtime state as slots

**Errors to avoid.**
- Task bindings do not keep their payload in the Task's `value`: `makeBinding` captures it boxed in slot 0 of the
  binding's callback closure (runtime/src/platform/TaskBinding.hpp:156-170), and a `Task_Binding`'s `value` is
  Nil (Scheduler.cpp:229-232). The fix is a typed capture.
- The effect managers' states hold no box: every manager is C++ with a boxed state (registrations at
  PortRuntime.cpp:417, TimeEffectManager.cpp:436, HttpEffectManager.cpp:423, TaskEffectManager.cpp:205 and the
  five eco/system managers). Do not make them slots.
- The Time manager's boxes are captures of a C++ tick closure (TimeEffectManager.cpp:136-145), not a binding.
- `witnessFor` takes `()` (Dynamic/Internal.elm:67-69): no payload, no variants.
- `Dynamic.from` is emitted by `generateDynamicTypedCall` (Expr.elm:7876-7935), which boxes explicitly and calls
  `Eco_Kernel_Dynamic_from_typed` with hard-coded `(!eco.value, i64)`; KernelAbi is not involved.
- `Hash.value` in polymorphic code, on a wrapper that holds a raw primitive, must box: that allocates, so it
  cannot stay the Pure `eco.hashed.value` op (EcoArithOps.td:888-903).
- The value hash needs no change: it reads only `hd->hash` (ValueHash.cpp:516-520, :695).

**6a. The program's model** (`runtime/src/platform/PlatformRuntime.hpp`/`.cpp`).
1. `uint8_t modelKind_ = 0`; `get/setModelStorage` become `KSlot model() const` and `void setModel(uint64_t bits,
   uint8_t kind)` (the header comment at :211 changes).
2. The scanner (PlatformRuntime.cpp:138-139): `if (modelStorage_ != 0 && modelKind_ == 0) evacuate(...)`.
3. Delete `modelRooted_` and `eco_gc_add_value_root(&modelStorage_)` (PlatformRuntime.cpp:867-870): the model is
   no longer a value root (external scanners run in every collector: NurserySpace.cpp:592, NurseryParallel.cpp:
   722, NurseryRegion.cpp:968, ThreadLocalHeap.cpp:1146). Check that nothing else reads the value-root list for
   the model.
4. `syncHeapGeneration` sets `modelKind_ = 0`.
5. The three manager-state `assert`s (PlatformRuntime.cpp:297, :435, :653) become always-on aborts (with NDEBUG a
   raw state would be read as `.p`).

**6b. MVar** (`eco-kernel-cpp/src/eco-kernel/MVar.hpp`/`.cpp`, `MVarExports.cpp`).
1. `struct Val { uint64_t bits; uint8_t kind; };`; `MVarSlot::value` becomes `std::optional<Val>`;
   `Waiter::pendingValue` a `Val` (Nil, kind 0, for readers and takers).
2. The MVar root scanner (`addRootScanner`; `evacField` on `slot.value` and `w.pendingValue`) evacuates only kind 0.
3. `wakeWaiter(token, Val v)`: kind 0, the existing path; otherwise `succeedTask = sched.taskSucceedKind(u, kind)`
   (a Task records its value's kind in `header.unboxed` bits 1:0, Heap.hpp:1084-1099, honoured by the Succeed
   step, Scheduler.cpp:975-1007, and every collector), rooted, then `callClosure1(resume, succeedTask)`.
4. `processPutArrival(slot, Val)` roots only kind 0; the `read`/`take` evaluators use `taskSucceedKind`.
5. `put(id, uint64_t bits, uint8_t kind)`: the binding closure's capture is `closureCapture(clPtr, u, kind == 0 ?
   PK_Boxed : ParamKind(kind))`, and the evaluator becomes a template `putBindingEvaluator<K>` (an evaluator cannot
   see its closure's kinds), allocated with `allocClosureK(putBindingEvaluator<K>, 3, PK_Boxed)` and reading
   `rawArgs[1]` raw when K is not 0.
6. `Eco_Kernel_MVar_put_Int`/`_Float`/`_Char` call `MVar::put(id, raw, 1/2/3)` (no `allocInt`); the generic `put`
   passes kind 0. Mixed kinds are safe: a boxed value read into an Int continuation is unboxed by
   `convertArgToSlotKind`.
7. Licence: MVar.cpp and MVarExports.cpp pin `Eco.MVar.new` and `Eco.MVar.drop`.

**6c. Task bindings** (`runtime/src/platform/TaskBinding.hpp`, a new section).
1. `using RawBindingBody = HPointer (*)(uint64_t bits);` and `using RawAsyncBindingBody = HPointer (*)(uint64_t
   bits, HPointer resume);`.
2. Trampolines `rawBindingTrampoline<Body>` and `rawAsyncBindingTrampoline<Body>` read `uint64_t bits =
   reinterpret_cast<uint64_t>(rawArgs[0])` and root only `resume`/`task` (modelled on TaskBinding.hpp:86-147).
3. `makeBindingRaw<Body>(uint64_t bits, ParamKind k)` and `makeAsyncBindingRaw<Body>(...)`: `cb =
   allocClosureK(&trampoline, 2, PK_Boxed)`, then `closureCapture(resolve(cb), u, k)`, nothing allocating between.
4. Migrate each site; its body takes `(uint64_t bits)` and reads `static_cast<int64_t>(bits)` instead of resolving
   an `ElmInt`: `SystemExports.cpp:44, :52`; `TerminalExports.cpp:27`; `SocketExports.cpp:86, :95, :104, :113,
   :143` (body readers `Socket.cpp:43, :48`); `UdpExports.cpp:53, :62`; `TlsExports.cpp:52`;
   `WebSocketExports.cpp:114, :132, :139`; `WebSocket.cpp:216`; `StreamExports.cpp:87, :96, :125, :134, :188`;
   `HttpServerExports.cpp:98`; `ChildProcessManager.cpp:195`; `elm-kernel-cpp/src/core/ProcessExports.cpp:54-58`
   (`makeAsyncBindingRaw<sleepBindingBody>(bits(time), PK_Float)`, the body reading a double).
5. Licence: ProcessExports.cpp pins `Elm.Process.sleep`; the eco/system files above are not pinned.

**6d. Time** (`elm-kernel-cpp/src/time/TimeEffectManager.cpp:134-145` and the tick evaluator):
`closureCapture(clPtr, unboxedFloat(intervalMs), PK_Float)` and `closureCapture(clPtr, unboxedInt(gen), PK_Int)`
(nothing allocates between `allocClosure` and the captures, so the guard goes); `timerTickEvaluator` reads
`args[0]` as double bits and `args[1]` as int64; its null-resolve early exit goes.

**6e. `Dynamic`.** A Dynamic is a Custom of two slots (`CTOR_DYNAMIC`: the type id, unboxed Int, and the payload),
and every collector, `visitHeapChildren`, snapshot copy and materialize already read Custom kinds. What changes:
1. `runtime/src/allocator/DynamicHeap.hpp`: `makeDynamicSlot(uint32_t typeId, Unboxable v, u8 kind)` (roots
   `{typeId, bits}`, mask `kind == 0 ? 0x2 : 0`, `c->unboxed = 0x1 | (kind << 2)`); `makeDynamic(typeId,
   HPointer)` calls it with kind 0; `dynamicOfSlot` calls it with the slot's kind (no `boxElement`, :87);
   `payloadKind(d) = customSlotKind(c, 1)`; `slotOf(d)` returns `{bits, payloadKind, type}` (:71); `payloadOf`
   becomes `payloadBoxed(d)` (boxes when the kind is not 0: a GC point, callers root `d`); the header comment
   (:7-12) changes.
2. `runtime/src/embed/EcoValue.cpp:829` (`valueDynamic`): the kind is `customSlotKind(c, 1)`.
3. `system-kernel-cpp/.../DynamicExports.cpp`: `Eco_Kernel_Dynamic_from_typed_Int(int64_t v, int64_t typeId)`,
   `_Float(double, ...)`, `_Char(uint64_t, ...)` calling `makeDynamicSlot`; `unsafeValue` (:266) returns
   `payloadBoxed` (its result ABI) and gains `unsafeValue_Int`/`_Float`/`_Char` returning the raw value (selected
   by result type through `selectsByResult`, §3; compiled code reads it as `SInt (Internal.unsafeValue d)`,
   Dynamic.elm:165-177; kernelInstanceSymbol arm `( "Dynamic", "unsafeValue", [ _ ] ) -> suffixed (primitiveSuffix
   key.resultType)`); `toString` (:320) passes the slot to a new `eco_value_to_string_typed_slot(uint64_t bits,
   uint8_t kind, int64_t typeId)` (RuntimeExports.cpp, built on `print_typed_slot`; shared with step 7b).
4. Compiler: in `generateDynamicTypedCall`, when the symbol is `Eco_Kernel_Dynamic_from_typed` and the value's
   type is `I64`/`F64`/`I32`, call `..._Int`/`_Float`/`_Char` with `[(valueVar, valueType), (typeIdVar, I64)]` and
   no `eco.box`. Check that the borrow pass accepts `POwned` (Facts.elm:580-587) on a non-`!eco.value` operand.
   `Facts.splitSymbol` maps `from_typed_Int` back to the `from` row (one `_Int`, then `_typed`).
5. Builders: `HeapStore::dynamic(typeId, Unboxable, u8)` and `SnapshotStore::dynamic(...)` push `(p, kind)`
   (SnapshotStore.cpp:405-413); `FrameKind::Dynamic` (DynamicBuilder.cpp:883) stops boxing.
6. Equality and hash need no change: mixed kinds compare (`Utils.cpp` `eqUnboxableSlot`, :161-200) and a raw Int
   hashes as a boxed one does (ValueHash.cpp:339-345 against :516-518), so old boxed Dynamics stay compatible.
7. DynamicExports.cpp has no licence pins; Utils.cpp and ValueHash.cpp are pinned but unchanged here.

**6f. The `Hash.Hashed` wrapper.**
1. `runtime/src/allocator/Heap.hpp` `elm_hashed`: `header.unboxed` bits 1:0 are the value's kind; `value` becomes
   an `Unboxable`; `offsetof(value) == 16` stays (static-asserted at EcoToLLVMArith.cpp:1017).
   ThreadLocalHeap.cpp:136-137's comment ("header.unboxed stay 0 (HEAP_089)") changes.
2. Producers (`system-kernel-cpp/src/eco-system/FNV/FNVExports.cpp`): `Eco_Kernel_FNV_hashed_Int(int64_t)`,
   `_Float(double)`, `_Char(uint64_t)`: `h = eco_hash_i64/f64/char(v)` (ValueHash.cpp:721-740, equal to the boxed
   value's hash); `obj = eco_alloc_with_roots(Tag_Hashed, sizeof(ElmHashed), nullptr, 0, 0)`;
   `hd->header.unboxed = K` (after `initHeaderForTag` zeroed it). The generic `Eco_Kernel_FNV_hashed` stores a heap
   `ElmInt`/`ElmFloat`/`ElmChar` argument raw with its tag's kind (the canonical form, sound by MONO_028), so a
   `Hashed Int` made through generic code reads correctly by static type. `Eco_Kernel_FNV_value` boxes a raw value
   (its `a` result ABI).
3. Compiler: `( "FNV", "hashed" )` in `selectsByArgument`; `kernelInstanceSymbol` arm `( "FNV", "hashed", [ v ] )
   -> suffixed (primitiveSuffix v)` (the Expr arm at 4196-4207 tries `generateHashedConstruct` first, which gives
   `Nothing` for a primitive, then `genericKernelCall` refines; `Hash.hashed = Eco.Kernel.FNV.hashed`,
   system-kernel-cpp/src/Hash.elm:38-40, stays non-suffix-selecting, so its value use is still rewritten by
   TypedKernelValues). `Hash.value` (Expr arm 4220-4240), with `hashIntrinsic` on: when the call's result type has a
   primitive suffix, `eco.hashed.value %h : !eco.value -> i64|f64|i32` (change the op's result to `Eco_AnyValue`;
   its lowering, EcoToLLVMArith.cpp:1247, loads the raw word at byte 16 for a primitive result; a view never holds
   a primitive, HEAP_091); when the result type is `MVar _ CEcoValue`, call `Eco_Kernel_FNV_value` through
   `genericKernelCall`; otherwise the boxed op as today.
4. Collectors: the `Tag_Hashed` arm traces `value` only when `(hd->header.unboxed & 3) == 0`, at
   NurseryChildWalk.hpp:122, HeapChildWalk.hpp:150-151, **NurseryParallel.cpp:599-600 (`NP.scanEntryP`, TLA model
   M3)**, NurserySpace.cpp:1767-1768, OldGenSpace.cpp:3323-3324 (mark) and :6772-6773 (compaction fix-up). The
   validators at NurserySpace.cpp:787-792 and :971-972 guard `checkChild` and accept `(header.unboxed & ~3u) ==
   0`. The tag classifications (NurseryChildWalk.hpp:143, NurseryParallel.cpp:55) stay.
5. Readers: `Utils.cpp:86` `unwrapHashedViews` returns each side's kind (otherwise a raw value is decoded as a
   pointer when two hashes collide); `Utils.cpp:661` compares with `eqUnboxableSlot(av, bv, ka, kb, ...)`;
   `RuntimeExports.cpp:3724` and `:4445` print raw by kind; `TypeGraph.cpp:326-334` sets `s.kind =
   hd->header.unboxed & 3`; the cursors follow.
6. Validate (G1): `ListKindCheck.hpp` `validateCanonicalKinds` aborts on a `Tag_Hashed` of kind 0 whose value is a
   heap Int, Float or Char, and on a `CTOR_DYNAMIC` Custom whose slot 1 has kind 0 and holds one.
7. TLA: `NP.scanEntryP`'s hash changes: an M3 AUDIT.md entry modelled on the 2026-11-25 one
   (M3-minor-forwarding/AUDIT.md:595: "one field is now traced only when its kind is 0; written once before
   publication; no new shared state"), then the manifest `--update`; check whether test/genmc/AUDIT.md needs a
   note, as it had on 2026-11-25.
8. Licence: FNVExports.cpp pins `Eco.FNV.hash`, `hashed` and `value` (three lines; the `hashed` TypeFaithful text,
   "B2: stored only in ... its value field", gains the raw-storage note); ValueHash.cpp (two) and Utils.cpp (every
   `Elm.Utils.*` and `Elm.List.sortBy`) for the reader edits.
9. **Settle first:** snapshot materialize of a `Hashed` value. The type graph peels the wrapper
   (TypeGraph.cpp:323-337) and no builder case for `EcoBuiltin::Hashed` was found: a pre-existing gap for host
   round trips of `Hashed Int`. Verify; fix or document before relying on it.

**Tests (step 6).**
- `test/platform/TaskBindingTest.cpp`: `makeBindingRaw` with PK_Int and PK_Float, a minor and a major GC between
  making the Task and running it; the body gets the exact bits; zero census boxes.
- `test/eco-kernel/src/MVarIntRoundTripTest.elm` (`-- BOXES: 0`): put, take and read of Int, Float and Char; a
  putter parked across a GC (allocation churn between the parked put and the take); a generic put read by an Int
  continuation. A unit MVar scanner test: put a raw Int, force `minorGC`/`majorGC`, take.
- `-- BOXES: 0` on eco-system copies of the Socket, Stream and WebSocket id tests, `ProcessSleepNoBoxTest`,
  `TimeEveryNoBoxTest`.
- Dynamic: `test/allocator/TypeGraphTest.cpp` and `test/embed/EcoValueTest.cpp` (a Dynamic holding a raw Int has
  kind 1 through the view and through `valueDynamic`); raw against boxed equality in a unit test;
  `test/eco-system/src/DynamicCodegenTest.elm` gains `-- CHECK-MLIR: @Eco_Kernel_Dynamic_from_typed_Int` (the
  existing `from_typed` CHECK still matches as a substring); the Dynamic round-trip, equality and inspection E2E
  tests gain raw cases and `-- BOXES: 0`.
- Hashed: `test/allocator/HashedValueTest.cpp`: `hashed_Int(5)` survives minor, parallel, region and tenure
  minors, a major and a compaction, bits intact and the hash equal to that of a boxed 5; `==` between a raw and a
  boxed wrapper; `Debug.toString` gives "5"; a forced collision between a raw wrapper and a view returns false
  without a crash. E2E `test/eco-system/src/HashedRawPrimitiveTest.elm` (`Hash.value (Hash.hashed 5) + 1`, a
  generic `f : Hashed a -> a` at `Hashed Int`, `==`; `-- CHECK-MLIR: @Eco_Kernel_FNV_hashed_Int`;
  `-- CHECK-MLIR: eco.hashed.value %{{.*}} : !eco.value -> i64`; `-- BOXES: 0`). `test/codegen/hashed_value_raw.mlir`
  (the typed op on a raw wrapper).

### Step 7. Remaining kernels with type-variable parameters or results (census-gated)

Run the corpus census (0.7) first; implement an item only where it finds boxes.

- **`JsArray.unsafeGet`**: the kernel is called only when the array's element type is a type variable (then the
  result is one too and the box is the callee's ABI) or unreadable (Intrinsics.elm:984-1003); a concrete
  `Array.get` is an inline `eco.span.load`. On census hits: `( "JsArray", "unsafeGet" )` in `selectsByResult`; the
  arm `( "JsArray", "unsafeGet", [ Mono.MInt, _ ] ) -> suffixed ("_Int" ++ primitiveSuffix key.resultType)`
  replacing KernelAbi.elm:338; `Facts.splitSymbol`'s `dropAbiSuffix` strips repeatedly (a FactsTest for
  `Elm_Kernel_JsArray_unsafeGet_Int_Int`); C++ `int64_t Elm_Kernel_JsArray_unsafeGet_Int_Int(int64_t i, HPtr a)`
  and the Float/Char ones, with `KERNEL_SYM`s and 16 JsArray licence lines.
- **JsArray and String folds** with a primitive accumulator reach the kernel only when the template path is
  refused (Array: element type a variable or stages mismatched, Expr.elm:8640-8660; String: a stage mismatch). On
  hits: select `( "JsArray" | "String", "foldl" | "foldr" )` by argument 1 and by result together (the same
  variable `b`); without the result half the variant's result ABI would disagree with its root's. Licence cost:
  JsArrayExports.cpp 16 lines, StringExports.cpp 29.
- **Generic `Basics.add`/`sub`/`mul`** (BasicsExports.cpp ~96-110): unreachable after monomorphization (`number`
  is a `CNumber` variable, closed to `MInt` by Prune, MONO_028). Keep it; the census confirms.
- **Other type-variable results the census finds in a primitive position** (D1: no join rule): result-selected
  variants as for `crash`; also Stream `read` (5.6).

**Tests.** `test/eco-mlir/src/KernelVariantReachTest.elm` pins the template forms (`eco.array.foldl ... result_kind
= 1`, `eco.span.load ... -> i64`), so a regression back to the kernel shows; per added variant, a KernelAbiTest case
and an E2E with `-- BOXES: 0`.

### Step 7b. The `Debug` kernels (D2), and two existing `Debug.todo` bugs

**Existing bugs found by the review (exposed as tests first, then fixed here).**
- **F4, a compile crash:** `Debug.todo` used at Int and at another type in one program fails with `Kernel
  signature mismatch for Elm_Kernel_Debug_todo: existing (eco.value -> i64) vs new (eco.value -> f64)`
  (`Context.insertKernelDecl`, Context.elm:946-981). A direct use already has the concrete ABI (its `meta.tipe`
  has no type variable), so two result types declare one symbol twice. The variants fix it: each result kind has
  its own symbol, and the root is always `(!eco.value) -> !eco.value`.
- **F6, a deferred crash:** `Debug.todo "fn" : Int -> Int` becomes an `eco.papCreate` of arity 2 over
  `Elm_Kernel_Debug_todo` declared `(!eco.value, i64) -> i64`, while the C++ function takes one parameter, and the
  crash waits until the closure is applied (Elm crashes when the expression is evaluated). Fix in
  `generateClosureApplication` / `generateFlattenedPartialApplication` (Expr.elm:2606-2620, 2518-2537): treat
  `Debug.todo` and `Crash.crash` with one argument as saturated, with result ABI `!eco.value` (the root).

**Errors to avoid.** `eco_dbg_print_typed` cannot print a raw word: it calls `print_typed_value`, which treats every
word as boxed (RuntimeExports.cpp:3819-3830, 4115-4140), and the lowering stores an `i32`/`f64` operand "as it is"
into an `i64` slot (EcoToLLVMErrorDebug.cpp:91-97), leaving the upper bytes undefined for an `i32`.
`print_typed_slot`/`print_wrapper` (RuntimeExports.cpp ~3838-3870) already print a raw word by kind.

**Implementation.**
1. `Debug.todo`: in `selectsByResult` (§3); arm `( "Debug", "todo", [ Mono.MString ] ) -> suffixed (primitiveSuffix
   key.resultType)`; C++ in `elm-kernel-cpp/src/core/DebugExports.cpp` and `KernelExports.h` (~:514): `int64_t
   Elm_Kernel_Debug_todo_Int(HPtr)`, `double ..._Float(HPtr)`, `uint32_t ..._Char(HPtr)`, forwarding to the same
   body; `KERNEL_SYM` x3 after RuntimeSymbols.cpp:1098. DebugExports.cpp has no licence pins. F6's fix as above.
2. `Debug.log` (Expr.elm:4139-4191): no `eco.box` when the value's type is `I64`/`F64`/`I32`; the second
   `_operand_types` entry becomes `TypeAttr valueType`; keep the box for `I1` (a constant, no allocation) and
   aggregates. Lowering (EcoToLLVMErrorDebug.cpp:80-112), per operand: kind 1/2/3 for an original type
   `i64`/`f64`/`i32` (Char), else 0; the value `i64` as it is, `f64` bitcast to `i64`, `i32` zero-extended, a
   pointer through `valueToI64`; the type-id word becomes `(kind << 30) | typeId`. Runtime (RuntimeExports.cpp
   :3819-3830; contract in RuntimeExports.h:779): `kind = type_ids[i] >> 30`, `id = type_ids[i] & 0x3FFFFFFF`;
   `isStringType` takes the masked id; `print_typed_slot(values[i], kind, id, 0)` when the kind is not 0, else
   `print_typed_value` (forward-declare `print_typed_slot`).
3. `Debug.toString` (Expr.elm:4258-4313): for an `I64`/`F64`/`I32` value call
   `Elm_Kernel_Debug_toString_typed_Int|_Float|_Char` with `[(valueVar, valueType), (typeIdVar, I64)] ->
   !eco.value`, no box. C++: `HPtr Elm_Kernel_Debug_toString_typed_Int(int64_t v, int64_t type_id)`,
   `..._Float(double, int64_t)`, `..._Char(uint64_t c_raw, int64_t)`, each calling `eco_value_to_string_typed_slot`
   (6e; with no type graph, `printPrimitive(bits, primKindOfSlotKind(kind))`); `KERNEL_SYM` x3 after
   RuntimeSymbols.cpp:1100. The new runtime function is called only from C++: no `EcoRuntime` declaration needed.
4. `KernelValueCanonicalTest`'s `CHECK-MLIR-NOT: function = @Elm_Kernel_Debug_todo` would also match `..._Int`:
   harmless while TypedKernelValues rewrites every `todo` value; `TypedDebugValuesTest` (`all - typed == 0`) still
   holds (`toString_typed_Int` contains `toString_typed`).

**Tests.**
- Before the fix: a compiler unit test (`runToMlir` and `runToMlirStage5`) compiling `Elm.Kernel.Debug.todo` at Int
  and at Float in one module (F4: fails today); an E2E `test/eco-elm/src/DebugTodoFunctionTest.elm` where
  `Debug.todo "fn" : Int -> Int` is bound and never applied and the program must crash at the binding (F6: fails
  today). Both pass after the fix.
- `test/codegen/dbg_typed_raw_primitives.mlir` (the format of type_table_wrapper_nullable_print.mlir, `// RUN: %ecoc
  %s -emit=jit 2>&1 | %FileCheck %s`): a type table with Int, Float, Char, String and a Wrapper over Int;
  `"eco.dbg"(%lbl, %i) {arg_type_ids = array<i64: 3, 0>} : (!eco.value, i64) -> ()` with `// CHECK: n: 42`, and the
  same for `f64` (`2.5`), `i32` (`'x'`) and the wrapper (`Q 7`).
- E2E `test/eco-mlir/src/DebugRawPrimitiveTest.elm`: `Debug.log` and `Debug.toString` of Int, Float, Char and an
  erased wrapper; `Debug.todo` at Int, Float and String in untaken branches; a `myTodo : String -> a` helper;
  `-- CHECK: n: 42`, `-- CHECK: c: 'x'`; `-- CHECK-MLIR: eco.dbg %{{[0-9]+}}, %arg0 : !eco.value, i64`;
  `-- CHECK-MLIR: @Elm_Kernel_Debug_toString_typed_Int`; `-- CHECK-MLIR: <{callee = @Elm_Kernel_Debug_todo_Float}>
  : (!eco.value) -> f64`; `-- BOXES: 0`.

### Step 8. Host-facing results

**Errors to avoid.** A snapshot builder's finish already does not box (`builderFinish` uses `finishSlot`,
EcoBuilder.cpp:341-347); only `finishDirect` (EcoBuilder.cpp:353-363) boxes, through `BasicBuilder::finish`
(DynamicBuilder.cpp:993). The port send of a direct build is not slot-capable: `PendingSend::heap` is a bare
encoded word (PortRuntime.cpp:750-753), evacuated unconditionally by the port scanner (PORT_004).

**Implementation.**
1. `runtime/src/embed/EcoBuilder.cpp`: `int finishDirectSlot(eco_builder*, tg::Slot* out)`, calling
   `bb.finishSlot(out)` on the `DirectStore` builder.
2. `PortRuntime`: `PendingSend` gains `uint8_t heapKind = 0`; `sendDirect` uses `finishDirectSlot` and sets
   `item.heap = slot.bits`, `item.heapKind = slot.kind` (the emit path keeps kind 0, Bytes); the port scanner
   evacuates a Heap item only when `heapKind == 0` (and its generation matches); the drain's Heap case builds
   `pay = {item.heap, item.heapKind}` for step 5's tagger call; `takeQueuedHeapForTest` asserts kind 0 or boxes;
   `testCollectAtDrain_` (PortRuntime.cpp:510-535) compares `item.heap` only for kind 0.
3. The boxes that stay, documented in `eco_embed.h` and PORT_008/PORT_010: `finish(HPointer*)`, and
   `putValueSlot` of a raw number into a boxed place (DynamicBuilder.cpp:437, probably JSON-typed).

**Tests.** `test/platform/PortDirectTest.cpp`: a direct builder of an Int incoming port sends 42; the queued item
has `heapKind == 1`; zero census boxes; a collection between the send and the drain leaves the raw word as it was.
`test/embed/EcoBuilderTest.cpp`: `finishDirectSlot` on primitive roots; `finish` still boxes for its HPointer
contract.

### Step 9. Invariants, docs, measurement

**New row** `REP_BOX_001;CrossPhase;Boxing;tested;`, after REP_CLOSURE_003 (CSV l.31):
> A PRIMITIVE IS BOXED ONLY WHERE THE CALLEE'S OWN ABI DEMANDS IT (plans/primitive-boxing-elimination.md). An Int,
> Float or Char becomes an ElmInt/ElmFloat/ElmChar only (1) at a call or application whose callee's slot is boxed:
> a kernel type-variable parameter or result at a use with no typed variant (variants chosen in code generation
> from the call's argument and result types: KernelAbi.callInstanceArgTypes, callInstanceResultType), a closure
> slot of kind 0 (REP_CLOSURE_003), or an erased type variable (MONO_029); (2) a documented boxed host-API
> result. No kernel, runtime routine or generated code boxes a primitive to carry it through itself; runtime
> closure calls pass each argument and take the result in its own kind; runtime state that may hold a primitive
> (model, MVar contents, binding and timer captures, port payloads and command slots, Dynamic payloads, Hashed
> wrapper values) is a word plus a kind, rooted by kind. The boxes that remain: <list from §10>. Checked by the
> box census (ECO_BOX_CENSUS_OUT; every boxing helper and eco_init_*_at) and `-- BOXES: n`. <baseline> → <final>.

Sources: `RuntimeExports.cpp (eco_box_census_note)|test/CheckPatterns.hpp|test/ElmE2ETestBase.hpp|
scripts/box-census.py|KernelAbi.elm|REP_ABI_001|REP_CLOSURE_002|HEAP_045|HEAP_046|HEAP_089|HEAP_092|PORT_002`.

**Rows amended** (each row's semicolon count unchanged):
- **REP_ABI_001**: a kernel type variable used at Int, Float or Char calls the variant chosen from the call's
  argument or result types; the boxed root only where REP_BOX_001 lists it.
- **REP_CLOSURE_002**: conversion only where a slot's kind differs from the caller's, a raw value into a boxed slot
  being the callee's ABI; runtime and kernel callers (DirectCall, `eco_apply_closure_eval` with a layout,
  `callClosureK`) pass and receive values in their own kinds; result boxing only for callers whose contract is an
  HPointer.
- **PORT_002**: `leaf_Int`/`_Float`/`_Char`; slots through `gatherEffects`, `listFromEncoded`, `gatherList`,
  `deliverOutgoing`, `callHostWithBoundary` and the pre-subscriber buffer; no re-boxing.
- **PORT_004**: the Heap `PendingSend` kind and its scanning; the model is no longer a value root.
- **PORT_008**: the drain does not box a raw payload; the documented boxed results (step 8).
- **HEAP_045**: rewritten as "THE MODEL IS A SLOT AT THE PLATFORM BOUNDARY" (read with its kind, never `.p`;
  rooted only when kind 0, HEAP_035; passed to update and subscriptions by kind); "boxing here is the contract"
  deleted; the fixtures paragraph kept.
- **HEAP_046**: "Primitives cross the kernel ABI boxed ... kernel-INTERNAL structures legitimately keep payloads
  boxed" becomes: boxed only through a type variable with no variant; kernel-internal state (MVar table, binding
  and timer captures, HEAP_092, HEAP_089, HEAP_045) holds primitives raw with their kind; G1 extended to Hashed and
  Dynamic.
- **HEAP_089**: "(tag Tag_Hashed, unboxed 0, size 0)" → "header.unboxed bits 1:0 = the value's kind"; "value is
  always boxed and is the only field a collector traces" → "traced only when its kind is 0"; the generic `hashed`
  stores a primitive raw; `FNV.value` boxes at its ABI; the validators check `unboxed <= 3`.
- **HEAP_092**: "slot 1 the payload, boxed (kind 0) ... (never raw)" → "slot 1 the payload with its own kind: a
  raw Int, Float or Char (1-3), or a boxed word that is never a boxed Int, Float or Char".
- **KERNEL_TASK_IO_002**: "root the captured payload when its kind is 0" (raw bindings).
- **CGEN_100**: `Dynamic.from` of a primitive calls `Eco_Kernel_Dynamic_from_typed_Int`/`_Float`/`_Char`.
- **MONO_034**: the wording on `Debug.todo` (TypedKernelValues rewrites `todo` values; TypedDebugValues does not).

**Docs.**
- `design_docs/theory/value-representation.md`: the intro (l.3), the "Erased `a`" row and l.27, §"Slot kinds and
  the header" (l.74, l.77), §"Where a value changes form" (row l.130; l.139 rewritten, already false today),
  §"Examples" (l.155-171), §"References".
- `design_docs/theory/closures-and-calls.md`: §"Applying a closure at run time" (l.96-118: result boxing, shims,
  `eco_apply_closure`), §"What the design relies on" (l.127).
- `design_docs/theory/kernels/kernels.md` §"Numbers cross unboxed"; `kernels/elm-kernel.md` §"Typed siblings";
  `runtime/value-hash.md:174` (the `ElmHashed` layout); `runtime/scheduler-and-services.md` (~l.53-64: the mailbox
  and bindings).
- `design_docs/theory/verification/program-tests.md` l.39-47 (the directive classes; its l.163, "runners have no
  expected-failure mode", is already stale); `test/CheckPatterns.hpp`'s directive block; `docs/options.md` (step 0).
- `compiler/src/Compiler/GenerateMlir/KernelAbi.elm`'s module docs; `eco_embed.h` (step 8).

## 7. How each step is checked

Per step (no validate-build run inside a step; the validate build runs once, at the end):
1. Build only what changed: `cmake --build build --target eco-boot-native test` for runtime or kernels;
   `ninja compiler/build-kernel/bin/eco-compiler.mlir` and `cmake --build build --target elm-tests` for compiler
   Elm (steps 2, 3, 4, 6, 7, 7b).
2. Targeted tests, once each, output redirected to a file: `build/test/test --filter <Suite> > file 2>&1`, and for
   E2E tests `build/test/test --filter <Test>` after rebuilding (`TEST_FILTER=<Test> cmake --build build --target
   full` is **Gate A**, not a filter), `TEST_FILTER=<Test> cmake --build build --target run-aot-e2e` for AOT.
3. `sh test/scripts/check-tla-manifest.sh /work`; `check-kernel-c-symbols.sh` for new variants;
   `check-kernel-license-manifest.sh /work` for pinned kernels; `check-eco-kernel-guard.sh` for eco-kernel
   exports; the other static checks the `full` target runs first (`check-large-body-access.sh` and the rest).
4. `scripts/box-census-selfbuild.sh step<N>` (Stage 5 MLIR, cold project): one row in §8.

End of plan, each on the user's explicit go:
- the full gate: wipe (incl. `examples/*/eco-stuff`), full, elm-tests, bootstrap, aot, js, overrides, stress; scan
  every log for failures (the `run-js-e2e` target exits 0 with a failed test);
- the validate gate: `build-validate` reconfigure, build, `check`, `stress` (no `[heap-validate]` line but the
  validators' own negative controls; no validator self-compile);
- the measurements, once: the corpus census; the benchmarks and the self-build wall time against step 0's
  baseline; the self-build census on Stage 7a MLIR.

## 8. Results

| Date | Step | MLIR | Cache | Int | Float | Char | Top producers | BOXES tests |
|---|---|---|---|---|---|---|---|---|
| 2026-12-08 | baseline | Stage 5 | warm | 76,455 | 0 | 0 | sortBy 44,739; crash joins 30,698; `newMVar` 1,017 | - |
| 2026-12-08 | baseline | Stage 5 | warm | 76,568 | 0 | 0 | | - |
| 2026-12-08 | baseline | Stage 5 | cold | 76,746 | 0 | 0 | `newMVar` 1,305; `eco_init_*_at` 0 (uprobe) | - |
| 2026-12-08 | step 0 | Stage 5 | cold | 76,568 | 0 | 0 | sortBy 44,739; crash joins 29,675 + 1,023; `newMVar` 1,130 | - |
| 2026-12-08 | step 0 | Stage 7a | cold | 76,172 | 0 | 0 | sortBy 44,739; crash joins 29,675 + 1,023; `MVar.put_Int` 734 | - |
| 2026-12-08 | step 0 | corpus (3,378 tests) | - | 200,023 | 1,040 | 110,491 | §5 step 0.8 | 2 (1 XFAIL) |
| 2026-12-08 | steps 1-3 | Stage 5 | cold | 3 | 0 | 0 | `Stream.read` 2, `exitWithCode` 1 (binding captures, step 6c) | 7 |
| 2026-12-08 | final | Stage 5 | cold | 0 | 0 | 0 | none | 16 |
| 2026-12-08 | final | Stage 7a | cold | 0 | 0 | 0 | none | 16 |
| 2026-12-08 | final | corpus (3,403 tests, all pass) | - | 42 | 2 | 0 | `VirtualDom.lazy`-`lazy8` 38 (HtmlLazyTest 36, Dom tests 2); boxed closure slots given a Task's raw payload (`spliceArgsForSaturatedCall`) 6 | 16 |

## 9. Decisions

- **D1. Decided (user, 2026-12-08):** unboxed `crash`: `crash_Int`/`_Float`/`_Char` chosen by the call's result
  type (step 2), and the same for every other kernel whose type-variable result is used in a primitive position
  (`Debug.todo`, 7b; `Dynamic.unsafeValue`, 6e; others in step 7). **And (user, 2026-12-08): `if` aligned with
  `case`** for Int, Float and Char results (step 2b): `generateIf` declares the Elm type's ABI type instead of the
  then branch's SSA type, so any type-variable result in a then branch is unboxed rather than the else branch
  boxed. No join rule beyond that (Bool and aggregate `if`s keep their then-branch type).
- **D2. Decided (user, 2026-12-08):** the `Debug` kernels may stay boxed only where that causes no box elsewhere;
  unbox wherever possible (step 7b).
- **D3. Decided (user, 2026-12-08):** both `Dynamic` and `Hash.Hashed` in this plan (6e, 6f).
- **D4. Decided (user, 2026-12-08):** keep the box census (step 0).
- **D5. Open:** the census requires `ECO_INLINE_ALLOC=0`, so a `-- BOXES` test does not run with inline allocation;
  an alternative is a flag that sends only boxes to the runtime and keeps every other allocation inline.
  Recommended: keep `ECO_INLINE_ALLOC=0` (the census counts boxes, not allocation speed).

## 10. Survey: every boxing site (2026-12-08, reviewed)

**Compiler** (`compiler/src/Compiler/GenerateMlir/`; every `eco.box` goes through `Expr.boxToEcoValue`,
~1319-1349):
- kernel calls whose parameter or result is a type variable (`boxToMatchSignatureTyped`, Expr.elm ~4063): ports
  (`Platform.leaf`, step 4), `Hash.hashed` (6f), the subst-only erased-wrapper case (3), `crash`/`todo` joins (2,
  2b, 7b), others (7);
- `if` joins: `generateIf` declares the then branch's SSA type (step 2b);
- `Debug.log`/`Debug.toString` (~4164, ~4283) and `Dynamic.from` (~7904): steps 7b and 6e;
- calls and partial applications through a known callee with a boxed parameter (`boxArgsToEvaluatorParams`): never
  seen by the census; the callee's ABI;
- the erased-wrapper root path (`Intrinsics.boxFromType` from `Patterns.generateMonoRootOnHeap`, MONO_031): not
  seen; the corpus census confirms;
- list, record, tuple and constructor literals, returns, tail calls: only on a type disagreement (the layouts store
  primitives unboxed, MONO_006/MONO_013/CGEN_026); Nullable and Tagged representations never box a primitive
  (HEAP_085, HEAP_086);
- the C++ passes: `BoxOpLowering` lowers the above (inline or through `eco_alloc_*`), grouped boxes through
  `eco_init_*_at`; `getOrCreateWrapper` boxes a primitive result for a boxed `result_kind` (defensive, not seen);
  the span templates box only Bools (no allocation).

**Runtime and kernels:**
- `List.sortBy`/`sortWith` (step 1; `listToVectorU64` dead, deleted);
- the callee's-ABI boxes that stay: `kernelListMapN`'s prebox, `directElementArg`, the JsArray fold element,
  `DirectCall::box` for a kind-0 slot;
- type-variable kernel results: the JsArray fold result and `unsafeGet` (7), `Dynamic.unsafeValue` (6e),
  `FNV.value` (6f), Stream `read` (5.6, 7);
- the closure-call path in RuntimeExports.cpp: the conversion functions themselves stay; their callers change (5);
- the Platform model (6a), flags and the port drain (5), the mailbox (5, census-gated), `gatherList` (4);
- MVar (6b), Task bindings (6c), Time (6d), `Process.sleep` (6c), Dynamic (6e), Hashed (6f);
- the generic `Basics` arithmetic: unreachable (7);
- the embedding builders: `finishDirect`, `putValueSlot` into a boxed place (8).

## 11. Risks

- **Rooting by kind.** Every place that changes from a boxed word to a slot must root by kind: a raw Int read as a
  pointer by a scanner is heap corruption. The places: the effect scratch, the model, the MVar table, Heap
  `PendingSend`s, the Hashed and Dynamic arms, and `StackRootGuard`s (never on a raw slot). The unit tests that
  force collections between making and using a slot, and the validate build's G1 and collector checks at the end,
  are the safety net.
- **Licence pins** (`compiler/src/Compiler/Monomorphize/Solver/kernel-license-files.csv` is the authority). Pinned
  and touched here: ListExports.cpp (1), CrashExports.cpp (2), PlatformExports.cpp (4), MVar.cpp and
  MVarExports.cpp (6b), ProcessExports.cpp (6c), FNVExports.cpp, ValueHash.cpp and Utils.cpp (6f),
  Scheduler.cpp (5, only if the mailbox is done), JsArrayExports.cpp and StringExports.cpp (7, only on census
  hits). Not pinned: PlatformRuntime.cpp, PortRuntime.cpp, TimeEffectManager.cpp, TaskBinding.hpp,
  DirectCall.hpp, DynamicHeap.hpp, RuntimeExports.cpp, DebugExports.cpp, DynamicExports.cpp and the eco/system
  kernels other than FNV.
- **TLA canary**: it covers `runtime/src/allocator` only. It fires for step 0 (`F.atexit`, M6) and step 6f
  (`NP.scanEntryP`, M3); the censuses stay unchanged as long as no atomic or lock is added.
- **Both monomorphizers**: untouched by §3's mechanism; step 3's unit test checks both engines.
- **The `Hashed` snapshot gap** (6f.9) may need its own fix before host round trips of `Hashed Int` work.
- **Join boxes left after D1 and step 2b**: an `if` is covered whatever its then branch returns; a type-variable
  kernel result used elsewhere in a primitive position (not as an if or case branch) that no step gives variants
  still costs an unbox, and a box only if a primitive is passed into it; the census and the `-- BOXES` tests find
  any that remain.
- **The census through JIT frames**: `backtrace` through JIT code depends on the JIT registering EH frames; if it
  misbehaves, count only (no stacks) in JIT children.

## 12. Implementation record (2026-12-08)

All steps implemented in one pass (snapshots `pbe-start`, `pbe-step0-1`, `pbe-steps0-8-code` in
`snapshots/lss-loop/`). Where the work departed from the text above:

- **Step 0.7:** the benchmark suite and self-build wall-time baseline were not taken (the tree already
  held step 1 when the baselines ran); measure against the recorded benchmark baseline, or against the
  `pbe-start` snapshot, when the end-of-plan measurements are run. The corpus census found the new
  producers in 0.8 and the `lowerAllocGroups` defect, both handled.
- **Step 2b:** `IfResultTypeTest` pins the no-box outcome but does not isolate 2b: it passes with 2b's rule
  disabled, because a direct `Debug.todo` is already declared with its concrete result. No kernel reachable
  in the compiler's test environment keeps a boxed type-variable result at an Int call; 2b is a safety net,
  measured by the census.
- **Step 3:** the pipeline test uses `Elm.Kernel.JsArray.singleton` reached through a polymorphic helper
  (`mapS f x`), since the test environment has no `Task` and `List.cons` is an intrinsic. Negative control
  done: with the refinement disabled the substitution engine fails it and the solver passes, as §1 said.
- **Step 4:** the Char leaf takes `uint64_t` masked, as every `_Char` variant does. A primitive message
  (`Program flags model Int` with an `Int -> msg` tagger such as `identity`) is boxed for `deliverToApp`,
  whose contract is an HPointer: listed in REP_BOX_001.
- **Step 5:** `callClosureK` resolves the closure with `alloc::resolveOrNull`. The mailbox (5.7) was not
  changed: the census found no mailbox box.
- **Step 6c:** 21 eco/system bodies plus `dialStage2Body` and `Process.sleep` converted (the list in 6c had
  `Stream.read`, `readChunk`, `closeWritable`, `compressor`, `decompressor`, the Socket, Udp, Tls,
  WebSocket, Terminal, System, HttpServer and ChildProcess sites).
- **Step 6f.9:** settled: `Hash.Hashed` is in `Visibility.opaqueTypes`, so PortTypes refuses it as a port
  or flags type; a host meets one only inside a Dynamic, read through the type graph (TypeGraph.cpp gives a
  raw value its kind) and copied object by object by snapshot retain/materialize (kind-aware
  `visitHeapChildren`). No builder case is needed.
- **Step 7:** `JsArray.unsafeGet`, the JsArray and String folds and the generic `Basics` arithmetic: no
  census hit, not changed. Done on census hits: `Json.addEntry` (`_Int`/`_Float`/`_Char`, the encoder
  applied with a kind layout) and Stream (`write`/`enqueue`/`custom` variants; `readQ`, `writeQ` and the
  custom state as `QVal` slots; `read` succeeds raw; `streamMapForSink` and the custom step through
  `callClosureK`). Listed instead: `VirtualDom.lazy`-`lazy8`.
- **Step 7b:** F4's compiler unit test is not expressible: the test environment types a raw
  `Elm.Kernel.Debug.todo` reference from its first use, so a second use at Float is typed `String -> Int`.
  `DebugRawPrimitiveTest` (E2E) uses `Debug.todo` at Int and at Float in one program and pins both symbols.
  F6: `DebugTodoFunctionTest` in eco-divergence (`Debug.todo` messages differ from Elm's).
- **Step 8:** also `decodeAutoTape` (Json.Auto) finishes its builder as a slot.
- **KERN_006** (`compiler/tests/TestLogic/Generate/CodeGen/KernelDeclAbiPolicy.elm`): a `_Int` suffix is
  satisfied by an `i64` result as well as a parameter (result-selected variants).
- **E2E caches:** the per-test `eco-stuff` and the `~/.eco` package artifacts are not invalidated by a
  compiler change (memory `e2e-per-test-builddir-cache-stale`); a full JIT run on stale MLIR ran the old
  compiler's code against the new runtime (7 Hashed tests crashed: old code read a raw wrapper value as a
  pointer). Wiped and rerun.
- **Stage 7a defect found by the final census, fixed:** the self-build under the solver engine typed the node
  of an over-applied `crash` (`System.Crash.crash "Analysis" "convertCanTypeNameToMVarId" msg`, the kernel
  applied to one String and its closure result to two more) with the whole expression's type, Int (`MVarId`
  erased); step 2's result selection then called `crash_Int` and `eco.papExtend` got an `i64` callee, which
  the verifier rejects (`ecoc` on the Stage 7a MLIR). Not reproducible in a small program (same module, other
  module, erased wrapper, `--optimize`: all type the node as a function). Fix: `Expr.generateCallee`, used by
  every application that applies arguments, generates a result-selected kernel call in callee position with a
  boxed result (the root): a callee is a closure. Test: `test/eco-kernel/src/CrashOverAppliedTest.elm` pins the
  shapes that do reproduce in a program (they pass, and pin the root symbol in callee position); the self-build
  is the reproduction.

**Gated 2026-12-08** together with plans/primitive-boxing-zero.md, whose §10 records the full gate, the
ECO_HEAP_VALIDATE gate and the benchmarks. The gate found one leftover of this plan's step 6b: the eco-system-core
unit tests' `streamRead` helpers still passed a boxed stream id to `streamReadBody`, which takes it raw (fixed).
