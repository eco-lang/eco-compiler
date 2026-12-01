---
status: partial
updated: 2026-11-30
remaining: "full gate and bootstrap GREEN; AOT, JS-override, stress and heap-validate gates not run (stopped by the user); JS kv-churn +12 % accepted for now"
---

# Retire eco/system's `JsArray2`; call elm/core's `JsArray` kernel directly

## 1. Why

`JsArray2` (`system-kernel-cpp/src/JsArray2.elm`, `src/Eco/Kernel/JsArray2.js`,
`src/eco-system/JsArray2/JsArray2Exports.cpp`) is elm/core's `JsArray` plus two operations SeqDict
and `Kv` need, `unsafeInsert` and `removeIndex`. It is the same heap object (`Tag_Array`, an
`ElmArray`) and the same JavaScript array, and 14 of its 16 C++ exports forward to an
`Elm_Kernel_JsArray_*` export. Keeping it costs a second copy of every `JsArray` path:

- **The compiler passes `JsArray2` kernels boxed.** It picks typed variants (`_Int`, `_Float`,
  `_Char`) only for `Elm.Kernel.JsArray`, so `JsArray2Exports.cpp` hand-writes the forwarding and
  its own `unsafeSet`.
- **Parallel tables.** `Compiler.IR.Kernel.Intrinsics` has `jsArray2Intrinsic`, and
  `Compiler.IR.Kernel.Visibility` has a separate `JsArray2` kernel entry and owned type.
  `design_docs/elm_kernel_functions.csv` has 16 rows, and there is a CMake module and a JS kernel.
- **Every `JsArray` improvement must be done twice.** The `DirectCall` plan
  (plans/direct-call-more-kernels.md, candidate H) is the latest example.

Its users are internal: `JsArray2` is not an exposed module of eco/system. `SeqDict.elm`, `Kv.elm`
and `SeqDictTrie.elm` import it, and the `SeqDictTrie` kernels (C++ and JS) receive one as an array.

## 2. Can eco/system call the `Elm.Kernel.JsArray` kernel? (surveyed 2026-11-30)

Yes in eco's own compiler, as far as the code shows. Not yet in the Stage 1 stock-Elm build. W0
confirms both.

- **Resolving the import.** eco/system is always compiled as a package, from `~/.eco` or with
  `--local-package`; no `elm.json` in the repo lists `system-kernel-cpp/src` as a source directory.
  The package crawl in `Builder/Deps/Details.elm:2096` accepts a kernel import in a kernel package
  (author `eco` is a kernel author, `Compiler.Elm.Package.isKernel`). When the package has no
  `.js` file for it, the crawl records it as `SKernelForeign` (`:2195`), the elm/core kernel.
  This is the same rule as stock Elm's crawler.
  - The local-project path (`Builder/Build.elm:970`, `checkKernelExistsInDirs`) would reject the
    import. It applies only when eco/system is the root project, which nothing does.
- **Compiler tables.** The kernel tables key `JsArray` by its home (and author `Elm`), not by the
  calling package. So calls from eco/system get the same typing and typed ABI variants as calls
  from elm/core's `Array`: `KernelSetFacts` `("Elm","JsArray",_)`, `KernelAbi` `("JsArray",_,_)`
  and `Intrinsics` `"JsArray"`. That is strictly better than today's all-boxed `JsArray2` ABI.
- **Native linking.** `EcoSystem_JsArray2` already links `ElmKernel_JsArray`, and every native
  program links elm-kernel-cpp, so the `Elm_Kernel_JsArray_*` symbols are there.
- **JS backend.** A foreign `Elm.Kernel.JsArray` reference emits `_JsArray_*` and pulls in
  elm/core's `JsArray.js` chunk, as for `Array`. W0 checks that `GraphAssembly.addOptKernel` finds
  it from another package.
- **Stage 1 (stock `elm make`) does not support it today.**
  - `system-kernel-cpp/scripts/stock-elm-rewrite.js` stubs only `import Eco.Kernel.*`. Stock Elm
    rejects `import Elm.Kernel.*` outside `elm/*`, so the generated copy of the module would not
    compile.
  - `link-stock-elm-kernels.js` already resolves `_Home_name` to the elm/core kernel for an
    `Elm.Kernel.Home` import inside a kernel file. The gap is only in the Elm-side rewrite.
  - The compiler reaches `Kv` and `SeqDict` (plans/stage1-direct-kernel-linking.md), so this path
    is live.

## 3. The two missing operations

elm/core's `JsArray` has no `unsafeInsert` or `removeIndex`. W0 measured three ways to provide them:

- **A. Write them in Elm**, from `slice`, `push` and `appendN`. Rejected: each insert builds 4
  arrays and each remove 3, instead of 1. That lost up to 43 % natively (§6).
- **B. Keep them native in a two-function eco kernel** (`Eco.Kernel.ArrayEdit`). It keeps the speed,
  but leaves a second array kernel behind.
- **C. Add them to elm/core's `JsArray` kernel.** **Chosen (2026-11-30).**
  - **Native:** `Elm_Kernel_JsArray_unsafeInsert` and `Elm_Kernel_JsArray_removeIndex` join
    `elm-kernel-cpp/src/core/JsArrayExports.cpp`. The code moves from `JsArray2Exports.cpp`, with
    its `copyArray`.
  - **JS:** a kernel override, `compiler/kernel-overrides/JsArrayEdit.js` (`requires
    Elm.Kernel.JsArray`, `package elm/core 1.0.5`), defines `_JsArray_unsafeInsert` and
    `_JsArray_removeIndex`. `BytesForPorts.js` sets the precedent: it adds `_Json_decodeBytes`,
    which elm/json does not define.
  - **eco/system:** all 16 functions become `Elm.Kernel.JsArray.<fn>`, and no eco array kernel
    remains.

  The operations stay single primitives (one call, one allocation), so option A's losses do not
  arise. elm/core's kernel gains two names that only eco/system uses. User code cannot reach them,
  because only kernel packages may import `Elm.Kernel.*`.

## 4. Work packages

| WP | Content |
|---|---|
| W0 | **Spike, scratch copies only.** Done (§6): §2's claims, the Stage 1 gap and fix, option A, then option C end to end. |
| W1 | **Stage 1 support for `Elm.Kernel.*` in eco packages.** Land the W0 prototype (`w1-prototype.diff`, plus the override-aware link check):<br>• `stock-elm-rewrite.js` stubs `(Eco\|Elm).Kernel.<Home>.<fn>` and drops both import forms.<br>• `make-stage1-kernels.js` records `"author": "Elm"` on those `kernels.json` entries.<br>• `link-stock-elm-kernels.js` replaces such a stub with `var <global> = _<Home>_<fn>;` and links no kernel file for it. It fails clearly when the name is defined neither by the stock output's kernel code nor by a kernel override; overrides are applied after linking, so it must consult them.<br>Add cases to `compiler/tests/Stage1/LinkedKernelsTest.elm` and to the scripts' own tests. |
| W2 | **The two kernel functions in elm/core's kernel.**<br>• Native: `Elm_Kernel_JsArray_unsafeInsert(int64_t, HPtr, HPtr)` and `Elm_Kernel_JsArray_removeIndex(int64_t, HPtr)` in `JsArrayExports.cpp`, declared in `KernelExports.h`. Their ABI is what W0 found the compiler emits: Int raw, everything else boxed, as `JsArray2`'s today.<br>• Re-audit `JsArrayExports.cpp` (`kernel-license-audit.csv`, then `check-kernel-license-manifest.sh --update`).<br>• JS: the override `JsArrayEdit.js`, then regenerate `Compiler/GenerateJs/KernelOverride/Files.elm` with `gen-kernel-overrides.mjs`.<br>• Unit tests next to the existing `JsArray` export tests, covering index 0, middle and end, an empty array, and each element kind (HEAP_046: inserting into an empty array binds its kind). |
| W3 | **Replace the module.**<br>• Rename `JsArray2.elm` to `JsArray.elm`, still not exposed; elm/core's module is `Elm.JsArray`, so the name is free. Its type is `type JsArray a = JsArray a`, and all 16 functions are `Elm.Kernel.JsArray.<fn>`.<br>• Update `SeqDict.elm`, `Kv.elm` and `SeqDictTrie.elm` (imports and type names), and the comments of the `SeqDictTrie` kernels.<br>• Profile JS `kv-churn` (`node --cpu-prof`) for the +16 % that `sysK` showed (§6), and record whether option C changes it. |
| W4 | **Delete JsArray2.**<br>• Remove `src/Eco/Kernel/JsArray2.js` and `src/eco-system/JsArray2/`.<br>• Remove its `eco_system_module` and `foreach` entry in `system-kernel-cpp/CMakeLists.txt`, and `JsArray2` from the module list at `runtime/src/codegen/CMakeLists.txt:932`. |
| W5 | **Compiler tables.**<br>• `Intrinsics.elm`: remove `jsArray2Intrinsic` and the `"JsArray2"` branches. `arrayElementType` keeps `"JsArray"`, which now also matches eco/system's type.<br>• `Visibility.elm` (**required, not tidy-up**: without it option C is up to 39 % slower natively, §6): drop the `JsArray2` kernel entry. Add `unsafeInsert` and `removeIndex` to `JsArray`'s entry, and `("eco/system:JsArray", "JsArray")` to its `Inspects` list and to `kernelOwned`. Drop `("eco/system:JsArray2", "JsArray2")`.<br>• `KernelSetFacts`: add `TypeFaithful { scope = Transports }` rows for `("Elm", "JsArray", "unsafeInsert")` and `("Elm", "JsArray", "removeIndex")`, with one audit line each in `compiler/src/Compiler/Monomorphize/Solver/kernel-license-audit.csv`. Both keep nothing between calls and create no function values. Without the rows their calls are fully poisoned (every function-capable position ⊤), which is no worse than `JsArray2` today but loses the precision the other 14 `JsArray` licences give eco/system.<br>• Replace `IntrinsicsJsArray2Test.elm` with the equivalent cases for a `JsArray` call from eco/system. |
| W6 | **Docs.**<br>• `design_docs/elm_kernel_functions.csv`: drop the 16 `JsArray2` rows and add the two `JsArray` rows.<br>• `design_docs/invariants.csv` KERN_009: the node type is now `JsArray (Slot k v)`.<br>• `system-kernel-cpp/README.md` lines 51–52 and 120: keep the licence attribution for the derived code.<br>• Regenerate eco/system's `docs.json`.<br>• Drop candidate H from plans/direct-call-more-kernels.md.<br>• Update plans that cite `JsArray2` only where they describe current state. |

W5's `Visibility` entries must land in the same commit as W3. W1 and W2 are independent, and both
must land before W3, because Stage 1 builds the compiler with `Kv`. W3–W6 form one commit, so that
every commit builds and none is slower.

**A hazard W0 found.** eco's compiler accepts an Elm reference to any name in a foreign kernel and
emits `_JsArray_<name>` or `Elm_Kernel_JsArray_<name>` without checking that it exists. A misspelt
kernel name therefore compiles, and fails only at link time (native) or at run time (JS). For this
plan, W2's tests and the native link catch it. A compile-time check is a possible follow-up, not
part of this plan.

## 5. Tests and gates

- Existing coverage of the users: the eco-system tests for `SeqDict`, `SeqSet` and `Kv`,
  `Stage1/LinkedKernelsTest`, the `seqdict-*`, `seqset-*`, `kv-*` and `hashed*` benchmarks (their
  self-checks), and the bootstrap (Stage 1 compiles the compiler, which uses `Kv`).
- Add a conformance test that inserts into and removes from a `SeqDict` and a `Kv` at slot 0, a
  middle slot and the last slot, and goes through a branch growing to 32 slots and shrinking back.
  Check it native against JS (`-- CHECK:` lines).
- W2's unit tests for the two new exports.
- `kernel-license-audit.csv` / `check-kernel-license-manifest.sh`: `JsArrayExports.cpp` changes in
  W2, so it is re-audited and re-pinned there.
- Full gate and bootstrap at the end (this is a plan end); heap-validate once at the end.

## 6. Results

### W0 (2026-11-30)

The spike ran on scratch copies of eco/system, each with its own `ECO_HOME`, so the live tree and
caches were not touched. There were three variants:

- `sys0`: unchanged.
- `sysK`: every forwarding `JsArray2` function, 14 of 16, defined as `Elm.Kernel.JsArray.<fn>`,
  with `import Elm.Kernel.JsArray`. `unsafeInsert` and `removeIndex` stay on `Eco.Kernel.JsArray2`.
- `sysA`: §3's option A, `unsafeInsert`/`removeIndex` written in Elm.

**§2's claims, checked against the code:**

- **eco's compiler resolves the import:** yes, for native and JS, with no compiler change.
  - Native: the eco/system functions call `Elm_Kernel_JsArray_*`, including typed variants
    (`map_Int`, `initialize_Int_Float`, …); `unsafeGet`/`unsafeSet`/`length`/`push` become array
    intrinsics. Only `Eco_Kernel_JsArray2_unsafeInsert`/`removeIndex` remain.
  - JS: `$eco$system$JsArray2$push = _JsArray_push` and so on.
- **The same programs pass:** all 34 `seqdict-*`/`seqset-*`/`kv-*`/`hashed*` workloads pass their
  checks on both backends.
- **Stage 1 fails as predicted.** `make-stage1-kernels.js` leaves `import Elm.Kernel.JsArray` in the
  generated `JsArray2.elm`, and stock `elm make` stops with "MODULE NOT FOUND …
  `Elm.Kernel.JsArray`".
- **W1 works, prototyped in the scratch copies of the three scripts (84 diff lines).**
  - `stock-elm-rewrite.js` matches `(Eco|Elm).Kernel.<Home>.<fn>` and drops both import forms.
  - `make-stage1-kernels.js` adds `"author": "Elm"` to those kernels.json entries (lifted stubs are
    named `ecoKernelStubElm<Home><Fn>`).
  - `link-stock-elm-kernels.js` replaces such a stub with `var <global> = _<Home>_<fn>;`. It does
    not link a kernel file for it, and checks the name against the stock output's own kernel text.
  - With this, stock `elm make` builds the compiler, post-processing passes, and no stub is left.
  - The resulting Stage 1 compiles `examples/benchmarks` to MLIR **byte-identical** to the live
    Stage 1's, so the compiler's own `Kv`/`HashedDict` runs on elm/core's kernel.
  - All 14 elm/core `JsArray` kernels are present in the compiler's stock output; it reaches
    `Array`. A stock build that does not reach them gets the linker's existing "not defined" error.

**§3, option A against today** (one run each; median ms of 11; size as in `Bench.elm`). These are
the workloads beyond 5 %; the rest are within noise.

| Workload | native sys0 | sysA | Δ | JS sys0 | sysA | Δ |
|---|---|---|---|---|---|---|
| `kv-churn` | 68 | 97 | +43 % | 162 | 183 | +13 % |
| `seqdict-small` | 213 | 275 | +29 % | 388 | 437 | +13 % |
| `seqdict-churn` | 160 | 191 | +19 % | 345 | 369 | +7 % |
| `kv-custom` | 81 | 92 | +14 % | 261 | 263 | +1 % |
| `kv-string` | 67 | 76 | +13 % | 198 | 217 | +10 % |
| `seqdict-union-small` | 361 | 408 | +13 % | 973 | 996 | +2 % |
| `seqdict-int` | 99 | 111 | +12 % | 282 | 308 | +9 % |
| `kv-int` | 86 | 96 | +12 % | 212 | 231 | +9 % |
| `seqset-union-small` | 336 | 375 | +12 % | 891 | 948 | +6 % |

**Decision:** option A misses the 3 % rule on 15 of 34 native workloads, by up to 43 %, so
`unsafeInsert` and `removeIndex` stay native. This first chose option B; the W0 extension below
replaced it with option C.

**`sysK` against today** (the 14 shared functions on elm/core's kernel, as option C lands them).
Native: no change. Every workload is within ±5 % except `seqdict-update` (+16 %) and
`seqdict-collide` (8 → 9 ms). Two re-runs of 21 samples gave `seqdict-update` 140/134 ms against
156/135 ms, and `seqdict-collide` 9/8 against 8/8, so both are noise.

JS: one real regression, **`kv-churn` +16 %**. Two re-runs gave 159/163 ms for `sys0` against
190/186 ms for `sysK`. `hashed-spine`'s +13 % did not reproduce (185/189 against 206/184). The two
kernels' JS bodies are the same code (`new Array` + copy loops, `array.slice`). A plausible cause is
V8 inline-cache or element-kind polymorphism: the shared `_JsArray_*` functions now see arrays
from both `Array` and `Kv`, plus the `_Eco_` `unsafeInsert`/`removeIndex` results. This is not
verified. W3 profiles `kv-churn` under node (`--cpu-prof`) before landing, and records whether
the cost holds in the compiler's own Stage 1 wall time.

The scratch artifacts are under
`/tmp/claude-1000/-work/fe5861a5-06ad-43b1-aefc-2cf2f21f810f/scratchpad/w0j/`:

- `w1-prototype.diff` and `sysK-JsArray2.diff`
- `ab-{sys0,sysA,sysK}.txt` (full tables)
- `stage1-K.txt` (the stock-Elm failure)

### W0 extension: option C end to end (2026-11-30)

**Setup:** a fourth variant, `sysC`, with all 16 `JsArray2` functions as `Elm.Kernel.JsArray.<fn>`
and `Eco/Kernel/JsArray2.js` deleted.

- **JS:** the override `JsArrayEdit.js` in a scratch `compiler/kernel-overrides`, with
  `KernelOverride/Files.elm` regenerated, in a scratch Stage 1 (`xhr2`) built from the scratch
  compiler copy. It uses W1's prototype, whose link check now also accepts a name an override
  defines.
- **Native:** the two new exports are not in the live runtime. A 2-function C shim, forwarding
  `Elm_Kernel_JsArray_unsafeInsert`/`removeIndex` to today's `Eco_Kernel_JsArray2_*`, was merged
  into the program object (`--emit=obj`, `ld -r`) and linked by `eco-boot-native` from the `.o`.

**Findings:**

- **The compiler accepts the two names.** elm/core's `JsArray.js` does not define them, but there is
  no compile-time check: JS emits `_JsArray_unsafeInsert`, native calls
  `@Elm_Kernel_JsArray_unsafeInsert`. The LLVM declarations, `(i64, ptr addrspace(1),
  ptr addrspace(1))` and `(i64, ptr addrspace(1))`, and the 17 call sites match `JsArray2`'s, so
  W2's C++ signatures are fixed. This is the hazard noted in §4.
- **Stage 1 with option C builds and is correct.**
  - The compiler's own `JsArray2` functions all bind to `_JsArray_*`; the two new ones come from the
    override. No stub or `_Eco_JsArray2_` remains.
  - The scratch Stage 1 compiles `examples/benchmarks` to MLIR byte-identical to the live Stage 1's.
- **JS performance: `sysC` matches `sysK`.** Every workload is within ±7 % of today except
  `kv-churn`, +14 % (`sysK`: +15 %), which is the open JS question W3 profiles. Option C does not
  make it worse.
  - The first `sysC` JS run was invalid and was discarded: it was built without `--optimize`, which
    `run.mjs` uses.
- **Native performance: needs W5's `Visibility` entries; with them it equals `sysK`, i.e. today.**
  - **Without them:** `sysC` was a median 15 % slower (up to +39 %: `kv-custom`, `kv-tuple`,
    `kv-string`) than a control, `sysK` built by the same `.o` route. The control matched today, so
    the route is not the cause.
  - **The cause:** a kernel with no `Visibility.kernelUse` entry counts as building and reading
    every type in its signature. That made `Slot`/`Entry` kernel-visible and blocked their
    representation optimisations, giving 9,745 more lines of LLVM IR.
  - **With them:** `unsafeInsert` and `removeIndex` added to a `JsArray` entry with
    `Inspects [ elm/core:Elm.JsArray.JsArray, eco/system:JsArray2.JsArray2 ]`, the scratch compiler
    produces LLVM IR identical to `sysK`'s except for the two names and where their declarations
    sit. Its native performance is therefore `sysK`'s, measured flat above.

**Conclusion:** option C works on all three builds: native, JS and Stage 1. Native is flat once W5
lands with W3. JS is flat except `kv-churn`, which carries `sysK`'s +14–16 % and is the remaining
question for W3.

Artifacts, all in the same scratch directory:

- `repo/` (scratch scripts, overrides and compiler, including `JsArrayEdit.js` and the `Visibility`
  entry), `xhr2/` (its Stage 1) and `shim.c`
- `c-{sys0,sysK,sysC}.txt` (the discarded dev-mode JS run), `d-sysC.txt` and `d-ctl.txt`
- `sysC.ll`, `sysC2.ll` and `sysK.ll`


### Implementation (2026-11-30)

W1–W6 are implemented as §4 describes. Notes:

- **W1:**
  - `link-stock-elm-kernels.js` takes the loaded overrides as a fourth argument (passed by
    `post-process-stock-elm.js`), so an `Elm.Kernel` stub may be defined by an override.
  - New tests: one generator case, plus three post-process cases (bound to the stock output's name,
    defined by an override, defined by neither → refused).
- **W2:**
  - `copySkipping` (the old `copyArray`) and the two exports are in `JsArrayExports.cpp`.
  - The audit adds two first-audit lines and 14 "unchanged, lines move" re-audits, then the
    manifest was re-pinned.
  - Unit test `js-array-kernel/unsafe-insert-remove-index` covers front/middle/end/out-of-range
    insert and remove, every kind, an empty array binding the value's kind, and survival of a minor
    GC.
- **W3:**
  - `src/JsArray.elm`, type `JsArray`.
  - `test/eco-system/src/JsArrayEditTest.elm` grows a SeqDict and a Kv to 600 keys, empties each in
    two orders and refills it, checking against a `Dict` after every step. It passes native and JS.
  - `Stage1/LinkedKernelsTest` gains a 300-key grow-and-halve case through the override.
- **W5:**
  - `Intrinsics` no longer special-cases `JsArray2`. Its old routing stopped at 5 operations; eco/system
    now also gets `slice` and `appendN` inlined.
  - New test `IntrinsicsEcoSystemJsArrayTest` (replaces `IntrinsicsJsArray2Test`).
- **W6:**
  - `elm_kernel_functions.csv`: the 16 `JsArray2` rows are dropped. The `JsArray` rows now name both
    packages and both types, and there are 2 new rows.
  - `HEAP_046` and `KERN_009` updated.
  - The README's licence line now covers `JsArray.elm` and the override's JavaScript, which carries
    its own attribution comment.
  - Candidate H is removed from plans/direct-call-more-kernels.md.

**The JS `kv-churn` regression (W3 profile).**

- **Size:** live tree 184–188 ms against 160–174 ms for the old code (3 runs × 21 samples each).
  Native is identical (69 ms).
- **Profile (`node --cpu-prof`):** `_JsArray_push` (10 % of samples) and `_JsArray_unsafeSet`
  (7.6 %) appear as separate frames. Under `JsArray2` their identical bodies never appeared: V8 had
  inlined them into Kv's `insertHelp`/`removeHelp`.
- **Cause, confirmed:** the live `bench.js` was edited to give eco/system's `JsArray` private copies
  of the same function bodies. That brought it back to 157–165 ms. So the cost is V8's shared type
  feedback: elm/core's `_JsArray_*` functions now see both `Array`'s arrays and Kv's, and V8 stops
  inlining them at Kv's call sites.
- **Scope:** JS backend only. `seqdict-churn` shows +5 %; the other workloads are within noise.
- **Stage 1:** one compile of `examples/benchmarks` took 16.29 s before and 16.08 s with the shared
  kernel, so no visible effect on Stage 1.
- **Fix:** it would need eco/system to call differently named JS functions: separate kernel names
  again (native aliases too), or a JS backend that emits per-package copies of elm/core's `JsArray`
  kernel functions.
- **Decision (user, 2026-11-30): accept the JS regression for now.** Nothing is changed for it. Revisit
  if JS performance of Kv/SeqDict churn matters, with the per-package-copies backend change as the
  option that keeps one kernel name.
