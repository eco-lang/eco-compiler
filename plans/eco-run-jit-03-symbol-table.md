---
status: done
updated: 2026-12-16
---

# `eco run` JIT 03: a generated symbol table, no `dlsym`

Part of the series indexed in `plans/eco-run-jit.md`.

> **Order: this plan is implemented BEFORE sub-plan 07, although its number is higher**
> (master ruling M16). It depends on nothing in the series. Everything here is built and proven
> on the JIT hosts that exist today: `ecoc`, `test` and `stress-test`. What needs the `eco-run`
> target is written out in "Appendix A: handed to sub-plan 07"; 07 has adopted it and it is not a
> step of this plan.
>
> **Sub-plan 02 lands before this plan** (implementation order, M34: 01, 02, 03, 04, 05, 06, 07,
> 08, 09, 10, ...). 02 rewrites
> the start sequences of `runtime/src/codegen/EcoRunner.cpp` (02 step 3) and
> `runtime/src/codegen/ecoc.cpp` (02 step 4) onto `eco::runProgram`, and adds
> `runtime/src/platform/ProgramStart.cpp` to the source lists of `ecoc`, `EcoRunner` and
> `EcoRuntimeStatic`. Every edit below to those files is written against the shape 02 leaves them
> in, and located by quoted text, not by line number. Line numbers in "Current state" are those of
> the tree before 02.
>
> **Sub-plans 04 and 05 land after this plan.** 05 replaces `EcoJIT`'s IR path by the lazy
> engine; it carries this plan's rules onto that engine ("Under the lazy engine (05)" in Design).

**Changes in the lazy rewrite (2026-12-15).** The series now lowers lazily (M32; contract M33):
the whole-program MLIR pipeline runs up front, but each unit's LLVM work, code generation and
link happen on the first call of one of its functions, after the guest's `main` started. Three
things in this plan change. (1) The missing-symbol pre-check also reads every external
declaration of the **up-front module**, the LLVM-dialect module after the pipeline, through a new
function `eco::externalDeclarationNames`, so a missing kernel is still reported before `main`
although most code is lowered later; the eager engine of today checks the union of that set and
the final LLVM module's set, so the whole JIT corpus proves the new function from this plan on.
(2) `eco_jit_resolve` and the other symbols of 05's resolver must be in the table; they live in
the engine, which the generator does not read, so this plan creates a third, hand-written group of
the table, `kEngineSymbols`, as a mechanism with an empty list (new file
`runtime/src/jit/JitEngineSymbols.cpp`), and 05 fills it (M35e). (3) LLVM libcalls now appear per unit, at a link after the
guest started; the build-time probe stays and is what keeps such a link from failing on a
libcall. Everything else (the generator, the selection rule, the linking rules, the probe and
guard, the tests T1-T4) is unchanged.

**Reconciliation (2026-12-15).** Names follow 05's final text. The up-front check is 05's
`EcoJIT::expectExternalNames(eco::externalDeclarationNames(module))`, made in `loadProgram`
before the stub block is written (05 Design 2 step 5). The per-unit check stays: 05's
`EcoJIT::checkUnitSymbols` over `LoweredUnit::externalNames`, which `lowerUnitModule` collects
with this plan's `eco::collectExternalNames`, before each link (05 Design 5). So that 05 can call
them, this plan (a) moves `collectExternalNames` out of `EcoJIT.cpp` into a header-only
`runtime/src/jit/JitExternalNames.h`, (b) factors the table comparison of `registerSymbols` into
the private `EcoJIT::missingTableNames`, keeping the table's mangled names in `tableNames_`, so
that `registerSymbols`, `expectExternalNames` and `checkUnitSymbols` give the same text
(`Symbols not found in the JIT symbol table: [ a b ]`, with the session errors appended), and (c)
lets `appendSessionErrors` start at a mark (`sessionErrorCount()`), so a link's error carries the
session errors of that link only. `kEngineSymbols` is created here with an empty list and filled
by 05 with `eco_jit_resolve` and `__eco_jit_resolver` (M35e). 07 does not echo session errors
(open question 3, settled as (a)).

## Goal

When this plan is done:

- Every name JIT-compiled eco code can call resolves through one table built into the host
  binary. The table is **generated at build time** from the runtime and kernel archives, plus a
  short hand-written list of the libc/libm functions LLVM's code generator calls on its own.
- `EcoJIT` never searches the process (`dlopen(NULL)` / `dlsym`). glibc dev builds, a static musl
  build, macOS and Windows resolve the same names the same way.
- Every JIT host (`ecoc`, `test`, `stress-test`; `eco-run` from 07 on) links the table, and through
  it every runtime and kernel archive member a guest can call, with no `--whole-archive` and no
  exported symbols.
- A missing name is reported **by name** on every path: before any code runs (a check of the
  module's external declarations, which reads the LLVM-dialect module as well as the final LLVM
  module, so that 05's lazy engine can make the same check before `main` without lowering
  anything), in lookup errors, in `EcoJIT::initialize()` errors (now public and returning
  `llvm::Error`), and on stderr for failures after the guest has started.
- Libcall coverage is checked mechanically: a build-time probe over triples, CPUs and optimisation
  levels, and a guard that the probe covers every LLVM intrinsic the lowering creates.

Non-goals: the `eco-run` target, its link line, its malloc (M17), its size, the static musl
Docker check and its tests (all 07, see "Appendix A: handed to sub-plan 07"); bundling `eco-run`
(15); JIT'd TLS (12). `eco` itself is unchanged: it gains no JIT and no table (D1).

Terms used below:

- **JIT prefixes**: `eco_`, `elm_`, `Elm_Kernel_`, `Eco_Kernel_`, `Eco_System_`, `Eco_Runtime_`.
- **archive symbol**: a defined, global, non-TLS symbol, strong or weak, of one of the runtime or
  kernel static archives, whose C name starts with a JIT prefix.
- **libcall**: a libc or libm function that LLVM's code generator emits a call to by itself (for an
  intrinsic such as `llvm.memcpy` or `llvm.sin`), not one the eco lowering names.
- **JIT host**: a binary that runs `EcoJIT`: `ecoc`, and the test binaries that link `EcoRunner`
  (`test`, `stress-test`); later `eco-run` (07).

## Depends on / provides

Depends on: no interface of the series. It is implemented after 02 and edits two files in the
shape 02 leaves them: `EcoRunner.cpp` (02 step 3: `registerKernelRootsForRunner`, the hooks, the
`main` lookup that 02 consumes) and `ecoc.cpp` (02 step 4: `registerKernelRootsForEcoc`). Nothing
here needs 01 or 07.

Provides:

| interface | location | notes |
|---|---|---|
| `eco::registerRuntimeSymbols(eco::EcoJIT &)` | `runtime/src/codegen/RuntimeSymbols.{h,cpp}` | name and signature unchanged (3.5); the table behind it is generated; it now fails, naming them, if the module calls names the table lacks |
| `eco::runtimeSymbolNames()` | same | unchanged signature; no longer builds an ORC session |
| `eco::jit::SymbolEntry`, `kArchiveSymbols`, `kArchiveSymbolCount`, `kLibcSymbols`, `kLibcSymbolCount` | `runtime/src/codegen/JitSymbolTable.h` (new) | plain C++, no LLVM types; name and address of every entry, usable by any host that links `EcoJitSymbols` (for example 15's crash-report runtime index) |
| CMake static library `EcoJitSymbols` | `runtime/src/jit/symbols/CMakeLists.txt` (new) | **the only thing a JIT host links for symbols**: `target_link_libraries(<host> PRIVATE EcoJitSymbols)` (or PUBLIC on a library such as `EcoRunner`); it brings every kernel archive |
| generator script | `cmake/EcoGenJitSymbols.cmake` (new) | `cmake -P`, runs `llvm-nm` |
| libcall list | `runtime/src/codegen/JitLibcSymbols.cpp` (new) | hand-written, checked by the probe |
| libcall probe | `eco-jit-libcall-probe` (new executable, `runtime/src/jit/symbols/LibcallProbe.cpp`) | runs at build time before `EcoJitSymbols` |
| `EcoJIT::initialize() -> llvm::Error` | `runtime/src/jit/EcoJIT.{h,cpp}` | **public**; moved here from 07 (M16); the error names missing symbols |
| `EcoJIT::echoSessionErrors(std::string prefix, llvm::raw_ostream &os = llvm::errs())` | same | from the call on, each ORC session error is also written to `os` at once |
| `std::vector<std::string> eco::externalDeclarationNames(mlir::Operation *llvmDialectModule)` | `runtime/src/jit/EcoJIT.{h,cpp}` (new function) | the names the up-front module uses but does not define (Design, "The pre-check"); 05 checks them before `main` with `EcoJIT::expectExternalNames` |
| `inline std::vector<std::string> eco::collectExternalNames(const llvm::Module &)` | `runtime/src/jit/JitExternalNames.h` (new, header-only, LLVM IR only) | the names a final LLVM module uses from outside; `EcoJIT::create` uses it today, 05's `lowerUnitModule` per unit (`LoweredUnit::externalNames`); header-only so the lowering library needs no link dependency on `EcoJIT.cpp` |
| `eco::jit::kEngineSymbols`, `kEngineSymbolCount` | declared in `JitSymbolTable.h`, defined in `runtime/src/jit/JitEngineSymbols.cpp` (new; an empty group, count 0) | the third group (M35e); 05 fills it (`eco_jit_resolve`, `__eco_jit_resolver`); compiled beside `RuntimeSymbols.cpp`, not into `EcoJitSymbols` |
| private `EcoJIT::missingTableNames`, `tableNames_`, `appendSessionErrors(std::string &, size_t from = 0)`, `sessionErrorCount()` | `runtime/src/jit/EcoJIT.{h,cpp}` | the one table comparison and the session-error text that 05's `expectExternalNames`, `checkUnitSymbols` and `linkObject` reuse |
| lookup and initialize errors carry ORC's session errors | same | `"<ORC message>; JIT session error: Symbols not found: [ x ]"` |
| CMake target `check-jit-symbols` | `runtime/src/jit/symbols/CMakeLists.txt` (new) | the weak-shadow check on every built JIT host, and the probe-coverage guard; run by `check` and `full` |

Requirements this plan places on other sub-plans:

- **07**: adopt "Appendix A: handed to sub-plan 07" (07 has done so): `eco-run` links
  `EcoJitSymbols` and `EcoRuntimeStatic` plainly, no whole-archive of kernels, no `ENABLE_EXPORTS`,
  no `dlsym`, static musl from the start; adds `eco-run` to `check-jit-symbols`; owns the size
  measurement and the Docker musl check. Appendix A also has `eco-run` call
  `echoSessionErrors("eco-run: ")` just before the guest's `main`; under the lazy engine this
  plan recommends dropping that call (open question 3).
- **09**: 09 makes `EcoKernel_NativeDriver` call `eco_native_run_jit`. The table pulls
  `EcoKernel_NativeDriver` into `ecoc`, `test` and `stress-test`, which satisfy its
  `eco_native_*` references only through `runtime/src/codegen/eco_native_stub.cpp` (today the two
  weak stand-ins `eco_native_lower_and_link` and `eco_native_lower_and_link_bytes`). 09 must
  therefore add to that same file a weak `eco_native_run_jit` with 09's signature (index 3.5)
  that returns -1. 09 step 4 item 2 already does so (it returns -1 without reading its
  arguments; the kernel supplies the message). Without it every JIT host fails to link once 09
  lands. (`EcoEntryStatic` and `EcoEmbedStatic`
  compile the same file, so they gain it too, as 09 intends.)
- **05** (the lazy engine, replaces `EcoJIT`'s IR path) and **11** (JITLink): the rules of
  "Under the lazy engine (05)" in Design, in short: no process search in whatever ORC structure
  the engine uses; the table defined before the first link; the session-error capture; the
  **up-front pre-check** `EcoJIT::expectExternalNames(eco::externalDeclarationNames(module))` on
  the post-pipeline module before the stub block is written and anything is linked, so a missing
  name stops the run before `main`; the **per-unit check** `EcoJIT::checkUnitSymbols` of each
  unit's final LLVM module (`eco::collectExternalNames`) before it is linked (a failure there is
  M33g); both through `missingTableNames` and `appendSessionErrors`; and the resolver's symbols
  (`eco_jit_resolve`, `__eco_jit_resolver`) filled into this plan's empty group `kEngineSymbols`
  in `runtime/src/jit/JitEngineSymbols.cpp`, which 05's step 3 moves with `RuntimeSymbols.cpp`
  into its `EcoProgramLoader` library.
- **12**: thread-local symbols are never in the table (see "Selection rule"). The pre-check skips
  thread-local declarations; resolving them is 12's.
- **14**: none. 14 builds no product code (M33, measurement and design only).

## Current state (verified 2026-12-14, re-checked 2026-12-15)

Line numbers are of the tree before 02. 02 moves some of them in `EcoRunner.cpp`, `ecoc.cpp`,
`runtime/src/codegen/CMakeLists.txt` and `test/CMakeLists.txt`; the steps locate every edit by
quoted text.

**The table.** `runtime/src/codegen/RuntimeSymbols.cpp` (1,327 lines) writes the map out by hand.

- `buildRuntimeSymbolMap` (`RuntimeSymbols.cpp:29-33`) builds an `orc::SymbolMap`, one
  `symbolMap[interner("name")] = ExecutorSymbolDef(ExecutorAddr::fromPtr(&name), Exported)`
  statement per name: allocation, typed getters, libm (`acos`, `asin`, `atan`, `atan2`,
  `RuntimeSymbols.cpp:229-245`), stores, closures, GC, the value hash (a loop,
  `RuntimeSymbols.cpp:581`), byte fusion (`elm_*`), then `KERNEL_SYM(name)`
  (`RuntimeSymbols.cpp:831-835`) for 399 kernel and helper names, ending with the effect-manager
  registrars (`RuntimeSymbols.cpp:1293-1296`).
- 581 distinct names: 577 archive symbols plus the 4 libm functions. (Part 1 says "about 400".)
- `runtimeSymbolNames` (`RuntimeSymbols.cpp:1304-1319`) creates an ORC `ExecutionSession` just to
  list the names. `registerRuntimeSymbols` (`RuntimeSymbols.cpp:1321-1325`) calls
  `EcoJIT::registerSymbols`, which defines them as absolute symbols in the **main** JITDylib
  (`EcoJIT.cpp:496-502`). `registerRuntimeSymbols` is its only caller.
- Callers of `registerRuntimeSymbols`: `ecoc.cpp:417`, `EcoRunner.cpp:243`. Test:
  `test/codegen/RuntimeSymbolMapTest.cpp` (suite `RuntimeSymbolMap`, `test/main.cpp:1289-1290`,
  listed in `test/CMakeLists.txt:146`); it materialises every `EcoRuntime` declaration
  (`Passes/EcoToLLVMRuntime.cpp:1174`) and checks each non-`__eco_`, non-`llvm.` name is listed.
- `RuntimeSymbols.cpp` is compiled into `ecoc` (`add_llvm_executable(ecoc`,
  `runtime/src/codegen/CMakeLists.txt:405-456`) and into `EcoRunner` (`add_mlir_library`,
  `520-583`). Neither links it as a library.

**The process search.** There are two:

1. `EcoJIT::create` adds `DynamicLibrarySearchGenerator::GetForCurrentProcess` to the main
   JITDylib (`EcoJIT.cpp:443-447`).
2. `LLJITBuilder` by default creates a "process symbols" JITDylib backed by a process search and
   links it after the main library (`LinkProcessSymbolsByDefault = true`,
   `/opt/llvm-mlir/include/llvm/ExecutionEngine/Orc/LLJIT.h:347`); `EcoJIT.cpp:423-427` keeps it.

Spike 1: LLJIT **refuses to build without a process-symbols library** ("Native platforms require
a process symbols JITDylib"), so removing both needs an empty replacement library.

**Error reporting today.** ORC's default session reporter prints `JIT session error: Symbols not
found: [ x ]` to stderr; the lookup error itself is only `Failed to materialize symbols: { (main,
{ f }) }` (spike 1). `EcoJIT::initialize` is private and does `cantFail(jit_->initialize(...))`
(`EcoJIT.cpp:479-484`); `invokePacked` calls it (`EcoJIT.cpp:486-494`). `EcoRunner` consumes the
error of the `__eco_init_globals` lookup (correct: a module may have none) and also of the `main`
lookup (`EcoRunner.cpp:262-282`), then `invokePacked` aborts in `cantFail`. `ecoc` prints a failed
`main` lookup (`ecoc.cpp:448-455`) and `JIT invocation failed: ...` (`ecoc.cpp:462-466`).

**Names found only through the process search today.** `llvm-nm --format=sysv --defined-only
--extern-only` over the archives in `/work/build` (`EcoRuntimeStatic` plus 22 ElmKernel, 5
EcoKernel, 15 EcoSystem and 2 EcoExperimental archives) gives **936** names with a JIT prefix:
804 `T`, 115 `W`, 16 `B`, 1 `D`. 7 of the `B` are TLS (`eco_tl_bump_state`, `eco_tl_root_sp`,
`_base`, `_limit`, `eco_tl_root1_sp`, `_base`, `_limit`), which leaves **929 archive symbols**:
804 `T`, 115 `W`, 9 `B`, 1 `D`. **352 are not in the hand table**:

| prefix | count | examples |
|---|---|---|
| `eco_` | 161 | 115 weak: the embedding/port C API of `libEcoRuntimeStatic.a(EcoValue.cpp.o)` (`eco_port_*`, `eco_begin_*`, `eco_builder_*`, `eco_value_*`, ...), weak by design (`runtime/src/embed/EcoValue.cpp:1176-1182`; `eco_embed.cpp` defines them strong); 46 strong, among them the lowering-emitted `eco_list_pos_view` (`Passes/EcoListCursor.cpp:98`), `eco_scratch_*` (`Passes/EcoListTemplate.cpp:83`, `EcoBackend.cpp:5322`), `eco_list_scratch_state` (`EcoBackend.cpp:3417`), `eco_call_census_register` (`EcoBackend.cpp:390`) |
| `Eco_Kernel_` | 175 | every eco/system and eco/experimental kernel (`FileSystem` 37, `Stream` 28, `Dynamic` 26, `Socket` 17, `WebSocket` 11, `HttpServer` 6, ...) |
| `Eco_System_` | 8 | `Eco_System_registerManager_<Module>`, called by generated code (`compiler/src/Compiler/GenerateMlir/Functions.elm:424`, CGEN_101) |
| `Elm_Kernel_` | 7 | `Elm_Kernel_List_reverse` / `append` / `concat` / `take` / `drop`, `Elm_Kernel_JsArray_unsafeInsert` / `removeIndex` |
| `elm_` | 1 | `elm_bytebuffer_with_data` |

The 10 data symbols: `eco_g_utf8_strings_enabled` and `eco_g_ascii_unit_strings` (read by JIT
code, `EcoBackend.cpp:5263,5287`), `eco_g_list_chunks`, `eco_g_cons_sites`, the census switches
`eco_box_census_on`, `eco_ctor_census_on`, `eco_ctor_census_alloc`, `eco_ctor_census_promoted`,
`eco_ctor_census_ssa`, and `eco_primitive_boxes_permitted`.

`test` finds the kernel names only because it is linked with `ENABLE_EXPORTS` and whole-archives
`EcoKernel_MVar`/`Hash`/`GC`/`Crash`/`NativeDriver` and every eco/system and eco/experimental
archive "so the JIT can dlsym" them (`test/CMakeLists.txt:265-327`, `329-371`); `stress-test` the
same for `MVar`/`Hash` and eco/system (`test/CMakeLists.txt:388-410`). `ecoc` links only `ElmKernel`
(`runtime/src/codegen/CMakeLists.txt:477-482`): `nm ecoc | grep -c ' T Eco_Kernel_Socket_'` is 0,
so `ecoc -emit=jit` cannot run a program that uses an eco/system kernel.

**Weak definitions in hosts today.** `ecoc.cpp:113` defines `Eco_Kernel_register_all_gc_roots`
weak and empty. `llvm-nm --defined-only --extern-only` of `/work/build/runtime/src/codegen/ecoc`
shows it as `W`, while `libEcoKernel_MVar.a(MVarExports.cpp.o)` defines it strong. `build/test/test`
has 117 weak JIT-prefixed definitions (the 115 embed functions and the two `eco_native_*` stubs),
none of which any archive defines strong.

**Libcalls.** The lowering creates 16 LLVM intrinsic ops (the classes of MLIR's
`LLVMIntrinsicOps.h.inc` that `runtime/src/codegen` references as `LLVM::<Name>Op`): `ByteSwapOp
CosOp CtPopOp FAbsOp FCeilOp FFloorOp LogOp MaximumOp MemcpyOp MemsetOp MinimumOp
NoAliasScopeDeclOp PowOp PtrMaskOp SinOp SqrtOp`. `tan` is `sin x / cos x`
(`EcoToLLVMArith.cpp:414-418`); `acos`/`asin`/`atan`/`atan2` are declared by name
(`Passes/EcoToLLVMRuntime.cpp`; the only non-prefixed names there). No fast-math flags, no
`probe-stack`, no `i128`, no personality function. Spike 4 lists what LLVM turns these into.
Only `acos`/`asin`/`atan`/`atan2` are in the hand table; the rest come from the process search.

**Static constructors.** There are some, contrary to the first draft of this plan:
`elm-kernel/src/http/HttpExports.cpp:1017-1021` runs `curl_global_init` from an
`__attribute__((constructor))` and `curl_global_cleanup` from a destructor; `MVar.cpp.o`,
`TimeEffectManager.cpp.o` and `Stream.cpp.o` have `.init_array` sections. Each lives in a member
that defines JIT-prefixed exports, so the table pulls it and the constructor runs. Consequence:
every JIT host process now runs `curl_global_init` (OpenSSL set-up) at start, while a native
program does so only if it links `Http` (a start-up cost for 01's baselines). All named
registration goes through JIT-prefixed functions: `eco_register_all_effect_managers`
(`elm-kernel/src/EffectManagerRegistry.cpp:13`), `Eco_Kernel_register_all_gc_roots`
(`eco-kernel/src/eco-kernel/MVarExports.cpp:82`), `Eco_Kernel_Order_register_gc_roots`
(`elm-kernel/src/core/UtilsExports.cpp:219`), `Eco_System_registerManager_<Module>`.

**CMake order.** The top level adds `test` (`CMakeLists.txt:665`), then `runtime/src/codegen`
(671), then the kernel directories (674-684). Code in `runtime/src/codegen` cannot test
`if(TARGET EcoSystem_X)` at configure time (hence the `cmake_language(DEFER ...)` at
`test/CMakeLists.txt:371`). The aggregate INTERFACE targets `ElmKernel`, `EcoKernel`, `EcoSystem`,
`EcoExperimental` name every module archive; no kernel archive depends on `EcoRuntimeStatic`.

**`dladdr` users.** `RootSet.cpp:123-140` (labels of unnamed scanners), `P1Census.cpp:267-275`,
`NurserySpace.cpp:2243-2246` and `RuntimeExports.cpp:1499-1515` print `dladdr` names, which come
from `.dynsym` (`ENABLE_EXPORTS` fills it). They are diagnostics; no test asserts on them
(`check-scanner-names.py` checks registration in sources, not labels). Nothing `dlsym`s a test
binary: the other `dlsym` users are `test/aot_port_host.cpp` (a separate binary loading program
libraries) and `runtime/src/max/MaxLoader.cpp`.

### Spikes (scratch: `/tmp/claude-1000/s/431616078055/scratchpad/jit-series/04/`)

1. `spike/nodlsym.cpp`, `spike/nodlsym3.cpp`: an LLJIT with a RuntimeDyld layer (as `EcoJIT`).
   `setLinkProcessSymbolsByDefault(false)` alone: `LLJITBuilder::create` fails, "Native platforms
   require a process symbols JITDylib". `setProcessSymbolsJITDylibSetup` returning an **empty**
   `createBareJITDylib`, table in the main JITDylib: builds, `initialize` runs the constructor,
   calls work. Unresolved `missing_fn`: the lookup error is `Failed to materialize symbols: {
   (main, { bad }) }`; the name appears only in the session reporter: `Symbols not found: [
   missing_fn ]`. (The reviewer re-ran it with the same result.)
2. `spike/*.ll`: `ecoc -emit=llvm` on six E2E programs, `llc -O0/-O2 -mcpu=x86-64|x86-64-v3`,
   `nm -u` minus JIT-prefixed names: only `sin cos sincos pow log floor ceil memcpy memmove
   memset`.
3. `spike/tdef.cpp`/`tuse.cpp`: a non-TLS `extern char x` reference to a TLS definition. GNU ld
   rejects it; **lld links it silently**. So the generator itself must leave TLS symbols out.
4. `probe/probe.ll`, `probe/LibcallProbe.cpp`, `probe/JitLibcSymbols.cpp`: the probe of step 1
   (the code below), built with clang++ against `/opt/llvm-mlir` and run. 32 configurations
   (`x86_64-unknown-linux-{gnu,musl}` × `x86-64`, `x86-64-v2`, `x86-64-v3`, host CPU × O0-O3, IR
   pipeline plus code generator) in 0.39 s and 60 MB; libcalls seen: `ceil cos exp2 floor log
   memcpy memset pow sin sincos`, all listed. `sincos` appears only on the gnu triple at O1 and
   above; `floor`/`ceil` only on `x86-64` (no SSE4.1); `exp2` from `pow(2.0, x)` at O1 and above.
   With `sincos` and `exp2` removed from the list it prints the failure shown in step 1 and exits 1.
5. `guard/check-jit-libcall-probe.sh`: the guard script of step 2, run against this tree: "16
   intrinsic ops, all probed", exit 0; with the `ByteSwapOp` line removed from the probe it names
   `LLVM::ByteSwapOp` and exits 1.
6. Final pass, 2026-12-15 (scratch `final/04/`): the plan's own `EcoGenJitSymbols.cmake`,
   `CheckJitWeakShadow.cmake`, guard script, `JitSymbolTable.h`, `JitLibcSymbols.cpp` and
   Appendix B's probe, copied out of this text and run: 929 symbols (0 `eco_tl_`, 11
   `Eco_Kernel_WebSocket_`, 17 `Eco_Kernel_Socket_`, 814 strong); the generated `.cpp` and
   `JitLibcSymbols.cpp` compile with clang++ `-std=c++20 -Wall` without a warning; the weak-shadow
   check on today's `ecoc` reports `Eco_Kernel_register_all_gc_roots` and exits 1, on `test` 0;
   the guard prints `16 intrinsic ops, all probed`; the probe prints `32 configurations ... all
   listed`. `ctorinit.cpp`: the T3c module under an LLJIT with the empty process-symbols library
   (result under T3c).

## Design

### Where the names come from

| source | how | why |
|---|---|---|
| runtime and kernel archives | generated: `llvm-nm` on the archives, JIT prefixes, non-TLS | complete by construction; a new kernel export needs no edit anywhere |
| libcalls | hand list `JitLibcSymbols.cpp`, checked at build time by the probe | LLVM's choice, not eco's; few and stable; taking their addresses needs the real C prototypes |

`nm -u` of `EcoRuntimeStatic` and all 44 kernel archives minus their own definitions leaves only
`eco_native_lower_and_link{,_bytes}` among JIT-prefixed names (reviewer's check), so every member a
native program could pull is reachable from the table.

### Generation mechanism: alternatives

| option | completeness | maintenance | platforms | verdict |
|---|---|---|---|---|
| (a) `llvm-nm` on the archives at build time, write a `.cpp` | all 929 by construction | none | `llvm-nm` is in every LLVM tree eco builds against and reads ELF, Mach-O and COFF | **chosen** |
| (b) script over the export headers | misses ~300 (eco/system and eco/experimental have no export headers; the headers declare about 614 names) | a header per kernel, kept in step | any | rejected |
| (c) X-macro lists per kernel | as complete as the lists | every export edited twice; drift is the bug this plan fixes | any | rejected |

### Selection rule

A name goes into the generated table if and only if `llvm-nm --format=sysv --defined-only
--extern-only` lists it in one of the runtime or kernel archives, with a JIT prefix (after
stripping one leading `_` on Mach-O), with class `T` or `W` (function) or `D`, `B`, `R`, `V`, `S`
(data), and it is not thread-local. **Thread-local symbols are never in the table** (excluded by
the ELF type column `TLS`, by a TLS section name, and by the name rule `eco_tl_*`); sub-plan 12
relies on this. Weak definitions are included: today they are the 115 embedding-API functions,
which no lowering emits and which resolve to whichever definition the host links.

- `llvm-nm` from the LLVM tree, found by `find_program(ECO_LLVM_NM llvm-nm HINTS
  ${LLVM_TOOLS_BINARY_DIR})`.
- The TLS section rule covers `.tbss`/`.tdata`, Mach-O `__thread_vars`/`__thread_bss`/
  `__thread_data` and COFF `.tls$` (**UNVERIFIED** on Mach-O and COFF; the name rule covers every
  TLS name that exists today).
- Functions become `void name();`, data `extern char name;`. The generated file includes no eco or
  libc header, so these declarations meet no conflicting one.
- Fewer than 800 names is a tool or configure error (wrong `nm`, wrong format); the generator fails.
- Windows: `EcoKernel_NativeDriver` is left out (no weak stub there). **UNVERIFIED**
  (`windows-low-priority`).

The generator also writes the strong names (class not `W`/`V`) to a second file, which the
weak-shadow check reads.

### Linking: no `--whole-archive`; the weak-definition trap

The table's object takes the address of every archive symbol, so the linker pulls every member
that defines one, those members pull what they reference, and their static constructors come
with them. A member that defines no JIT-prefixed symbol and is referenced by no pulled member is
dead code in any host. `ElmKernel_Utils` needs nothing special: the table names
`Eco_Kernel_Order_register_gc_roots` and `Eco_Runtime_getOrder*`, which live in the member `eco`
whole-archives it for.

**The trap (R04-8).** If a host object defines a name X **weakly** and an archive defines X
strongly, the table's reference to X is already satisfied by the weak definition, so the linker
does not fetch the archive member for X. The strong definition wins only if the member is fetched
for some other name (the reviewer's lld spike: "strong member" when fetched through another name,
"weak stub" when only X is referenced). Rules:

1. A JIT host must not define weakly a name that a runtime or kernel archive defines strongly.
   `ecoc.cpp:113` (`Eco_Kernel_register_all_gc_roots`) is the only case today; step 2 deletes it.
2. `check-jit-symbols` enforces rule 1 on every built JIT host (step 2): any JIT-prefixed name
   that is weak in the host binary and strong in the archives fails the check, naming host and
   symbol. A shadowed name shows as `W` in the binary; a strong definition that won shows as `T`.
3. `eco_native_lower_and_link{,_bytes}` (and 09's `eco_native_run_jit`) are the deliberate
   exception: their strong definitions are in `EcoNativeDriverStatic`, which is not a table
   archive, and the weak stand-ins in `eco_native_stub.cpp` are what `ecoc`, `test` and
   `stress-test` are meant to use. `eco-run` handles them as `eco` does ("Appendix A: handed to
   sub-plan 07").

The dev and release linkers are lld (`CMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld` in `/work/build`, the
`release` preset), ld64 and lld-link; none needs archive groups, and no preset links JIT hosts
with GNU ld. There is no `--start-group` branch (R04-11: `ECO_LINK_WITH_BFD`,
`CMakeLists.txt:312`, selects the linker of `eco` and native programs, not of JIT hosts).

`EcoJitSymbols` does not link `EcoRuntimeStatic`: `ecoc` and `EcoRunner` compile the runtime
sources themselves (`runtime/src/codegen/CMakeLists.txt:405-456`, `520-571`), and `eco-run` will
link `EcoRuntimeStatic` directly (07). The runtime names are read from `EcoRuntimeStatic` and
resolve against whichever copy the host has; the two copies export the same JIT-prefixed names
(231 strong, 346 with the weak ones) in `/work/build`.

### EcoJIT: no process search

1. `EcoJIT::create` gives `LLJITBuilder` a process-symbols setup that returns an **empty** bare
   JITDylib named `<eco: no process symbols>`, and the `DynamicLibrarySearchGenerator` block goes.
2. `registerRuntimeSymbols` keeps defining the table in the **main** JITDylib. A module that
   defines a name the table also defines still fails with a duplicate-definition error.
3. No environment variable brings the process search back: it would make glibc and musl differ
   again and hide exactly the omissions this plan is about.

### Error reporting: every path names the symbol

**Session-error capture.** `EcoJIT::create` installs an ORC session error reporter. ORC may call it
from any thread that materializes (today the looking-up thread; under 05, the engine's compile
threads, while the mutator is parked in the resolver), so it takes a mutex. For each error it:

1. appends `"JIT session error: " + toString(err)` to `sessionErrors_` (the text ORC's default
   reporter printed, so messages look as before);
2. if echo is on, writes `<prefix>JIT session error: <message>\n` to the echo stream at once.

The messages are kept for the engine's lifetime (not drained), so a later failure still carries a
message that an earlier, consumed, failure produced (EcoRunner consumes the `__eco_init_globals`
lookup error, which is the one that materializes the module).

Lifetime: the reporter captures `this`; an `EcoJIT` is neither copied nor moved, and `~EcoJIT`
resets `jit_` in its body (`EcoJIT.cpp:346-352`), before any member is destroyed, so the mutex and
the vector outlive every report.

**Where the messages surface:**

| path | error text | `ecoc` prints, status | `EcoRunner` (test, stress-test) | `eco-run` (07) |
|---|---|---|---|---|
| pre-check in `registerRuntimeSymbols` (before any code is compiled) | `Symbols not found in the JIT symbol table: [ a b ]` | `Failed to register runtime symbols: <text>`, 1 (`ecoc.cpp:417-421`, unchanged by 02 and 03) | `errorMessage = "Failed to register runtime symbols: <text>"` (`EcoRunner.cpp:243-246`, unchanged by 02 and 03); the harness prints `JIT execution failed: <errorMessage>` (`test/ElmE2ETestBase.hpp:1110`) | `eco-run: Failed to register runtime symbols: <text>`, 125 |
| `lookup` (any name) | `<ORC message>; JIT session error: Symbols not found: [ a ]` (each captured message appended after `"; "`) | main: `Failed to look up main: <text>`, 1 (02 step 4 keeps it) | main: **new** (step 4) `errorMessage = "Failed to look up main: <text>"`, return before `runProgram` (02 step 3 consumes it) | `eco-run: <text>`, 125 |
| `initialize()` (now public, returns `Error`) | `<ORC message>; <captured messages>` | through `invokePacked` in 02's `callMain`: `JIT invocation failed: <text>`, 1 (02 step 4) | through `invokePacked` in 02's `callMain`: `errorMessage = "JIT invocation failed: <text>"` (02 step 3) | 07 calls `initialize()` itself before the guest's `main`: `eco-run: <text>`, 125 |
| after the guest has started: a unit lowered lazily fails its per-unit check, its code generation or its link (05) | the engine's error for that unit, with the session errors captured during its link appended (`appendSessionErrors` from the link's mark) | until 05: not applicable; from 05: `eco-run: cannot lower or link <function>: <text>` on stderr, one line, stdio flushed, `_Exit(125)` (05 Design 14, default `fatalPrefix`) | the same with the prefix `EcoRunner: ` | `eco-run: cannot lower or link <function>: <text>`, one line, exit 125 (M33g; 07's `lateFailure`, which also rewrites the ready file to `failed\n`, M35c); `eco-run` does not turn the echo on (open question 3) |

### The pre-check (M18 (a))

`EcoJIT::create` records the **external names** of the module from two sources, and keeps their
union:

1. **The up-front module**, before translation: `eco::externalDeclarationNames(op)` on the
   LLVM-dialect module `create` is given, which is the module after the whole MLIR pipeline (the
   module 05 keeps alive for the run and lowers units from). It returns every `llvm.func` without
   a body and every `llvm.mlir.global` without an initializer (no `value` attribute and no
   initializer region) that at least one operation of the module references (one
   `mlir::SymbolTable::getSymbolUses` over the module's region), except names starting `llvm.`
   (intrinsics), names starting `__eco_` (the backend's markers, expanded before code generation:
   `eco::markers::isMarkerName`, `runtime/src/codegen/Passes/EcoMarkerFacts.h:150`; they are
   declared at MLIR level, for example `__eco_alloc_inline`, `Passes/EcoToLLVMRuntime.cpp:623`),
   `extern_weak` declarations and thread-local globals (`tls_mode` other than `NotThreadLocal`,
   12's). If `getSymbolUses` returns no range (an unknown operation that may be a symbol table),
   every declaration counts as used. This set does not depend on lowering, so the lazy engine can
   check it before `main` although most units are lowered later.
2. **The final LLVM module**, after the transformer (the backend) and before `addIRModule`: every
   function or global that is a declaration, has at least one use, and is neither an LLVM
   intrinsic, nor `extern_weak` (may stay null), nor thread-local (12's). This set adds the
   names the eco backend inserts into LLVM IR itself (`getOrInsertFunction` in `EcoBackend.cpp`,
   for example `eco_list_scratch_state` at `:3417` and `eco_call_census_register` at `:389`),
   which the MLIR module does not declare. All of them are archive symbols, so the generated
   table has them by construction (T1 lists several). `EcoJIT::registerSymbols`, after building the map and before defining it,
mangles each external name with the engine's `MangleAndInterner` and collects those not in the
map. If any, it returns `Symbols not found in the JIT symbol table: [ a b ]` and defines nothing.
Every host calls `registerRuntimeSymbols` before its first lookup, so a missing name stops the
host, with every missing name, before any code is compiled or runs. This makes the whole JIT E2E
corpus a coverage test for lowering-emitted names, and from this plan on a test of
`externalDeclarationNames` too. It cannot see libcalls (they appear only in the object code);
the probe covers those.

### Libcalls (M18 (b))

`runtime/src/codegen/JitLibcSymbols.cpp` (step 1) lists, with casts that pick the `double`
overload:

| set | names |
|---|---|
| all platforms | `memcpy memmove memset memcmp sin cos tan acos asin atan atan2 pow exp exp2 log log2 log10 floor ceil trunc round rint nearbyint fmod sqrt fmin fmax ldexp` |
| Linux (glibc and musl) | `sincos exp10 bcmp` |
| Apple | `__sincos_stret __exp10 bzero memset_pattern16` |
| Windows | `__chkstk` |

The probe has seen `ceil cos exp2 floor log memcpy memset pow sin sincos` (spike 4). The rest are
what LLVM's library-call simplifier and loop-idiom pass can introduce without fast-math (`exp10`,
`ldexp`, `memmove`, `memcmp`/`bcmp`, Darwin's `memset_pattern16`/`bzero`) and the Windows stack
probe. Listing an unused one costs a few bytes. Apple and Windows rows are **UNVERIFIED** (no
AArch64 or COFF target in `/opt/llvm-mlir`).

`sincos` and `exp10` are declared by glibc and musl only under `_GNU_SOURCE`.
`JitLibcSymbols.cpp` defines `_GNU_SOURCE` itself before any include (R04-15: `EcoJitSymbols` gets
no `LLVM_DEFINITIONS`; clang++ predefines `_GNU_SOURCE` for C++ on Linux anyway, but the file
should not rely on that). musl's headers could not be checked here (no musl sysroot in the
container); 07's Docker build is the first musl compile of this file.

Two mechanical checks:

1. **The probe** `eco-jit-libcall-probe` (step 1) compiles an LLVM IR module that calls every
   intrinsic the lowering creates (several with constant operands that trigger simplifications:
   `pow(2.0, x)`, `pow(10.0, x)`, `pow(x, 0.5)`, `sin x` and `cos x` together, 64 KiB `memcpy` and
   `memset`, a copy loop) for each target triple of the platform (Linux: `x86_64-unknown-linux-gnu`
   and `x86_64-unknown-linux-musl`; macOS: `arm64-apple-macosx11.0.0`; Windows:
   `x86_64-pc-windows-msvc`), each CPU (`x86-64`, `x86-64-v2`, `x86-64-v3` = `kEcoTargetCPU`, and
   the host CPU that `EcoJIT`'s `detectHost` picks; macOS `generic`, `apple-m1`, host), and each
   level O0-O3 (the IR pipeline the backend runs, `buildPerModuleDefaultPipeline` /
   `buildO0DefaultPipeline`, then the code generator at the same level), into an object in memory.
   Every undefined symbol of every object must be in `kLibcSymbols`. It runs at build time: a
   custom command runs it and touches a stamp, and `EcoJitSymbols` depends on the stamp, so no JIT
   host builds with a libcall missing.
2. **The guard** `test/scripts/check-jit-libcall-probe.sh` (step 2) checks that the probe covers
   every intrinsic op the lowering creates: the classes of MLIR's `LLVMIntrinsicOps.h.inc` that
   `runtime/src/codegen` references as `LLVM::<Name>Op` must each have a `; probe-op: <Name>Op
   <intrinsic>` line in the probe, and each listed intrinsic must be called in the probe IR. A new
   intrinsic in the lowering fails `check-jit-symbols` (in `check` and `full`), not a user's run.

T2 (step 3) still runs the libcalls through the real JIT on the host CPU.

**Libcalls under the lazy engine.** Each unit is code-generated on its own (05), so the libcalls
appear per unit, in the unit's object, and resolve at that unit's link, which is usually after
the guest started. Which libcalls a unit needs depends on the intrinsics it contains, its
triple, CPU and level, not on how the program is cut into units, so the probe's matrix (every
intrinsic the lowering creates, at every level and CPU) covers every unit. The probe and the
guard stay exactly as they are; they are what keeps a mid-run link from failing on a libcall,
which would otherwise end the run with M33g's status 125 long after `main` started.

### What `RuntimeSymbols` looks like afterwards

```cpp
// runtime/src/codegen/JitSymbolTable.h (new)
#pragma once
#include <cstddef>

namespace eco::jit {
// One name JIT code may call, and its address in this process.
struct SymbolEntry {
    const char *name;     // the C name, without any platform prefix
    const void *address;
};
// Every archive symbol of the runtime and kernel archives (generated: EcoJitArchiveSymbols.cpp,
// by cmake/EcoGenJitSymbols.cmake).
extern const SymbolEntry kArchiveSymbols[];
extern const std::size_t kArchiveSymbolCount;
// The libcalls LLVM's code generator may emit (JitLibcSymbols.cpp).
extern const SymbolEntry kLibcSymbols[];
extern const std::size_t kLibcSymbolCount;
// The lazy engine's own symbols (plans/eco-run-jit-05-lazy-engine.md): eco_jit_resolve and the
// resolver entry __eco_jit_resolver. Defined in runtime/src/jit/JitEngineSymbols.cpp, compiled
// beside RuntimeSymbols.cpp into every JIT host, not into EcoJitSymbols. Empty until 05 fills it.
extern const SymbolEntry kEngineSymbols[];
extern const std::size_t kEngineSymbolCount;
} // namespace eco::jit
```

```cpp
// runtime/src/jit/JitEngineSymbols.cpp (new)
// The third group of the JIT symbol table: names the lazy engine itself defines and JIT code
// may reach (plans/eco-run-jit-03-symbol-table.md, "Under the lazy engine (05)"). Created empty
// by sub-plan 03; sub-plan 05 lists eco_jit_resolve and __eco_jit_resolver here (M35e).
#include "../codegen/JitSymbolTable.h"

namespace eco::jit {
// C++ has no zero-length arrays: one unused slot until the group has entries. 05 replaces the
// definition with its entries and the count with std::size(kEngineSymbols).
const SymbolEntry kEngineSymbols[1] = {{nullptr, nullptr}};
const std::size_t kEngineSymbolCount = 0;
} // namespace eco::jit
```

The definitions get external linkage from the `extern` declarations the file includes.

```cpp
// runtime/src/codegen/RuntimeSymbols.cpp (rewritten)
#include "RuntimeSymbols.h"
#include "EcoJIT.h"
#include "JitSymbolTable.h"
#include "llvm/ExecutionEngine/Orc/Core.h"
#include "llvm/ExecutionEngine/Orc/Mangling.h"

namespace eco {
namespace {
// Calls `f` on every entry of the generated archive table, then of the libcall list, then of
// the lazy engine's own group (empty until sub-plan 05).
template <typename F> void forEachEntry(F &&f) {
    for (std::size_t i = 0; i < jit::kArchiveSymbolCount; ++i) f(jit::kArchiveSymbols[i]);
    for (std::size_t i = 0; i < jit::kLibcSymbolCount; ++i) f(jit::kLibcSymbols[i]);
    for (std::size_t i = 0; i < jit::kEngineSymbolCount; ++i) f(jit::kEngineSymbols[i]);
}
} // namespace

llvm::Error registerRuntimeSymbols(eco::EcoJIT &engine) {
    return engine.registerSymbols([](llvm::orc::MangleAndInterner interner) {
        llvm::orc::SymbolMap map;
        forEachEntry([&](const jit::SymbolEntry &e) {
            map[interner(e.name)] = llvm::orc::ExecutorSymbolDef(
                llvm::orc::ExecutorAddr::fromPtr(e.address), llvm::JITSymbolFlags::Exported);
        });
        return map;
    });
}

std::vector<std::string> runtimeSymbolNames() {
    std::vector<std::string> names;
    forEachEntry([&](const jit::SymbolEntry &e) { names.emplace_back(e.name); });
    return names;
}
} // namespace eco
```

`RuntimeSymbols.h` keeps both declarations. Users afterwards: `ecoc.cpp:417`, `EcoRunner.cpp:243`,
`eco-run` (07), `RuntimeSymbolMapTest.cpp`; none changes its call.

### Under the lazy engine (05)

05 lands after this plan and replaces `EcoJIT`'s IR path by the lazy engine (contract section 3
of the lazy round). This plan's rules carry over as follows; each is a requirement on 05 (and on
11 where it swaps the linker), named with 05's final interface (05 Design 2, 5, 8, 9, 11).

1. **No process search.** Whatever ORC structure 05 uses (LLJIT or its own session), no
   `DynamicLibrarySearchGenerator`, and LLJIT's process-symbols library, if LLJIT is used, is the
   empty bare JITDylib of step 4. Every name a unit or the data unit needs from the host comes
   from the table, defined by `registerRuntimeSymbols` before the first link (05 Design 2 step 5).
   The stub block is bytes and references nothing by name.
2. **The up-front pre-check.** In `loadProgram`, after the MLIR pipeline and before the stub
   block is written or anything is linked (05 Design 2 step 5), 05 calls
   `EcoJIT::expectExternalNames(eco::externalDeclarationNames(module))` on the post-pipeline
   LLVM-dialect module. `expectExternalNames` (05's member, Design 11) compares the names with
   the table through this plan's `missingTableNames` and fails with this plan's text, `Symbols
   not found in the JIT symbol table: [ a b ]`. Nothing is linked, and `loadProgram` returns the
   error as `LoweringError{LoweringStage::Symbols, text}`; the hosts map it as 05 Design 14 says:
   `EcoRunner` sets `errorMessage = "Failed to create execution engine: <text>"`, `ecoc` prints
   the same and returns 1, `eco-run` prints `eco-run: <text>` and exits 125 (SYS_009). This is
   what keeps a missing kernel a failure before `main` although its caller may be lowered an hour
   into the run. If `expectExternalNames` is called before `registerRuntimeSymbols`, it records
   the names into `externalNames_` and `registerSymbols` checks them, as `create` does today.
3. **The per-unit check.** `lowerUnitModule` collects `LoweredUnit::externalNames` with this
   plan's `eco::collectExternalNames` (`JitExternalNames.h`) on the unit's final LLVM module,
   after the renaming (05 Design 5 step 4). Before the unit's object is linked, the engine drops
   the names the program itself defines (the program index's public names and the data unit's
   globals) and calls `EcoJIT::checkUnitSymbols` (05's member) on the rest, which compares them
   with the table through `missingTableNames`. A miss is a backend bug (a name the backend inserts
   outside the table, or a marker left unexpanded): the unit is not linked and fails (M33g, 05
   Design 14), and the one line names the requesting function and the missing names. Libcalls do
   not appear here (they are in the object, not the IR); the probe covers them, and a libcall
   missing at link time fails the link, which ORC reports by name through the session-error
   capture.
4. **The engine's own symbols.** `eco_jit_resolve` (C ABI, contract 3.4) and the resolver entry
   `__eco_jit_resolver` (assembly, 05 Design 8) are defined in the engine's sources, which are not
   among the archives the generator reads. They go into the third group `kEngineSymbols`, which
   this plan creates with an empty list in `runtime/src/jit/JitEngineSymbols.cpp` (Design, "What
   `RuntimeSymbols` looks like afterwards"; step 2) and which 05 fills (M35e; 05 step 9):

   ```cpp
   // runtime/src/jit/JitEngineSymbols.cpp, as 05 leaves it
   #include "../codegen/JitSymbolTable.h"
   #include <iterator>
   extern "C" void *eco_jit_resolve(uint32_t);
   extern "C" void __eco_jit_resolver();   // assembly; never called from C++
   namespace eco::jit {
   const SymbolEntry kEngineSymbols[] = {
       {"eco_jit_resolve", reinterpret_cast<const void *>(&eco_jit_resolve)},
       {"__eco_jit_resolver", reinterpret_cast<const void *>(&__eco_jit_resolver)},
   };
   const std::size_t kEngineSymbolCount = std::size(kEngineSymbols);
   }
   ```

   No object references either name (the lazy entries reach the resolver through the stub
   block's resolver cell, 05 Design 7), so the group exists so that the table names every entry
   point JIT code reaches, for tools such as 15's crash-report code map. `__eco_jit_resolver`
   starts with `__eco_`, the marker prefix; that is harmless, because the pre-checks leave
   `__eco_` names out and no module declares it. A name must not be in two groups (T1 checks
   that no name of `runtimeSymbolNames()` occurs twice). `forEachEntry` walks the group last, so
   `registerRuntimeSymbols` defines it and `runtimeSymbolNames` lists it.
5. **Session errors.** The capture of step 4 stays, with its mutex: under 05 the reporter runs on
   compile threads. `EcoJIT::linkObject` takes `sessionErrorCount()` before its lookup and, on a
   failure, appends the messages from that mark (`appendSessionErrors(text, mark)`), so the M33g
   line of a failed unit carries what ORC reported for that link and not older messages; `eco-run`
   needs no echo to name what was missing.

### Platforms

| platform | table | process search | kernels |
|---|---|---|---|
| Linux glibc (dev) | generated, ELF | none | plain, lld |
| Linux static musl (release) | same | none (was: musl's failing `dlopen` stub) | plain, lld, `-static` (07 links `eco-run`) |
| macOS arm64 | generated, leading `_` stripped | none | plain, ld64 (**UNVERIFIED**) |
| Windows | generated without `EcoKernel_NativeDriver` | none | plain, lld-link (**UNVERIFIED**) |

## Implementation steps

Every build is a single target, its output in a file under `/tmp/`. Every test binary is run once,
output teed to a file under `/tmp/`, and never two test binaries of the build tree at the same
time. Grep each test output for `FAIL` and read its totals line, not only the exit status. No full
gate (the user starts it). All commands run from `/work`.

### Step 0. Baseline of the suites this plan re-runs

Before any edit (02 has landed), build and record the suites steps 4 and 5 compare against, each
command once, one after the other:

```bash
cmake --build build --target test stress-test 2>&1 | tee /tmp/eco-jit-04-base-build.txt
build/test/test --filter RuntimeSymbolMap 2>&1 | tee /tmp/eco-jit-04-base-unit.txt
build/test/test --filter elm 2>&1 | tee /tmp/eco-jit-04-base-elm.txt
build/test/test --filter eco- 2>&1 | tee /tmp/eco-jit-04-base-eco.txt
build/test/test --filter codegen 2>&1 | tee /tmp/eco-jit-04-base-codegen.txt
build/test/stress-test -n 10 2>&1 | tee /tmp/eco-jit-04-base-stress.txt
```

Record the totals line and the names of failing tests of each file (`grep -n FAIL`). "No new
failure" in steps 4 and 5 means: every test failing there also fails in the matching base file.
Expected today: 0 failures in each.

### Step 1. Generator, libcall list, probe, and the `EcoJitSymbols` library

Files (all new unless marked): `cmake/EcoGenJitSymbols.cmake`, `runtime/src/codegen/JitSymbolTable.h`,
`runtime/src/codegen/JitLibcSymbols.cpp`, `runtime/src/jit/symbols/LibcallProbe.cpp`,
`runtime/src/jit/symbols/CMakeLists.txt`; `runtime/src/codegen/CMakeLists.txt` and the top-level
`CMakeLists.txt` (edited).

1. `runtime/src/codegen/CMakeLists.txt`, right after `find_package(MLIR REQUIRED CONFIG)`
   (line 50, inside `if(NOT ECO_GLIBC_OUTPUT_RUNTIME)`):

   ```cmake
   # llvm-nm of the LLVM tree, for the JIT symbol table, and MLIR's list of LLVM intrinsic ops, for
   # the libcall-probe guard (plans/eco-run-jit-03-symbol-table.md). Both cached, so
   # runtime/src/jit/symbols sees them.
   find_program(ECO_LLVM_NM NAMES llvm-nm HINTS "${LLVM_TOOLS_BINARY_DIR}" NO_DEFAULT_PATH)
   if(NOT ECO_LLVM_NM)
       find_program(ECO_LLVM_NM NAMES llvm-nm REQUIRED)
   endif()
   find_file(ECO_MLIR_INTRINSIC_OPS_INC mlir/Dialect/LLVMIR/LLVMIntrinsicOps.h.inc
             HINTS ${MLIR_INCLUDE_DIRS} NO_DEFAULT_PATH REQUIRED)
   ```

2. `cmake/EcoGenJitSymbols.cmake`:

   ```cmake
   # Writes the JIT symbol table: every defined, global, non-TLS symbol of the given static
   # archives whose name has a JIT prefix, as a C++ array of {name, address}, and the strong ones
   # (not weak) one per line for the weak-shadow check (plans/eco-run-jit-03-symbol-table.md).
   # Thread-local symbols are never written: sub-plan 12 relies on it.
   #
   #   cmake -DNM=<llvm-nm> -DARCHIVE_LIST=<file, one archive path per line> -DOUT=<.cpp>
   #         -DSTRONG_OUT=<.txt> -DOBJECT_FORMAT=<ELF|MACHO|COFF> -P EcoGenJitSymbols.cmake
   cmake_minimum_required(VERSION 3.20)

   foreach(_v NM ARCHIVE_LIST OUT STRONG_OUT OBJECT_FORMAT)
       if(NOT ${_v})
           message(FATAL_ERROR "EcoGenJitSymbols: -D${_v}=... is required")
       endif()
   endforeach()

   set(_prefix_re "^(eco_|elm_|Elm_Kernel_|Eco_Kernel_|Eco_System_|Eco_Runtime_)")
   set(_funcs "")
   set(_data "")
   set(_strong "")
   file(STRINGS "${ARCHIVE_LIST}" _archives)
   foreach(_a IN LISTS _archives)
       if(_a STREQUAL "")
           continue()
       endif()
       execute_process(
           COMMAND "${NM}" --format=sysv --defined-only --extern-only "${_a}"
           OUTPUT_VARIABLE _out ERROR_VARIABLE _err RESULT_VARIABLE _rc)
       if(NOT _rc EQUAL 0)
           message(FATAL_ERROR "EcoGenJitSymbols: ${NM} failed on ${_a}:\n${_err}")
       endif()
       string(REPLACE "\n" ";" _lines "${_out}")
       foreach(_line IN LISTS _lines)
           string(REPLACE "|" ";" _f "${_line}")
           list(LENGTH _f _n)
           if(_n LESS 7)
               continue()          # headers, "Symbols from ..." lines, blank lines
           endif()
           list(GET _f 0 _name)
           list(GET _f 2 _class)
           list(GET _f 3 _type)
           list(GET _f 6 _section)
           string(STRIP "${_name}" _name)
           string(STRIP "${_class}" _class)
           string(STRIP "${_type}" _type)
           string(STRIP "${_section}" _section)
           if(OBJECT_FORMAT STREQUAL "MACHO")
               string(REGEX REPLACE "^_" "" _name "${_name}")
           endif()
           if(NOT _name MATCHES "${_prefix_re}")
               continue()
           endif()
           # TLS: never an absolute address (lld does not reject a non-TLS reference to it).
           if(_type STREQUAL "TLS" OR _section MATCHES "tbss|tdata|__thread_|\\.tls"
              OR _name MATCHES "^eco_tl_")
               continue()
           endif()
           if(_class MATCHES "^[TW]$")
               list(APPEND _funcs "${_name}")
           elseif(_class MATCHES "^[DBRVS]$")
               list(APPEND _data "${_name}")
           else()
               continue()
           endif()
           if(NOT _class MATCHES "^[WV]$")
               list(APPEND _strong "${_name}")
           endif()
       endforeach()
   endforeach()
   list(REMOVE_DUPLICATES _funcs)
   list(REMOVE_DUPLICATES _data)
   list(REMOVE_DUPLICATES _strong)
   list(SORT _funcs)
   list(SORT _data)
   list(SORT _strong)
   list(LENGTH _funcs _nf)
   list(LENGTH _data _nd)
   math(EXPR _total "${_nf} + ${_nd}")
   if(_total LESS 800)
       message(FATAL_ERROR "EcoGenJitSymbols: only ${_total} symbols from ${ARCHIVE_LIST}; "
                           "is ${NM} llvm-nm, and are the archives built?")
   endif()

   set(_c "// Generated by cmake/EcoGenJitSymbols.cmake. Do not edit.\n")
   string(APPEND _c "// ${_nf} functions and ${_nd} data symbols of the runtime and kernel archives.\n\n")
   string(APPEND _c "#include \"JitSymbolTable.h\"\n\nextern \"C\" {\n")
   foreach(_s IN LISTS _funcs)
       string(APPEND _c "void ${_s}();\n")
   endforeach()
   foreach(_s IN LISTS _data)
       string(APPEND _c "extern char ${_s};\n")
   endforeach()
   string(APPEND _c "}\n\nnamespace eco::jit {\nconst SymbolEntry kArchiveSymbols[] = {\n")
   foreach(_s IN LISTS _funcs)
       string(APPEND _c "    {\"${_s}\", reinterpret_cast<const void *>(&${_s})},\n")
   endforeach()
   foreach(_s IN LISTS _data)
       string(APPEND _c "    {\"${_s}\", static_cast<const void *>(&${_s})},\n")
   endforeach()
   string(APPEND _c "};\nconst std::size_t kArchiveSymbolCount = ${_total};\n} // namespace eco::jit\n")

   string(JOIN "\n" _strong_text ${_strong})
   # Written through a temporary and copy_if_different, so an unchanged table recompiles nothing.
   file(WRITE "${OUT}.tmp" "${_c}")
   execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${OUT}.tmp" "${OUT}")
   file(REMOVE "${OUT}.tmp")
   file(WRITE "${STRONG_OUT}.tmp" "${_strong_text}\n")
   execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${STRONG_OUT}.tmp" "${STRONG_OUT}")
   file(REMOVE "${STRONG_OUT}.tmp")
   message(STATUS "EcoGenJitSymbols: ${_total} symbols -> ${OUT}")
   ```

3. `runtime/src/codegen/JitSymbolTable.h`: as in "Design".

4. `runtime/src/codegen/JitLibcSymbols.cpp` (compiled and run in spike 4 on Linux):

   ```cpp
   // The libc and libm functions LLVM's code generator may call on its own from JIT code, for an
   // intrinsic such as llvm.sin or llvm.memcpy (plans/eco-run-jit-03-symbol-table.md, "Libcalls").
   // Not generated: they are LLVM's choice, not eco's, and taking their addresses needs the real
   // prototypes. eco-jit-libcall-probe checks at build time that this list covers what LLVM emits.
   #if !defined(_GNU_SOURCE) && !defined(_WIN32)
   #define _GNU_SOURCE 1   // sincos, exp10 (glibc and musl declare them only with it)
   #endif
   #include "JitSymbolTable.h"

   #include <math.h>
   #include <string.h>
   #if !defined(_WIN32)
   #include <strings.h>   // bcmp, bzero
   #endif

   #if defined(_WIN32)
   extern "C" void __chkstk();   // the stack probe of frames over 4 KiB
   #endif

   namespace {
   using D1 = double (*)(double);
   using D2 = double (*)(double, double);
   } // namespace

   namespace eco::jit {

   #define ECO_LIBCALL(name, ptr) {#name, reinterpret_cast<const void *>(ptr)}

   const SymbolEntry kLibcSymbols[] = {
       ECO_LIBCALL(memcpy, &::memcpy),
       ECO_LIBCALL(memmove, &::memmove),
       ECO_LIBCALL(memset, &::memset),
       ECO_LIBCALL(memcmp, &::memcmp),
       ECO_LIBCALL(sin, static_cast<D1>(&::sin)),
       ECO_LIBCALL(cos, static_cast<D1>(&::cos)),
       ECO_LIBCALL(tan, static_cast<D1>(&::tan)),
       ECO_LIBCALL(acos, static_cast<D1>(&::acos)),
       ECO_LIBCALL(asin, static_cast<D1>(&::asin)),
       ECO_LIBCALL(atan, static_cast<D1>(&::atan)),
       ECO_LIBCALL(atan2, static_cast<D2>(&::atan2)),
       ECO_LIBCALL(pow, static_cast<D2>(&::pow)),
       ECO_LIBCALL(exp, static_cast<D1>(&::exp)),
       ECO_LIBCALL(exp2, static_cast<D1>(&::exp2)),
       ECO_LIBCALL(log, static_cast<D1>(&::log)),
       ECO_LIBCALL(log2, static_cast<D1>(&::log2)),
       ECO_LIBCALL(log10, static_cast<D1>(&::log10)),
       ECO_LIBCALL(floor, static_cast<D1>(&::floor)),
       ECO_LIBCALL(ceil, static_cast<D1>(&::ceil)),
       ECO_LIBCALL(trunc, static_cast<D1>(&::trunc)),
       ECO_LIBCALL(round, static_cast<D1>(&::round)),
       ECO_LIBCALL(rint, static_cast<D1>(&::rint)),
       ECO_LIBCALL(nearbyint, static_cast<D1>(&::nearbyint)),
       ECO_LIBCALL(fmod, static_cast<D2>(&::fmod)),
       ECO_LIBCALL(sqrt, static_cast<D1>(&::sqrt)),
       ECO_LIBCALL(fmin, static_cast<D2>(&::fmin)),
       ECO_LIBCALL(fmax, static_cast<D2>(&::fmax)),
       ECO_LIBCALL(ldexp, static_cast<double (*)(double, int)>(&::ldexp)),
   #if defined(__linux__)
       ECO_LIBCALL(sincos, static_cast<void (*)(double, double *, double *)>(&::sincos)),
       ECO_LIBCALL(exp10, static_cast<D1>(&::exp10)),
       ECO_LIBCALL(bcmp, &::bcmp),
   #elif defined(__APPLE__)
       ECO_LIBCALL(__sincos_stret, &::__sincos_stret),
       ECO_LIBCALL(__exp10, static_cast<D1>(&::__exp10)),
       ECO_LIBCALL(bzero, &::bzero),
       ECO_LIBCALL(memset_pattern16, &::memset_pattern16),
   #elif defined(_WIN32)
       ECO_LIBCALL(__chkstk, &::__chkstk),
   #endif
   };

   #undef ECO_LIBCALL

   const std::size_t kLibcSymbolCount = sizeof(kLibcSymbols) / sizeof(kLibcSymbols[0]);

   } // namespace eco::jit
   ```

5. `runtime/src/jit/symbols/LibcallProbe.cpp`: the complete source is Appendix B (compiled and
   run in spike 4, and again in the final pass against `/opt/llvm-mlir`: 32 configurations,
   `all listed`, exit 0). Its parts:

   - The header comment: what it checks, that it runs at build time, exit 0 = covered, 1 = a
     libcall is missing or the probe failed; and that `check-jit-libcall-probe.sh` checks its
     `; probe-op:` lines.
   - `const char *kProbeIR`: the LLVM IR of `probe/probe.ll`. It opens with one comment line per
     intrinsic op, in the form the guard reads:

     ```llvm
     ; probe-op: SinOp llvm.sin
     ; probe-op: CosOp llvm.cos
     ; probe-op: PowOp llvm.pow
     ; probe-op: LogOp llvm.log
     ; probe-op: FFloorOp llvm.floor
     ; probe-op: FCeilOp llvm.ceil
     ; probe-op: SqrtOp llvm.sqrt
     ; probe-op: FAbsOp llvm.fabs
     ; probe-op: CtPopOp llvm.ctpop
     ; probe-op: MemcpyOp llvm.memcpy
     ; probe-op: MemsetOp llvm.memset
     ; probe-op: ByteSwapOp llvm.bswap
     ; probe-op: MaximumOp llvm.maximum
     ; probe-op: MinimumOp llvm.minimum
     ; probe-op: PtrMaskOp llvm.ptrmask
     ; probe-op: NoAliasScopeDeclOp - (emits no machine code)
     ```

     followed by one external function per pattern: `probe_sin`, `probe_cos`, `probe_tan` (sin
     and cos of one argument, divided), `probe_pow`, `probe_pow2` (`pow(2.0, y)`), `probe_pow10`,
     `probe_powhalf` (`pow(x, 0.5)`), `probe_log`, `probe_floor`, `probe_ceil`, `probe_sqrt`,
     `probe_fabs`, `probe_max`, `probe_min` (`llvm.maximum`/`minimum.f64`), `probe_ctpop` (i64
     and i32), `probe_bswap`, `probe_ptrmask`, `probe_memcpy` (variable size), `probe_memcpy_big`
     (65536), `probe_memset`, `probe_memset_big`, `probe_copy_loop` (an i64 copy loop, for loop
     idiom), and the `declare`s.
   - `configs()`: triples and CPUs as in "Libcalls", plus `llvm::sys::getHostCPUName()`, × levels
     0-3.
   - `undefinedSymbols(config)`: `llvm::parseAssemblyString(kProbeIR, ...)`;
     `TargetRegistry::lookupTarget(triple)`; `createTargetMachine(triple, cpu, "",
     TargetOptions(), Reloc::PIC_, std::nullopt, CodeGenOptLevel{None,Less,Default,Aggressive}[level])`;
     set the module's triple and data layout; run `PassBuilder(tm).buildO0DefaultPipeline(O0)` at
     level 0, else `buildPerModuleDefaultPipeline(O1|O2|O3)`; emit an object with
     `addPassesToEmitFile(legacy PM, raw_svector_ostream, nullptr, CodeGenFileType::ObjectFile)`;
     `object::ObjectFile::createObjectFile` and collect every `SF_Undefined` symbol name (one
     leading `_` stripped on Mach-O).
   - `main`: `InitializeNativeTarget()`, `InitializeNativeTargetAsmPrinter()`; the set of
     `kLibcSymbols` names; for each configuration, every undefined symbol not in the set is
     recorded with the configuration. On success it prints

     ```
     eco-jit-libcall-probe: 32 configurations, libcalls seen: ceil cos exp2 floor log memcpy memset pow sin sincos; all listed
     ```

     and exits 0. On a missing libcall it prints, and exits 1:

     ```
     eco-jit-libcall-probe: LLVM emits calls to functions missing from runtime/src/codegen/JitLibcSymbols.cpp:
       exp2 (24 configurations, first: x86_64-unknown-linux-gnu x86-64 O1)
       sincos (12 configurations, first: x86_64-unknown-linux-gnu x86-64 O1)
     ```

     If the IR does not parse or a target machine cannot be made, it prints
     `eco-jit-libcall-probe: <triple> <cpu> O<n>: <message>` and exits 1.

6. `runtime/src/codegen/CMakeLists.txt`, after the `EcoRunner` block: after the
   `if(ECO_STATIC) target_link_libraries(obj.EcoRunner PRIVATE libcurl_static) ... endif()` that
   follows `target_link_libraries(EcoRunner PUBLIC eco::llvm_libunwind)`, and before the line
   `endif() # NOT ECO_GLIBC_OUTPUT_RUNTIME — MLIR dialects/passes/tools half` (lines 612 and 614
   before 02). The directory's `include_directories(${LLVM_INCLUDE_DIRS})` and
   `include_directories(${CMAKE_CURRENT_SOURCE_DIR})` give the probe the LLVM headers and
   `JitSymbolTable.h`; it needs no `-fno-rtti` (it derives from no LLVM class; checked by the
   final-pass build):

   ```cmake
   # The JIT libcall probe (plans/eco-run-jit-03-symbol-table.md, M18 (b)): compiles a module that
   # uses every intrinsic the lowering creates, for every triple, CPU and level a JIT host may use,
   # and fails if an emitted call is missing from JitLibcSymbols.cpp. Run at build time by
   # runtime/src/jit/symbols before EcoJitSymbols.
   add_executable(eco-jit-libcall-probe
       ${CMAKE_SOURCE_DIR}/runtime/src/jit/symbols/LibcallProbe.cpp
       ${CMAKE_CURRENT_SOURCE_DIR}/JitLibcSymbols.cpp)
   target_compile_features(eco-jit-libcall-probe PRIVATE cxx_std_20)
   target_link_libraries(eco-jit-libcall-probe PRIVATE
       LLVMSupport LLVMCore LLVMAsmParser LLVMTarget LLVMPasses LLVMCodeGen LLVMAsmPrinter
       LLVMMC LLVMObject LLVM${LLVM_NATIVE_ARCH}CodeGen LLVM${LLVM_NATIVE_ARCH}AsmParser
       LLVM${LLVM_NATIVE_ARCH}Desc LLVM${LLVM_NATIVE_ARCH}Info)
   ```

7. `runtime/src/jit/symbols/CMakeLists.txt`:

   ```cmake
   # The JIT symbol table (plans/eco-run-jit-03-symbol-table.md): every runtime and kernel archive
   # symbol JIT code may call, generated from the archives, plus the libcall list. Added after the
   # kernel directories so every kernel target exists here. A JIT host links EcoJitSymbols and
   # nothing else for symbols.
   set(_archives EcoRuntimeStatic)
   foreach(mod ${ECO_ELM_KERNEL_MODS})
       list(APPEND _archives ElmKernel_${mod})
   endforeach()
   foreach(mod ${ECO_KERNEL_MODS})
       # Windows: no weak eco_native_* stand-ins link there (eco_native_stub.cpp is POSIX-only).
       if(WIN32 AND mod STREQUAL "NativeDriver")
           continue()
       endif()
       list(APPEND _archives EcoKernel_${mod})
   endforeach()
   foreach(mod ${ECO_SYSTEM_MODS})
       if(TARGET EcoSystem_${mod})
           list(APPEND _archives EcoSystem_${mod})
       endif()
   endforeach()
   foreach(mod ${ECO_EXPERIMENTAL_MODS})
       if(TARGET EcoExperimental_${mod})
           list(APPEND _archives EcoExperimental_${mod})
       endif()
   endforeach()

   set(_files "")
   foreach(t ${_archives})
       list(APPEND _files "$<TARGET_FILE:${t}>")
   endforeach()
   string(JOIN "\n" _list_content ${_files})
   set(_list "${CMAKE_CURRENT_BINARY_DIR}/jit-symbol-archives.txt")
   file(GENERATE OUTPUT "${_list}" CONTENT "${_list_content}\n")

   if(APPLE)
       set(_fmt MACHO)
   elseif(WIN32)
       set(_fmt COFF)
   else()
       set(_fmt ELF)
   endif()

   set(_out "${CMAKE_CURRENT_BINARY_DIR}/EcoJitArchiveSymbols.cpp")
   set(ECO_JIT_STRONG_SYMBOLS "${CMAKE_CURRENT_BINARY_DIR}/jit-symbols-strong.txt")
   add_custom_command(
       OUTPUT "${_out}" "${ECO_JIT_STRONG_SYMBOLS}"
       COMMAND "${CMAKE_COMMAND}" "-DNM=${ECO_LLVM_NM}" "-DARCHIVE_LIST=${_list}"
               "-DOUT=${_out}" "-DSTRONG_OUT=${ECO_JIT_STRONG_SYMBOLS}" "-DOBJECT_FORMAT=${_fmt}"
               -P "${CMAKE_SOURCE_DIR}/cmake/EcoGenJitSymbols.cmake"
       DEPENDS ${_archives} "${CMAKE_SOURCE_DIR}/cmake/EcoGenJitSymbols.cmake" "${_list}"
       COMMENT "Generating the JIT symbol table from the runtime and kernel archives"
       VERBATIM)

   # The libcall probe, run whenever it or the libcall list is rebuilt.
   set(_probe_ok "${CMAKE_CURRENT_BINARY_DIR}/jit-libcall-probe.ok")
   add_custom_command(
       OUTPUT "${_probe_ok}"
       COMMAND eco-jit-libcall-probe
       COMMAND "${CMAKE_COMMAND}" -E touch "${_probe_ok}"
       DEPENDS eco-jit-libcall-probe
       COMMENT "Checking the JIT libcall list against what LLVM emits"
       VERBATIM)
   add_custom_target(eco-jit-libcall-probe-run DEPENDS "${_probe_ok}")

   add_library(EcoJitSymbols STATIC
       "${_out}"
       "${CMAKE_SOURCE_DIR}/runtime/src/codegen/JitLibcSymbols.cpp")
   add_dependencies(EcoJitSymbols eco-jit-libcall-probe-run)
   target_include_directories(EcoJitSymbols PUBLIC "${CMAKE_SOURCE_DIR}/runtime/src/codegen")
   target_compile_features(EcoJitSymbols PRIVATE cxx_std_20)
   # Every kernel archive, so a host linking the table gets the members it names and their own
   # dependencies. Not EcoRuntimeStatic: ecoc and EcoRunner compile the runtime sources
   # themselves, and eco-run links EcoRuntimeStatic directly. No archive group: every JIT host
   # links with lld, ld64 or lld-link.
   if(WIN32)
       target_link_libraries(EcoJitSymbols PUBLIC ElmKernel EcoSystem EcoExperimental
           EcoKernel_MVar EcoKernel_Hash EcoKernel_GC EcoKernel_Crash)
   else()
       target_link_libraries(EcoJitSymbols PUBLIC ElmKernel EcoKernel EcoSystem EcoExperimental)
   endif()
   ```

8. Top-level `CMakeLists.txt`, inside `if(NOT ECO_FRONTEND_ONLY)`, after
   `add_subdirectory(experimental-kernel)` (line 684):

   ```cmake
       # The JIT symbol table, generated from the archives above
       # (plans/eco-run-jit-03-symbol-table.md).
       if(NOT ECO_GLIBC_OUTPUT_RUNTIME)
           add_subdirectory(runtime/src/jit/symbols)
       endif()
   ```

Check: `cmake --preset build` (a new directory is a configure input), then
`cmake --build build --target EcoJitSymbols 2>&1 | tee /tmp/eco-jit-04-step1.txt`. Expected:

- the probe line `eco-jit-libcall-probe: 32 configurations, libcalls seen: ... all listed` (32
  on this host: 2 triples × 4 CPUs × 4 levels);
- `EcoGenJitSymbols: N symbols` with N at least 930 (929 on 2026-12-14 before 02; 02 adds
  `eco_set_guest_argv` to `EcoRuntimeStatic`). Final pass: the script of item 2, run by hand
  with `cmake -P` over the 45 archives of `/work/build`, printed 929;
- in `build/runtime/src/jit/symbols/EcoJitArchiveSymbols.cpp`: `grep -c eco_tl_` is 0,
  `grep -c '"Eco_Kernel_WebSocket_'` is 11, `grep -c '"Eco_Kernel_Socket_'` is 17,
  `grep -c '"eco_set_guest_argv"'` is 1;
- `build/runtime/src/jit/symbols/jit-symbols-strong.txt` has N minus the weak entries lines
  (the weak entries are the 115 embedding functions today; 814 lines on 2026-12-14) and contains
  `Eco_Kernel_register_all_gc_roots`.

Nothing links the library yet, so the tree builds as before.

### Step 2. `RuntimeSymbols` on the table; hosts link it; the host checks

Files: `runtime/src/codegen/RuntimeSymbols.{h,cpp}`, `runtime/src/codegen/ecoc.cpp`,
`runtime/src/codegen/CMakeLists.txt`, `test/CMakeLists.txt`, `cmake/CheckJitWeakShadow.cmake`
(new), `test/scripts/check-jit-libcall-probe.sh` (new), `runtime/src/jit/symbols/CMakeLists.txt`,
top-level `CMakeLists.txt`.

1. Replace `RuntimeSymbols.cpp` with the version in "Design" (the hand table, the
   `KernelExports.h`, `RuntimeExports.h`, `PermanentSpace.hpp`, `ValueHash.hpp`,
   `ElmBytesRuntime.h`, `SelfExecutorProcessControl.h` and `DataLayout.h` includes, `<cmath>` and
   `using namespace mlir;` go). In `RuntimeSymbols.h`:
   - rewrite the header comment (`:3-17`): the names are generated from the runtime and kernel
     archives (`cmake/EcoGenJitSymbols.cmake`, every symbol with a JIT prefix) plus the libcall
     list (`JitLibcSymbols.cpp`); nothing else is searched; a module that calls a name outside
     both fails in `registerRuntimeSymbols`, naming it. Keep the `__eco_alloc_inline` sentence;
   - the comment of `registerRuntimeSymbols` gains: "Returns an error that names them, and
     defines nothing, if the engine's module uses names that neither list has (`EcoJIT`'s
     pre-check)."
   - the comment of `runtimeSymbolNames`: "every name `registerRuntimeSymbols` defines,
     unmangled: the generated archive table, then the libcall list, then the lazy engine's own
     group (`kEngineSymbols`, empty until sub-plan 05)".

   Add `kEngineSymbols` / `kEngineSymbolCount` to `JitSymbolTable.h` and create
   `runtime/src/jit/JitEngineSymbols.cpp` with the empty group, both as in "Design", "What
   `RuntimeSymbols` looks like afterwards". In `runtime/src/codegen/CMakeLists.txt` add
   `../jit/JitEngineSymbols.cpp` on the line after `RuntimeSymbols.cpp` in both source lists that
   have it: `add_llvm_executable(ecoc` (`:410`) and `add_mlir_library(EcoRunner` (`:525`)
   (verified 2026-12-15: those are the only two). Every target that compiles
   `RuntimeSymbols.cpp` must compile `JitEngineSymbols.cpp` too, since `forEachEntry` references
   the group; 05's step 3 moves both into its `EcoProgramLoader` library together.
2. `ecoc`:
   - `target_link_libraries(ecoc PRIVATE ...)` (`runtime/src/codegen/CMakeLists.txt:477`) gains
     `EcoJitSymbols`.
   - On non-Windows, `target_sources(ecoc PRIVATE
     $<$<NOT:$<PLATFORM_ID:Windows>>:${CMAKE_CURRENT_SOURCE_DIR}/eco_native_stub.cpp>)`
     (`EcoKernel_NativeDriver` now comes in through the table).
   - `ecoc.cpp`: delete the comment block that starts `// Registers the Eco kernel's GC roots;
     here, does nothing.` and the weak empty definition after it,
     `extern "C" __attribute__((weak)) void Eco_Kernel_register_all_gc_roots() {}` (lines
     107-113 before 02; 02 step 4 keeps them). This is the trap of "Linking": `ecoc` now links
     `EcoKernel_MVar` through the table. Put in their place:

     ```cpp
     // Registers the eco/kernel GC roots (MVar, then the Order hook). Defined in EcoKernel_MVar,
     // which the JIT symbol table links in (plans/eco-run-jit-03-symbol-table.md).
     extern "C" void Eco_Kernel_register_all_gc_roots();
     ```

   - In 02's `registerKernelRootsForEcoc` (02 step 4), replace

     ```cpp
         if (Eco_Kernel_register_all_gc_roots)
             Eco_Kernel_register_all_gc_roots();
     ```

     with the unconditional call `Eco_Kernel_register_all_gc_roots();` (the address of a
     non-weak declaration is never null; clang warns on the test), and change its comment from
     "the (here empty) aggregate hook" to "the eco/kernel aggregate hook". The Order hook's weak
     declaration and its null test stay.
3. `EcoRunner`: after `target_link_libraries(EcoRunner PUBLIC eco::llvm_libunwind)`
   (`runtime/src/codegen/CMakeLists.txt:603`), add
   `target_link_libraries(EcoRunner PUBLIC EcoJitSymbols)`, so `test` and `stress-test` get it.
4. `stress-test` (its `add_executable(stress-test` call, `test/CMakeLists.txt:378-381` before 02): add
   `${CMAKE_SOURCE_DIR}/runtime/src/codegen/eco_native_stub.cpp` to its sources.
5. `cmake/CheckJitWeakShadow.cmake` (new):

   ```cmake
   # Fails if a JIT host has a weak definition of a name that a runtime or kernel archive defines
   # strongly: the table's reference is then satisfied by the weak stand-in and the linker never
   # fetches the archive member for it (plans/eco-run-jit-03-symbol-table.md, "Linking").
   #
   #   cmake -DNM=<llvm-nm> -DSTRONG=<jit-symbols-strong.txt> -DHOSTS=<path|path|...>
   #         -DOBJECT_FORMAT=<ELF|MACHO|COFF> -P CheckJitWeakShadow.cmake
   # A host that is not built is skipped.
   cmake_minimum_required(VERSION 3.20)
   file(STRINGS "${STRONG}" _strong)
   string(REPLACE "|" ";" _hosts "${HOSTS}")
   set(_bad "")
   foreach(_h IN LISTS _hosts)
       if(NOT EXISTS "${_h}")
           message(STATUS "CheckJitWeakShadow: ${_h} not built, skipped")
           continue()
       endif()
       execute_process(COMMAND "${NM}" --defined-only --extern-only --format=posix "${_h}"
                       OUTPUT_VARIABLE _out RESULT_VARIABLE _rc)
       if(NOT _rc EQUAL 0)
           message(FATAL_ERROR "CheckJitWeakShadow: ${NM} failed on ${_h}")
       endif()
       string(REPLACE "\n" ";" _lines "${_out}")
       set(_n 0)
       foreach(_line IN LISTS _lines)
           if(NOT _line MATCHES "^_?(eco_|elm_|Elm_Kernel_|Eco_Kernel_|Eco_System_|Eco_Runtime_)[^ ]* [WV] ")
               continue()
           endif()
           string(REGEX REPLACE " .*" "" _name "${_line}")
           if(OBJECT_FORMAT STREQUAL "MACHO")
               string(REGEX REPLACE "^_" "" _name "${_name}")
           endif()
           if(_name IN_LIST _strong)
               list(APPEND _bad "${_h}: ${_name}")
               math(EXPR _n "${_n} + 1")
           endif()
       endforeach()
       message(STATUS "CheckJitWeakShadow: ${_h}: ${_n} shadowed")
   endforeach()
   if(_bad)
       list(JOIN _bad "\n  " _text)
       message(FATAL_ERROR "CheckJitWeakShadow: weak definitions shadow the runtime/kernel archives' "
           "strong ones (delete the weak stand-in, or link the archive member):\n  ${_text}")
   endif()
   ```

6. `test/scripts/check-jit-libcall-probe.sh` (new; run in spike 5):

   ```sh
   #!/bin/sh
   # Every LLVM intrinsic op the lowering creates is covered by the JIT libcall probe
   # (runtime/src/jit/symbols/LibcallProbe.cpp; plans/eco-run-jit-03-symbol-table.md, M18 (b)).
   #
   # The intrinsic ops are the classes of MLIR's LLVMIntrinsicOps.h.inc; the ops the lowering creates
   # are the `LLVM::<Name>Op` references under runtime/src/codegen. Each one in both sets needs a line
   # `; probe-op: <Name>Op <intrinsic>` in the probe, and <intrinsic> must be called in the probe IR
   # (`-` for an intrinsic that emits no machine code).
   #
   # Usage: check-jit-libcall-probe.sh <repo-root> <path of mlir/Dialect/LLVMIR/LLVMIntrinsicOps.h.inc>
   # Exit 0 = covered, 1 = an op is not covered, 2 = bad arguments.
   root=$1
   inc=$2
   probe=${ECO_LIBCALL_PROBE:-$root/runtime/src/jit/symbols/LibcallProbe.cpp}
   [ -f "$inc" ] || { echo "check-jit-libcall-probe: no intrinsic op header '$inc'"; exit 2; }
   [ -f "$probe" ] || { echo "check-jit-libcall-probe: no probe '$probe'"; exit 2; }
   tmp=$(mktemp -d "${TMPDIR:-/tmp}/check-jit-libcall-probe.XXXXXX") || exit 2
   trap 'rm -rf "$tmp"' EXIT
   sed -n 's/^class \([A-Za-z0-9]*Op\) : public ::mlir::Op<.*/\1/p' "$inc" | sort -u > "$tmp/intrinsic"
   find "$root/runtime/src/codegen" \( -name '*.cpp' -o -name '*.h' -o -name '*.hpp' \) -exec \
       grep -ohE 'LLVM::[A-Z][A-Za-z0-9]*Op([^A-Za-z0-9_]|$)' {} + |
       sed -E 's/^LLVM::([A-Za-z0-9]*Op).*/\1/' | sort -u > "$tmp/used"
   comm -12 "$tmp/intrinsic" "$tmp/used" > "$tmp/needed"
   sed -n 's/^; probe-op: \([A-Za-z0-9]*Op\) .*/\1/p' "$probe" | sort -u > "$tmp/covered"
   found=0
   for op in $(comm -23 "$tmp/needed" "$tmp/covered"); do
       echo "check-jit-libcall-probe: the lowering creates LLVM::$op, which $probe does not cover;"
       echo "  add '; probe-op: $op <intrinsic>' and a call of <intrinsic> to its probe IR"
       found=1
   done
   for intr in $(sed -n 's/^; probe-op: [A-Za-z0-9]*Op \(llvm\.[A-Za-z0-9.]*\).*/\1/p' "$probe"); do
       if ! grep -q "call .*@$intr[.(]" "$probe"; then
           echo "check-jit-libcall-probe: $probe lists $intr but its probe IR never calls it"
           found=1
       fi
   done
   [ $found = 0 ] && echo "check-jit-libcall-probe: $(wc -l < "$tmp/needed" | tr -d ' ') intrinsic ops, all probed"
   exit $found
   ```

7. `runtime/src/jit/symbols/CMakeLists.txt`, at the end:

   ```cmake
   # Checks over the built JIT hosts and the probe (plans/eco-run-jit-03-symbol-table.md): no weak
   # definition in a host shadows an archive symbol, and the probe covers every intrinsic the
   # lowering creates. Builds nothing itself; run by `check` and `full` after `test` is built.
   set(_hosts "")
   foreach(t ecoc test stress-test)
       if(TARGET ${t})
           list(APPEND _hosts "$<TARGET_FILE:${t}>")
       endif()
   endforeach()
   string(JOIN "|" _hosts_arg ${_hosts})
   add_custom_target(check-jit-symbols
       COMMAND "${CMAKE_COMMAND}" "-DNM=${ECO_LLVM_NM}" "-DSTRONG=${ECO_JIT_STRONG_SYMBOLS}"
               "-DHOSTS=${_hosts_arg}" "-DOBJECT_FORMAT=${_fmt}"
               -P "${CMAKE_SOURCE_DIR}/cmake/CheckJitWeakShadow.cmake"
       COMMAND sh "${CMAKE_SOURCE_DIR}/test/scripts/check-jit-libcall-probe.sh"
               "${CMAKE_SOURCE_DIR}" "${ECO_MLIR_INTRINSIC_OPS_INC}"
       DEPENDS "${ECO_JIT_STRONG_SYMBOLS}"
       COMMENT "Checking the JIT hosts' symbols and the libcall probe's coverage"
       VERBATIM)
   ```

   07 adds `eco-run` to the `foreach` list.
8. Top-level `CMakeLists.txt`: in `add_custom_target(check` (line 1690), right after its
   `COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target test` (line 1728), and in
   `add_custom_target(full` (line 1814), right after its `COMMAND ${CMAKE_COMMAND} --build
   ${CMAKE_BINARY_DIR} --target test eco-system-core-test eco-system-examples` (line 1853), add

   ```cmake
       # The JIT hosts' symbols and the libcall probe's coverage (plans/eco-run-jit-03-symbol-table.md).
       COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target check-jit-symbols
   ```

`ENABLE_EXPORTS` and the kernel whole-archive lines in `test/CMakeLists.txt` stay for this step
(the process search still exists, so nothing can regress yet).

Check, in order, each once:

1. `cmake --preset build` (new files), then
   `cmake --build build --target ecoc test stress-test 2>&1 | tee /tmp/eco-jit-04-step2.txt`: links
   with no undefined symbol and no new warning from `ecoc.cpp`.
2. `nm build/runtime/src/codegen/ecoc | grep -c ' T Eco_Kernel_Socket_'`: 17 (it was 0), and
   `nm build/runtime/src/codegen/ecoc | grep ' Eco_Kernel_register_all_gc_roots$'` shows `T`.
3. `cmake --build build --target check-jit-symbols 2>&1 | tee /tmp/eco-jit-04-step2-check.txt`:
   `CheckJitWeakShadow: ...ecoc: 0 shadowed`, the same for `test` and `stress-test`, and
   `check-jit-libcall-probe: 16 intrinsic ops, all probed`. (Before item 2's `ecoc.cpp` edit it
   would report `ecoc: Eco_Kernel_register_all_gc_roots`; the step leaves that state behind.)
4. `build/test/test --filter RuntimeSymbolMap 2>&1 | tee /tmp/eco-jit-04-step2-test.txt`: the
   existing case passes.
5. `nm -C build/runtime/src/codegen/ecoc | grep 'eco::jit::kEngineSymbol'` lists both
   `kEngineSymbols` and `kEngineSymbolCount` (the group is linked into the host, empty).

If item 1 fails with an undefined runtime symbol from a kernel archive (a runtime source that
`EcoRuntimeStatic` compiles but `ecoc` or `EcoRunner` does not), add that source to the list of
the target that lacks it (the three lists are identical on 2026-12-15, including 02's
`ProgramStart.cpp`); see "Risks".

### Step 3. Tests that fail today (expose first)

File: `test/codegen/RuntimeSymbolMapTest.cpp` (already in `test/CMakeLists.txt:146`; the suite
`RuntimeSymbolMap` is created at `test/main.cpp:1289-1290`, which needs no change). Each new
function goes into the file's anonymous namespace and is added in
`registerRuntimeSymbolMapTests` (end of the file) as
`suite.add(Testing::TestCase("RuntimeSymbolMap: <what it checks>", <function>));`, as the
existing case is. Code, includes and the shared helper in "Tests".

- T1 `testTableCoversEveryJitPrefixGroup`: passes from step 2 on.
- T2 `testLibcallsResolveFromTable`: passes from step 2 on (the libcalls are in the table), but
  the process search could still mask a gap until step 4 removes it.
- T3a `testUnresolvedNameNamedByRegister`: **fails today** (`registerRuntimeSymbols` succeeds).
- T3b `testUnresolvedNameNamedByLookup`: **fails today** (the lookup error lacks the name).

Check: `cmake --build build --target test 2>&1 | tee /tmp/eco-jit-04-step3-build.txt`, then
`build/test/test --filter RuntimeSymbolMap 2>&1 | tee /tmp/eco-jit-04-step3.txt`: T1 and T2 and the
existing case pass; T3a and T3b fail with their assertion messages. That is the expected state
at the end of this step: the tree builds, and the two failures are the exposed defects.

### Step 4. `EcoJIT`: no process search, named failures, public `initialize`, the pre-check

Files: `runtime/src/jit/EcoJIT.{h,cpp}`, new `runtime/src/jit/JitExternalNames.h`,
`runtime/src/codegen/EcoRunner.cpp`, `test/codegen/RuntimeSymbolMapTest.cpp`.

1. Builder (`EcoJIT.cpp:423-427`) gains:

   ```cpp
   // No process search (plans/eco-run-jit-03-symbol-table.md): LLJIT's native platform needs a
   // "process symbols" library, so it gets an empty one; registerRuntimeSymbols defines every name
   // JIT code may call in the main library.
   .setProcessSymbolsJITDylibSetup([](LLJIT &J) -> Expected<JITDylibSP> {
       return &J.getExecutionSession().createBareJITDylib("<eco: no process symbols>");
   })
   ```

2. Delete `EcoJIT.cpp:443-447` (the `auto generator = DynamicLibrarySearchGenerator::...` block
   and the `addGenerator` call). Keep `#include "llvm/ExecutionEngine/Orc/ExecutionUtils.h"`
   (`EcoJIT.cpp:23`): it is one of the headers that bring `absoluteSymbols`, which
   `registerSymbols` uses; add `#include "llvm/ExecutionEngine/Orc/AbsoluteSymbols.h"` beside it.
3. `EcoJIT.h`: add `#include "llvm/Support/raw_ostream.h"`, `<mutex>` and `<string>` to its
   includes (it has `<functional>`, `<memory>`, `<optional>`, `<vector>` today). Public:

   ```cpp
   // Runs the module's initializers if they have not run yet. Returns an error if they cannot be
   // compiled or linked, for example because a name they call is not defined; the message
   // includes every error ORC reported for this engine (see `lookup`). Calling it again after a
   // success does nothing.
   llvm::Error initialize();

   // From now on, also writes each error ORC reports for this engine to `os`, at once, as
   // `<prefix>JIT session error: <message>`. For failures no call returns, such as a link
   // failure on a materialization thread after the guest has started. `os` must outlive the
   // engine.
   void echoSessionErrors(std::string prefix, llvm::raw_ostream &os = llvm::errs());
   ```

   After the class, in namespace `eco` (new free function; `mlir::Operation` is already
   forward-declared in `EcoJIT.h`, `<string>` is added above):

   ```cpp
   // The names the LLVM-dialect module `module` uses but does not define: each llvm.func without
   // a body and each llvm.mlir.global without an initializer that an operation of the module
   // references, except LLVM intrinsics ("llvm." names), the backend's markers ("__eco_" names,
   // expanded before code generation), extern_weak declarations and thread-local globals
   // (sub-plan 12). Sorted, each name once. The JIT symbol table must define every one: this
   // engine checks them in `registerSymbols`; the lazy engine (sub-plan 05) checks them before
   // `main`, although it lowers most code later (plans/eco-run-jit-03-symbol-table.md).
   std::vector<std::string> externalDeclarationNames(mlir::Operation *module);
   ```

   Remove the private `void initialize();`. Private members, anywhere after `jit_` is fine
   (`~EcoJIT` resets `jit_` in its body):

   ```cpp
   // Every error ORC reported for this engine's session, as "JIT session error: <message>",
   // in order; kept for the engine's lifetime. Appended by the session's error reporter, which
   // may run on any thread that materializes code, so guarded by `sessionErrorsMutex_`.
   mutable std::mutex sessionErrorsMutex_;
   std::vector<std::string> sessionErrors_;
   // Where `echoSessionErrors` writes, and its prefix; null until it is called.
   llvm::raw_ostream *sessionErrorEcho_ = nullptr;
   std::string sessionErrorEchoPrefix_;
   // The names the module uses but does not define (see `create`), checked by `registerSymbols`.
   std::vector<std::string> externalNames_;
   // The mangled names registerSymbols defined (the whole table), for checks made after it:
   // the lazy engine's expectExternalNames and checkUnitSymbols (sub-plan 05).
   llvm::DenseSet<llvm::orc::SymbolStringPtr> tableNames_;

   // Appends "; <message>" for each recorded session error, from the `from`-th on, to `text`.
   void appendSessionErrors(std::string &text, size_t from = 0) const;
   // How many session errors are recorded; a mark for appendSessionErrors.
   size_t sessionErrorCount() const;
   // " a b" for each of `names` that `map` (or, when null, tableNames_) does not define, in the
   // order given; empty when all are defined. The one table comparison of this engine.
   std::string missingTableNames(llvm::ArrayRef<std::string> names,
                                 const llvm::orc::SymbolMap *map = nullptr) const;
   ```

   (`EcoJIT.h` adds `#include "llvm/ADT/DenseSet.h"`; `SymbolStringPtr`, `SymbolMap` and
   `MangleAndInterner` already reach it through `llvm/ExecutionEngine/Orc/LLJIT.h`, `EcoJIT.h:42`,
   which `registerSymbols`' signature uses today, `EcoJIT.h:173-174`.)

   Comments to rewrite: `create` (`EcoJIT.h:130-140`: "resolved against the current process"
   goes; the engine resolves only what `registerSymbols` defines, and records the module's
   external names); `lookup` (the error includes the session errors); `invokePacked` (a failure
   of the initializers is returned); `registerSymbols` (main library; fails, naming them, if the
   module uses names the map lacks; duplicate definition is an error).
4. `runtime/src/jit/JitExternalNames.h` (new, header-only, so that sub-plan 05's unit lowering,
   which lives in a library that does not link `EcoJIT.cpp`, can call it), included by
   `EcoJIT.cpp`:

   ```cpp
   #pragma once
   // The names a final LLVM module calls or reads from outside, for the JIT symbol table's checks
   // (plans/eco-run-jit-03-symbol-table.md, "The pre-check").
   #include "llvm/IR/Module.h"
   #include <string>
   #include <vector>

   namespace eco {
   // The names `module` uses but does not define, other than LLVM intrinsics, extern_weak
   // declarations (which may stay null) and thread-locals (sub-plan 12): what the JIT must
   // resolve from outside the module. In module order; a name may repeat only if the module
   // declares it twice, which LLVM does not allow.
   inline std::vector<std::string> collectExternalNames(const llvm::Module &module) {
       std::vector<std::string> names;
       for (const llvm::Function &f : module.functions())
           if (f.isDeclaration() && !f.isIntrinsic() && !f.hasExternalWeakLinkage() &&
               !f.use_empty())
               names.push_back(f.getName().str());
       for (const llvm::GlobalVariable &g : module.globals())
           if (g.isDeclaration() && !g.hasExternalWeakLinkage() && !g.isThreadLocal() &&
               !g.use_empty())
               names.push_back(g.getName().str());
       return names;
   }
   } // namespace eco
   ```

   `EcoJIT.cpp`:

   ```cpp
   // Includes to add: "mlir/IR/SymbolTable.h", "llvm/ADT/StringSet.h", <algorithm>.
   std::vector<std::string> externalDeclarationNames(mlir::Operation *module) {
       mlir::Region &body = module->getRegion(0);
       llvm::StringSet<> used;
       bool everyDeclarationUsed = false;   // an unknown op may be a symbol table: be safe
       if (auto uses = mlir::SymbolTable::getSymbolUses(&body))
           for (const mlir::SymbolTable::SymbolUse &u : *uses)
               used.insert(u.getSymbolRef().getRootReference().getValue());
       else
           everyDeclarationUsed = true;
       auto wanted = [&](llvm::StringRef name, mlir::LLVM::Linkage linkage) {
           return !name.starts_with("llvm.") &&
                  !name.starts_with("__eco_") &&   // eco::markers::isMarkerName
                  linkage != mlir::LLVM::Linkage::ExternWeak &&
                  (everyDeclarationUsed || used.contains(name));
       };
       std::vector<std::string> names;
       for (mlir::Operation &op : body.front()) {
           if (auto f = llvm::dyn_cast<mlir::LLVM::LLVMFuncOp>(op)) {
               if (f.isExternal() && wanted(f.getSymName(), f.getLinkage()))
                   names.push_back(f.getSymName().str());
           } else if (auto g = llvm::dyn_cast<mlir::LLVM::GlobalOp>(op)) {
               if (!g.getValue() && !g.getInitializerBlock() &&
                   g.getTlsMode() == mlir::LLVM::ThreadLocalMode::NotThreadLocal &&
                   wanted(g.getSymName(), g.getLinkage()))
                   names.push_back(g.getSymName().str());
           }
       }
       std::sort(names.begin(), names.end());
       names.erase(std::unique(names.begin(), names.end()), names.end());
       return names;
   }
   ```

   In `create`, before `translateModuleToLLVMIR` (`EcoJIT.cpp:363`; the MLIR module is not
   changed by translation, but reading it first keeps the order obvious):

   ```cpp
   std::vector<std::string> upFrontNames = externalDeclarationNames(m);
   ```

   and after the transformer block and before `addIRModule`, the union:

   ```cpp
   tsm.withModuleDo([&](Module &module) {
       std::vector<std::string> names = collectExternalNames(module);
       names.insert(names.end(), upFrontNames.begin(), upFrontNames.end());
       std::sort(names.begin(), names.end());
       names.erase(std::unique(names.begin(), names.end()), names.end());
       engine->externalNames_ = std::move(names);
   });
   ```

   After `engine->jit_ = std::move(*jit);`:

   ```cpp
   EcoJIT *self = engine.get();
   self->jit_->getExecutionSession().setErrorReporter([self](Error err) {
       std::string msg = "JIT session error: " + toString(std::move(err));
       std::lock_guard<std::mutex> lock(self->sessionErrorsMutex_);
       if (self->sessionErrorEcho_) {
           *self->sessionErrorEcho_ << self->sessionErrorEchoPrefix_ << msg << "\n";
           self->sessionErrorEcho_->flush();
       }
       self->sessionErrors_.push_back(std::move(msg));
   });
   ```

   ```cpp
   void EcoJIT::appendSessionErrors(std::string &text, size_t from) const {
       std::lock_guard<std::mutex> lock(sessionErrorsMutex_);
       for (size_t i = from; i < sessionErrors_.size(); ++i)
           text += "; " + sessionErrors_[i];
   }

   size_t EcoJIT::sessionErrorCount() const {
       std::lock_guard<std::mutex> lock(sessionErrorsMutex_);
       return sessionErrors_.size();
   }

   void EcoJIT::echoSessionErrors(std::string prefix, raw_ostream &os) {
       std::lock_guard<std::mutex> lock(sessionErrorsMutex_);
       sessionErrorEchoPrefix_ = std::move(prefix);
       sessionErrorEcho_ = &os;
   }
   ```

   `lookup` (`EcoJIT.cpp:458-470`): after `handleAllErrors(...)`, call
   `appendSessionErrors(errorMessage);` before `makeStringError(errorMessage)`.

   `initialize` and `invokePacked`:

   ```cpp
   Error EcoJIT::initialize() {
       if (isInitialized_)
           return Error::success();
       if (Error err = jit_->initialize(jit_->getMainJITDylib())) {
           std::string text = toString(std::move(err));
           appendSessionErrors(text);
           return makeStringError(text);
       }
       isInitialized_ = true;
       return Error::success();
   }

   Error EcoJIT::invokePacked(StringRef name, MutableArrayRef<void *> args) {
       if (Error err = initialize())
           return err;
       // ... unchanged
   }
   ```

   `registerSymbols`:

   ```cpp
   Error EcoJIT::registerSymbols(
       function_ref<SymbolMap(MangleAndInterner)> symbolMap) {
       auto &mainJD = jit_->getMainJITDylib();
       MangleAndInterner mangle(mainJD.getExecutionSession(), jit_->getDataLayout());
       SymbolMap map = symbolMap(mangle);
       // Every name the module uses from outside must be in the map, so a missing one is named
       // before any code is compiled (plans/eco-run-jit-03-symbol-table.md, the pre-check).
       std::string missing = missingTableNames(externalNames_, &map);
       if (!missing.empty())
           return makeStringError("Symbols not found in the JIT symbol table: [" + missing + " ]");
       for (const auto &entry : map)
           tableNames_.insert(entry.first);
       return mainJD.define(absoluteSymbols(std::move(map)));
   }

   std::string EcoJIT::missingTableNames(ArrayRef<std::string> names,
                                         const SymbolMap *map) const {
       MangleAndInterner mangle(jit_->getExecutionSession(), jit_->getDataLayout());
       std::string missing;
       for (const std::string &name : names) {
           SymbolStringPtr m = mangle(name);
           if (map ? !map->count(m) : !tableNames_.contains(m))
               missing += " " + name;
       }
       return missing;
   }
   ```

   The message text `Symbols not found in the JIT symbol table: [ a b ]` is the one every table
   check gives; sub-plan 05's `expectExternalNames` and `checkUnitSymbols` build it from
   `missingTableNames` the same way.

5. `EcoRunner.cpp`, in `executeJIT` as 02 step 3 leaves it: a failed `main` lookup is no longer
   consumed. Replace 02's

   ```cpp
           // The `main` lookup is the one that guarantees the module is compiled and its stack-map
           // bytes exist (the lookup above compiles nothing when the module has no
           // __eco_init_globals). Do not remove it as redundant. A missing `main` fails in
           // invokePacked below, as before.
           if (auto sym = engine->lookup("main"); !sym)
               llvm::consumeError(sym.takeError());
   ```

   with

   ```cpp
           // The `main` lookup is the one that guarantees the module is compiled and its stack-map
           // bytes exist (the lookup above compiles nothing when the module has no
           // __eco_init_globals). Do not remove it as redundant. Its error names every symbol
           // that failed to resolve (EcoJIT keeps ORC's session errors).
           if (auto sym = engine->lookup("main"); !sym) {
               result.errorMessage = "Failed to look up main: " + llvm::toString(sym.takeError());
               return result;
           }
   ```

   No `cleanupThread`: after 02 the heap is started inside `runProgram`, which has not run yet.
   The `__eco_init_globals` lookup error stays consumed: a module may define none, and any
   session error it caused is in every later error.
6. Add T3c `testUnresolvedNameNamedByInitialize`, T3d `testSessionErrorEcho` and T3e
   `testExternalDeclarationNames` ("Tests").

Check, in order, each once, each to its own file; "no new failure" is against the step 0 files:

1. `cmake --build build --target test ecoc stress-test 2>&1 | tee /tmp/eco-jit-04-step4-build.txt`.
2. `build/test/test --filter RuntimeSymbolMap 2>&1 | tee /tmp/eco-jit-04-step4-unit.txt`: all
   cases pass (the existing one, T1, T2, T3a-T3e).
3. `build/test/test --filter elm 2>&1 | tee /tmp/eco-jit-04-step4-elm.txt`: the `elm` E2E suites
   (`elm/`, `elm-core`, `elm-json`, `elm-regex`, `elm-http`, ... and the `eco-elm*` ones: the
   filter is a substring), which run the float and list programs that call the libcalls. No new
   failure against `/tmp/eco-jit-04-base-elm.txt`.
4. `build/test/test --filter eco- 2>&1 | tee /tmp/eco-jit-04-step4-eco.txt`: `eco-kernel`,
   `eco-system`, `eco-divergence`, `eco-mlir`, which use the names only the process search found.
   No new failure.
5. `build/test/test --filter codegen 2>&1 | tee /tmp/eco-jit-04-step4-codegen.txt`: no new
   failure. (Final pass: none of the 356 `-emit=jit` fixtures under `test/` declares a name
   outside the generated table plus the libcall list, and none defines a table name.)
6. `build/test/stress-test -n 10 2>&1 | tee /tmp/eco-jit-04-step4-stress.txt`: every stress
   program (MVar, the `EcoSystem*` programs in `test/stress-elm/src`) passes; `-n 10` keeps the
   outer loop short, as this checks linking and resolution, not endurance. No new failure
   against `/tmp/eco-jit-04-base-stress.txt`.

A failure whose message contains `Symbols not found` names the missing symbol: add it to
`JitLibcSymbols.cpp` if it is a libc/libm function (and a `probe-op` line to the probe if a new
intrinsic produced it), or give the defining runtime/kernel function a JIT prefix; it is never
fixed by restoring a process search.

### Step 5. Drop the `dlsym` plumbing from the test binaries

File: `test/CMakeLists.txt`. Line numbers are of the tree before 02 (02 adds test sources above
them); locate each block by the quoted text.

- Delete `set_target_properties(test PROPERTIES ENABLE_EXPORTS ON)` and its comment (lines
  326-327) and the same for `stress-test` (line 408).
- Delete `function(eco_test_link_eco_system ...)` with its comment (lines 329-370) and both
  `cmake_language(DEFER ...)` calls (lines 371 and 410).
- In the `test` link block (lines 276-325), keep `EcoRunner` whole-archived (its reason is the
  Scheduler/PlatformRuntime ordering, line 265-266, not the JIT) and remove every `EcoKernel_*`
  entry from all three branches (APPLE `-force_load` and plain names, WIN32 names and
  `/WHOLEARCHIVE`, else `--whole-archive`). Keep `target_sources(test PRIVATE
  .../eco_native_stub.cpp)` in the APPLE and else branches. In the `stress-test` block (lines
  389-407) remove `EcoKernel_MVar` and `EcoKernel_Hash` the same way.
- Rewrite the comment at lines 265-275: `EcoRunner` is whole-archived for the Scheduler ordering;
  every kernel comes in through `EcoRunner` -> `EcoJitSymbols` (plans/eco-run-jit-03-symbol-table.md);
  `eco_native_stub.cpp` satisfies `EcoKernel_NativeDriver`'s `eco_native_*` references.
- Note in the same comment: without `ENABLE_EXPORTS` the `dladdr` labels of diagnostics
  (`RootSet.cpp:123-140`, `P1Census.cpp:267-275`, `NurserySpace.cpp:2243-2246`,
  `RuntimeExports.cpp:1499-1515`) show `module+0xoffset` or an address instead of a name for
  functions of the test binaries; no test asserts on them.

Check, in order, each once:

1. `cmake --preset build`, then
   `cmake --build build --target test stress-test 2>&1 | tee /tmp/eco-jit-04-step5-build.txt`.
2. `readelf --dyn-syms build/test/test | grep -c Eco_Kernel_` is 0, and the same for
   `build/test/stress-test`.
3. `cmake --build build --target check-jit-symbols 2>&1 | tee /tmp/eco-jit-04-step5-check.txt`: 0
   shadowed on all three hosts; 16 intrinsic ops probed.
4. The test runs of step 4, items 2-6, again, to files named `...-step5-...`: all
   `RuntimeSymbolMap` cases pass; no new failure against the step 0 files.

Windows: the test link changes too (**UNVERIFIED**, `windows-low-priority`).

### Step 6. Documentation and the invariant row

- `design_docs/invariants.csv`: append the row in "Invariants and documentation".
- `elm-kernel/src/http/HttpExports.cpp:848`: "Each `Elm.Kernel.Http` export is also registered
  for the JIT in `RuntimeSymbols.cpp`" becomes "is in the generated JIT symbol table
  (`cmake/EcoGenJitSymbols.cmake`)".
- `runtime/src/allocator/RuntimeExports.cpp:400`: "RuntimeSymbols.cpp maps it for the JIT"
  likewise.
- `grep -rn "RuntimeSymbols.cpp\|DynamicLibrarySearch\|dlsym" runtime test design_docs` and fix
  every remaining claim that the JIT searches the process or that the table is hand-written
  (`test/aot_port_host.cpp` and `runtime/src/max/MaxLoader.cpp` `dlsym` program libraries, not
  the JIT; leave them).

Check: `grep -c ';JitSymbolResolution;' design_docs/invariants.csv` is 1, and
`awk -F';' '/;JitSymbolResolution;/ {print NF}' design_docs/invariants.csv` prints 6.

### Step 7. Plan status and the index

When steps 0-6 are done and their checks pass:

- This plan's front matter: `status: done`, `updated: <date of landing>`.
- `plans/eco-run-jit.md`, Part 4 table, row `03`: append to its scope cell
  `Done <date>: <N> archive symbols and <M> libcalls in the table; no process search.` (N from
  the step 1 log, M = `kLibcSymbolCount` on Linux, 31). If the work stops part-way, set
  `status: partial` with `remaining:` naming the steps not done, and say the same in the row.

Check: `head -5 plans/eco-run-jit-03-symbol-table.md` shows `status: done`; `grep -n '^| 03 '
plans/eco-run-jit.md` shows the `Done` text.

### Step 8. Commit message

Write the message to `/work/commit.txt` (the user commits; no git here). Per `GITSTYLE.md`:
imperative subject of about 50-70 characters, no prefix, body wrapped at 100 columns, one paragraph
per change, and **no** `Co-Authored-By:`, `Claude-Session:` or "Generated with" line. Text:

```
Resolve JIT symbols from a generated table, without dlsym

Generate the JIT symbol table at build time from the runtime and kernel archives
(cmake/EcoGenJitSymbols.cmake runs llvm-nm; every defined, non-thread-local symbol with an eco_,
elm_, Elm_Kernel_, Eco_Kernel_, Eco_System_ or Eco_Runtime_ prefix) into the static library
EcoJitSymbols, plus the hand list of libc/libm functions LLVM's code generator calls on its own
(runtime/src/codegen/JitLibcSymbols.cpp). RuntimeSymbols.cpp loses its 581 hand-written entries;
the table has every archive export, so a new kernel export needs no edit.

Remove both process searches from EcoJIT: the DynamicLibrarySearchGenerator and LLJIT's default
process-symbols library, which is replaced by an empty bare JITDylib because LLJIT refuses to
build without one. glibc, static musl, macOS and Windows hosts now resolve the same names the
same way, and nothing a JIT host does not link can be found by accident.

Name every missing symbol. registerRuntimeSymbols checks the module's external declarations
against the table before any code is compiled: those of the final LLVM module and those of the
LLVM-dialect module (the new eco::externalDeclarationNames, which the lazy engine will use to
report a missing kernel before main), and EcoJIT keeps ORC's session errors and appends
them to lookup and initialize errors; initialize() is public and returns llvm::Error, and
echoSessionErrors writes them to a stream as they happen. EcoRunner reports a failed main lookup
instead of consuming it.

Check libcall coverage mechanically. eco-jit-libcall-probe compiles every intrinsic the lowering
creates for each triple, CPU and level a JIT host may use and fails the build if an emitted call
is missing from the list; check-jit-symbols (run by check and full) verifies that the probe covers
every intrinsic op the lowering uses and that no JIT host defines weakly a name an archive defines
strongly, the trap that made ecoc's empty Eco_Kernel_register_all_gc_roots stub shadow the real
one.

Link ecoc, test and stress-test against EcoJitSymbols: ecoc gains every kernel (it had only the
elm kernels), and test and stress-test drop ENABLE_EXPORTS and every kernel whole-archive. Add
invariant CGEN_102 JitSymbolResolution.
```

Check: `cat /work/commit.txt`; `grep -c 'Co-Authored-By\|Claude-Session\|Generated with'
/work/commit.txt` is 0. If `/work/commit.txt` already holds an uncommitted message of earlier
work, append this one after a line `---` rather than replacing it, and tell the user.

## Tests

All in `test/codegen/RuntimeSymbolMapTest.cpp`, suite `RuntimeSymbolMap`, run with
`build/test/test --filter RuntimeSymbolMap`, registered as step 3 says. Includes to add to the
file (it has `RuntimeSymbols.h`, the LLVM dialect, `<set>`, `<string>` today):

```cpp
#include "../../runtime/src/jit/EcoJIT.h"

#include "mlir/Parser/Parser.h"
#include "mlir/Target/LLVMIR/Dialect/Builtin/BuiltinToLLVMIRTranslation.h"
#include "mlir/Target/LLVMIR/Dialect/LLVMIR/LLVMToLLVMIRTranslation.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"

#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
```

The shared helper, in the anonymous namespace:

```cpp
// Parses `text` (an MLIR module in the LLVM dialect) and builds an EcoJIT for it, with no
// transformer and codegen at `level`. Fails the test if either step fails. The MLIR context may
// die afterwards: EcoJIT::create translates into its own LLVM context and keeps nothing of it.
std::unique_ptr<eco::EcoJIT> makeEngine(const char *text,
                                        std::optional<llvm::CodeGenOptLevel> level = std::nullopt) {
    static std::once_flag nativeTarget;
    std::call_once(nativeTarget, [] {
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
    });
    mlir::MLIRContext ctx;
    ctx.loadDialect<mlir::LLVM::LLVMDialect>();
    mlir::registerBuiltinDialectTranslation(ctx);
    mlir::registerLLVMDialectTranslation(ctx);
    mlir::OwningOpRef<mlir::ModuleOp> module = mlir::parseSourceString<mlir::ModuleOp>(text, &ctx);
    if (!module) TEST_FAIL("the probe module does not parse");
    eco::EcoJITOptions options;
    options.jitCodeGenOptLevel = level;
    auto engine = eco::EcoJIT::create(module->getOperation(), options);
    if (!engine) TEST_FAIL("EcoJIT::create failed: " + llvm::toString(engine.takeError()));
    return std::move(*engine);
}
```

### T1. Table coverage

```cpp
// The generated table holds the archive symbols the hand table never had, the lowering's by-name
// helpers, the data symbols JIT code reads, the libcalls, and no thread-local variable.
void testTableCoversEveryJitPrefixGroup() {
    std::set<std::string> names;
    const std::vector<std::string> all = eco::runtimeSymbolNames();
    for (const std::string &n : all) names.insert(n);
    // No name is in two groups (archive, libcall, engine), or twice in one.
    TEST_ASSERT(names.size() == all.size());
    TEST_ASSERT(names.size() > 900);
    for (const char *n : {
             "Eco_Kernel_HttpServer_createServer", "Eco_Kernel_FileSystem_appendFile",
             "Eco_System_registerManager_System", "Elm_Kernel_List_reverse",
             "eco_list_pos_view", "eco_list_scratch_state", "eco_scratch_mark",
             "eco_scratch_push_boxed", "eco_scratch_push_scalar", "eco_scratch_finish",
             "eco_scratch_finish_fwd", "eco_call_census_register",
             "eco_g_utf8_strings_enabled", "eco_g_ascii_unit_strings",
             "eco_register_all_effect_managers", "Eco_Kernel_register_all_gc_roots",
             "Eco_Kernel_Order_register_gc_roots",
             "memcpy", "memmove", "memset", "sin", "cos", "pow", "log", "floor", "ceil", "exp2",
             "acos", "asin", "atan", "atan2"}) {
        if (!names.count(n)) TEST_FAIL(std::string("missing from the JIT symbol table: ") + n);
    }
    for (const std::string &n : names)
        if (n.rfind("eco_tl_", 0) == 0) TEST_FAIL("thread-local variable in the JIT symbol table: " + n);
}
```

The eco/system names were taken from `nm` of the archives in `/work/build` on 2026-12-14; if a
kernel renames one, pick another from the same archive. 05 adds `eco_jit_resolve` and
`__eco_jit_resolver` to the list of required names when it fills `kEngineSymbols` (05 step 9). Completeness itself is proven by the
pre-check over the E2E corpus (step 4) and by the probe, not by this list.

### T2. Libcalls resolve from the table only

```cpp
// LLVM's own libcalls (plans/eco-run-jit-03-symbol-table.md, "Libcalls") resolve with no process
// search, at codegen O0 and O3, on the host CPU.
static const char *kLibcallProbe = R"mlir(
module {
  llvm.func @eco_jit_probe_trig(%x: f64) -> f64 {
    %s = llvm.intr.sin(%x) : (f64) -> f64
    %c = llvm.intr.cos(%x) : (f64) -> f64
    %t = llvm.fdiv %s, %c : f64
    llvm.return %t : f64
  }
  llvm.func @eco_jit_probe_math(%x: f64, %y: f64) -> f64 {
    %p = llvm.intr.pow(%x, %y) : (f64, f64) -> f64
    %l = llvm.intr.log(%p) : (f64) -> f64
    %f = llvm.intr.floor(%l) : (f64) -> f64
    %c = llvm.intr.ceil(%x) : (f64) -> f64
    %r = llvm.fadd %f, %c : f64
    llvm.return %r : f64
  }
  llvm.func @eco_jit_probe_mem(%d: !llvm.ptr, %s: !llvm.ptr, %n: i64) {
    "llvm.intr.memcpy"(%d, %s, %n) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i64) -> ()
    "llvm.intr.memmove"(%d, %s, %n) <{isVolatile = false}> : (!llvm.ptr, !llvm.ptr, i64) -> ()
    %z = llvm.mlir.constant(0 : i8) : i8
    "llvm.intr.memset"(%d, %z, %n) <{isVolatile = false}> : (!llvm.ptr, i8, i64) -> ()
    llvm.return
  }
}
)mlir";
```

(Checked with `mlir-translate --mlir-to-llvmir` and `llc`, spike 2.) `testLibcallsResolveFromTable`,
for each of `llvm::CodeGenOptLevel::None` and `Aggressive`: `auto e = makeEngine(kLibcallProbe,
level);`, `registerRuntimeSymbols(*e)` must succeed (on error, `TEST_FAIL` with its text), look up
the three functions with `e->lookup`, cast each address to a plain function pointer
(`double (*)(double)`, `double (*)(double, double)`, `void (*)(void *, void *, int64_t)`), call
them, and check: `trig(0.5)` equals `std::tan(0.5)` within 1e-12;
`math(2.0, 10.0)` equals `std::floor(std::log(1024.0)) + std::ceil(2.0)`; `mem` on two 16-byte
buffers with `n = 16` leaves the destination all zero. A failure message includes the lookup
error.

### T3. A missing name is named on every path

The module for T3a and T3b:

```mlir
module {
  llvm.func @eco_jit_probe_missing(i64) -> i64
  llvm.func @eco_jit_probe_caller(%x: i64) -> i64 {
    %r = llvm.call @eco_jit_probe_missing(%x) : (i64) -> i64
    llvm.return %r : i64
  }
}
```

- **T3a** `testUnresolvedNameNamedByRegister`: `makeEngine` on it; `registerRuntimeSymbols` must
  fail, and `llvm::toString(err)` must contain `eco_jit_probe_missing`. (Before step 4 it
  succeeds: the test fails with "registerRuntimeSymbols accepted a module calling a missing name".)
- **T3b** `testUnresolvedNameNamedByLookup`: `makeEngine` on it, and do **not** call
  `registerRuntimeSymbols` (so the pre-check does not run); `lookup("eco_jit_probe_caller")` must
  fail, and its message must contain `eco_jit_probe_missing`. (Before step 4 the message is only
  `Failed to materialize symbols: ...`.)
- **T3c** `testUnresolvedNameNamedByInitialize` (step 4; needs the public `initialize`): the module

  ```mlir
  module {
    llvm.mlir.global_ctors ctors = [@eco_jit_probe_ctor], priorities = [65535 : i32], data = [#llvm.zero]
    llvm.func @eco_jit_probe_missing_in_ctor() -> i64
    llvm.func @eco_jit_probe_ctor() {
      %r = llvm.call @eco_jit_probe_missing_in_ctor() : () -> i64
      llvm.return
    }
  }
  ```

  (checked with `mlir-translate --mlir-to-llvmir`); `makeEngine` on it, no
  `registerRuntimeSymbols`, call `e->initialize()` before any lookup; it must return an error whose
  text contains `eco_jit_probe_missing_in_ctor`. Verified by spike 6: LLJIT's `initialize` on
  the same module fails with `Failed to materialize symbols: { (main, { eco_jit_probe_ctor,
  __orc_init_func.m, $.m.__inits.0 }) }`, and the session reporter has already received
  `Symbols not found: [ eco_jit_probe_missing_in_ctor ]` when `initialize` returns, so the
  appended text contains the name. (When 05 deletes `EcoJIT`'s IR path, T3a-T3c and T3d go
  with `makeEngine`'s IR `create`; 05's `JitObjects` test, case "relink", checks that a link
  failure's text contains the missing name, and T3e's second half becomes
  `expectExternalNames(externalDeclarationNames(module))` failing with the same two names, 05's
  step 7.)
- **T3d** `testSessionErrorEcho` (step 4): the T3b module, no `registerRuntimeSymbols`;
  `std::string echoed; llvm::raw_string_ostream os(echoed);` declared before the engine (so it
  outlives it); `engine->echoSessionErrors("probe: ", os);` then the lookup fails; `echoed` must
  start with `probe: JIT session error: ` and contain `eco_jit_probe_missing`.
- **T3e** `testExternalDeclarationNames` (step 4; the collector 05 uses before `main`): parse,
  in an `mlir::MLIRContext` set up as in `makeEngine` (LLVM dialect loaded, then
  `mlir::parseSourceString<mlir::ModuleOp>`), the module

  ```mlir
  module {
    llvm.func @eco_jit_probe_used(i64) -> i64
    llvm.func @eco_jit_probe_unused(i64) -> i64
    llvm.func extern_weak @eco_jit_probe_weak(i64) -> i64
    llvm.func @__eco_alloc_inline(i64) -> !llvm.ptr
    llvm.mlir.global external @eco_jit_probe_data() : i64
    llvm.mlir.global external thread_local @eco_jit_probe_tls() : i64
    llvm.func @eco_jit_probe_defined(%x: i64) -> i64 {
      %a = llvm.call @eco_jit_probe_used(%x) : (i64) -> i64
      %b = llvm.call @eco_jit_probe_weak(%a) : (i64) -> i64
      %p = llvm.call @__eco_alloc_inline(%b) : (i64) -> !llvm.ptr
      %d = llvm.mlir.addressof @eco_jit_probe_data : !llvm.ptr
      %t = llvm.mlir.addressof @eco_jit_probe_tls : !llvm.ptr
      %v = llvm.load %d : !llvm.ptr -> i64
      llvm.return %v : i64
    }
  }
  ```

  and call `eco::externalDeclarationNames(module->getOperation())`. It must return exactly
  `{"eco_jit_probe_data", "eco_jit_probe_used"}`: not the unused declaration, the `extern_weak`
  one, the marker, the thread-local global or the definition. Then `makeEngine` on the same text
  and `registerRuntimeSymbols` must fail naming `eco_jit_probe_data` and `eco_jit_probe_used`
  (the union of step 4 reaches `registerSymbols`). The MLIR text was checked with
  `/opt/llvm-mlir/bin/mlir-opt --verify-roundtrip` (2026-12-15); its generic form shows
  `tls_mode = 1` on the `thread_local` global and `tls_mode = 0` on the other.

### T4. The probe and the guard (build and `check-jit-symbols`)

The probe runs on every build of `EcoJitSymbols` (step 1); the guard and the weak-shadow check run
in `check-jit-symbols` (step 2), which `check` and `full` run. Expected output is given in steps 1
and 2.

### Suites that must stay green

`RuntimeSymbolMap`; the `elm`, `eco-`, `codegen` filters of `test`; `stress-test`;
`check-jit-symbols`. The full gate runs only on the user's go.

## Acceptance criteria

- [ ] Step 0's baseline files exist (`/tmp/eco-jit-04-base-*.txt`).
- [ ] `build/runtime/src/jit/symbols/EcoJitArchiveSymbols.cpp` is generated, holds at least 930
      entries (929 on 2026-12-14 before 02), `eco_set_guest_argv`, and no `eco_tl_*` name.
- [ ] Building `EcoJitSymbols` runs `eco-jit-libcall-probe`, which prints `all listed`.
- [ ] `RuntimeSymbols.cpp` contains no hand-listed runtime or kernel name.
- [ ] `grep -rn DynamicLibrarySearchGenerator runtime/src` finds nothing, and `EcoJIT::create`
      sets a process-symbols setup that returns an empty bare JITDylib.
- [ ] `EcoJIT::initialize()` is public and returns `llvm::Error`; no `cantFail` remains around
      `jit_->initialize`.
- [ ] `build/test/test --filter RuntimeSymbolMap` passes all cases (the existing one, T1, T2,
      T3a-T3e).
- [ ] `eco::externalDeclarationNames(mlir::Operation *)` is declared in `EcoJIT.h`, and
      `EcoJIT::create` checks the union of its result and the final LLVM module's names.
- [ ] `eco::collectExternalNames(const llvm::Module &)` is an inline function in
      `runtime/src/jit/JitExternalNames.h` (no `static` copy in `EcoJIT.cpp`); `registerSymbols`
      compares through `missingTableNames` and fills `tableNames_`; `appendSessionErrors` takes a
      `from` mark and `sessionErrorCount()` exists.
- [ ] `JitSymbolTable.h` declares `kEngineSymbols` / `kEngineSymbolCount`;
      `runtime/src/jit/JitEngineSymbols.cpp` defines them empty (count 0) and is compiled into
      `ecoc` and `EcoRunner` beside `RuntimeSymbols.cpp`; `forEachEntry` walks the group; T1's
      no-duplicate check passes.
- [ ] `test` and `stress-test` link without `ENABLE_EXPORTS` and without whole-archiving any
      kernel; `readelf --dyn-syms` of each shows no `Eco_Kernel_`.
- [ ] The step 5 runs (`elm`, `eco-`, `codegen` filters of `test`; `stress-test -n 10`) show no
      failure that the step 0 files do not have.
- [ ] `EcoRunner` returns `Failed to look up main: ...` for a failed `main` lookup instead of
      consuming it.
- [ ] `ecoc` links all kernel archives (`nm ecoc | grep -c ' T Eco_Kernel_Socket_'` = 17) and has no
      weak `Eco_Kernel_register_all_gc_roots`.
- [ ] `check-jit-symbols` passes (0 shadowed on each built host; 16 intrinsic ops probed) and is
      run by `check` and `full`.
- [ ] The `JitSymbolResolution` row is in `design_docs/invariants.csv` with 6 fields.
- [ ] This plan's front matter says `status: done`, the index row 03 says `Done <date>`, and
      `/work/commit.txt` holds the step 8 message with no attribution trailer.

## Invariants and documentation

Read for this work: HEAP_034 (inline TLS bump state; JIT code does not use it, `EcoBackend.cpp:1435-1436`,
and the table excludes TLS), HEAP_035 (CAF slots as JIT roots: unaffected), CGEN_101
(`Eco_System_registerManager_*` calls: the table holds them), FORBID_* (none touches symbol
resolution). No codegen, representation or allocator code changes.

New row (id CGEN_102 by M1; if it is taken at implementation time, the next free `CGEN_` number;
acceptance greps the row name `;JitSymbolResolution;`). Six `;`-separated fields, no `;` or `|`
inside a field:

```
CGEN_102;MLIR_Codegen;JitSymbolResolution;enforced;JIT CODE RESOLVES ONLY AGAINST THE GENERATED SYMBOL TABLE (added via plans/eco-run-jit-03-symbol-table.md). Every external name JIT-compiled eco code calls is defined by eco::registerRuntimeSymbols from these lists: every defined global non-TLS symbol (strong or weak) with prefix eco_ / elm_ / Elm_Kernel_ / Eco_Kernel_ / Eco_System_ / Eco_Runtime_ of the runtime and kernel archives (generated at build time by cmake/EcoGenJitSymbols.cmake with llvm-nm), the libcalls LLVM's code generator emits (runtime/src/codegen/JitLibcSymbols.cpp), and the lazy engine's own entry points (kEngineSymbols in runtime/src/jit/JitEngineSymbols.cpp, a group created empty and filled by plans/eco-run-jit-05-lazy-engine.md with eco_jit_resolve and __eco_jit_resolver). No name is in two groups. Thread-local symbols are never in the table. EcoJIT never searches the process: no DynamicLibrarySearchGenerator and LLJIT's process-symbols JITDylib is an empty bare library. A JIT host links the table (CMake EcoJitSymbols) and no kernel whole and exports nothing. It defines no runtime or kernel name weakly that an archive defines strongly. A new runtime or kernel export needs a JIT prefix and nothing else. A new libcall needs a JitLibcSymbols.cpp entry and a new intrinsic in the lowering a probe line in runtime/src/jit/symbols/LibcallProbe.cpp. A missing name is named before the guest's main runs: the external declarations of the LLVM-dialect module after the MLIR pipeline (eco::externalDeclarationNames, which leaves out llvm. intrinsics, __eco_ markers, extern_weak and thread-locals) are checked against the table before anything is linked (EcoJIT::expectExternalNames in the lazy engine's loadProgram), so a missing kernel stops the run before main although the lazy engine lowers most code later. Each lazily lowered unit's final LLVM module (eco::collectExternalNames, less the names the program defines) is checked again before it is linked (EcoJIT::checkUnitSymbols, a miss there is a backend bug and ends the run with status 125, HEAP_102). Every table check uses one comparison (EcoJIT::missingTableNames) and one text (Symbols not found in the JIT symbol table). Libcalls appear per unit and are covered by the build-time probe, so a unit's link never lacks one. Every lookup and initialize error names the missing symbols (EcoJIT keeps ORC's session errors and can echo them to stderr).;runtime/src/codegen/RuntimeSymbols.cpp, cmake/EcoGenJitSymbols.cmake, runtime/src/codegen/JitLibcSymbols.cpp, runtime/src/jit/EcoJIT.cpp, runtime/src/jit/JitExternalNames.h, runtime/src/jit/JitEngineSymbols.cpp, runtime/src/jit/symbols/LibcallProbe.cpp, cmake/CheckJitWeakShadow.cmake, test/codegen/RuntimeSymbolMapTest.cpp
```

Documents to update: `RuntimeSymbols.h` comments (step 2), `EcoJIT.h` comments (step 4),
the comments in `test/CMakeLists.txt` (step 5), `HttpExports.cpp:848`, `RuntimeExports.cpp:400`
(step 6), this plan's front matter and the index row (step 7).

## Risks and fallbacks

| risk | how it shows | response |
|---|---|---|
| `llvm-nm --format=sysv` differs on Mach-O or COFF (columns, TLS marking) | macOS/Windows build: generator floor error, or a TLS name in the table | adjust the parser per `OBJECT_FORMAT`; the `eco_tl_` name rule already covers today's TLS names; T1 checks it |
| a runtime export differs between `EcoRuntimeStatic` and the copy `ecoc`/`EcoRunner` compile | `ecoc`/`test` link: undefined symbol | build those runtime sources with the same defines, or move them onto `EcoRuntimeStatic` (same source list, `runtime/src/codegen/CMakeLists.txt:405-456`, `620-664`) |
| the pre-check rejects a declaration that links today (a used `__eco_*` marker left in the final module, a libc name the lowering declares) | E2E failures naming it in step 4 | none expected: `Passes/EcoToLLVMRuntime.cpp` declares only prefixed names plus `acos asin atan atan2` (listed), and the `__eco_alloc_inline` marker is erased after expansion (`EcoBackend.cpp:1510-1530`); if one appears, it is either a missing table entry or a lowering bug, and the message says which name |
| `ecoc` becomes slower to link and pulls curl/OpenSSL/zlib | link time of `ecoc` | acceptable; a developer tool, and `test` already links all of it |
| the probe executable adds a link (about 80 MB, LLVM codegen) to the first build of any JIT host | a few seconds of link time and about 1 GB of linker memory once | acceptable; it relinks only when LLVM, the probe or the libcall list changes |
| a new libcall appears (new intrinsic, new target, LLVM upgrade) | the build fails in `eco-jit-libcall-probe`, naming it | add it to `JitLibcSymbols.cpp` |
| the generator re-runs on every archive change | a second per kernel edit | `copy_if_different` avoids recompiling when the export set did not change |
| the MLIR-level set (`externalDeclarationNames`) names a declaration whose only use the translation or the backend removes, so it never reaches the object | a fixture or E2E program fails step 4 with `Symbols not found in the JIT symbol table` naming a name the final LLVM module does not use | none expected: the lowering declares only prefixed names, `acos asin atan atan2` and `__eco_` markers (left out); if one appears, add the name to the table's source (a JIT-prefixed export) or stop the lowering from declaring it; never drop the MLIR-level check, which is what reports a missing kernel before `main` under the lazy engine |
| a unit lowered lazily needs a name outside the table (a backend-inserted name without a JIT prefix, an unexpanded marker, a libcall outside the list) | the run ends mid-way with M33g's line naming it (05's per-unit check, or the link) | a backend bug or a probe gap; the probe and guard make the libcall case a build failure first; fix the backend or the list, never add a process search |
| an eco module defines a name the table also defines (the table grows from 581 to about 930 names) | `registerRuntimeSymbols` fails with ORC's duplicate-definition error naming it, in step 4's runs | none seen: no `-emit=jit` fixture under `test/` defines a table name (final pass), and the reviewer found none in six E2E programs' IR; if one appears, the generated function is renamed in the lowering, never dropped from the table |
| musl lacks something the libcall list names | 07's Docker build: compile or link error | guard the entry with `#if defined(__linux__) && !defined(__GLIBC__)`; musl has `sincos`, `exp10`, `bcmp` (**UNVERIFIED** until 07's H6) |

## Contract changes

The index already carries D1's wording "every runtime and kernel archive member a guest can call"
(Part 2), the 3.5 rows for `EcoJitSymbols`, the generator, `JitSymbolTable.h`,
`JitLibcSymbols.cpp`, the probe, `check-jit-symbols`, `registerRuntimeSymbols`,
`kArchiveSymbols`, `kLibcSymbols`, `EcoJIT::initialize() -> llvm::Error` and `echoSessionErrors`
(owner 03). The lazy rewrite adds, for the index rewrite:

- Part 4's order is M34's (01, 02, 03, 04, 05, 06, 07, ...): 03 after 02, before 04 and 05;
  03 still depends on nothing.
- 3.5 gains `eco::externalDeclarationNames(mlir::Operation *)` (owner 03, `EcoJIT.{h,cpp}`),
  `eco::collectExternalNames(const llvm::Module &)` (owner 03, `JitExternalNames.h`, new), and
  `eco::jit::kEngineSymbols` / `kEngineSymbolCount` (declared by 03 in `JitSymbolTable.h`,
  defined empty by 03 in the new `runtime/src/jit/JitEngineSymbols.cpp`; 05 fills the list,
  M35e).
- Requirements on 05 (and 11 for its linker): Design, "Under the lazy engine (05)", items 1-5.
  Names agree both ways with 05's text: 05 uses `externalDeclarationNames`, `collectExternalNames`,
  `appendSessionErrors`, `kEngineSymbols` and `JitEngineSymbols.cpp` as named here, and 03 refers
  to 05's `expectExternalNames`, `checkUnitSymbols`, `linkObject`, `LoweredUnit::externalNames`,
  `loadProgram` and `LoweringStage::Symbols`. Two wordings of 05 need a touch (reported to the
  master): 05 calls `JitEngineSymbols.cpp` "new" (05's step 9 edits 03's file instead), and 05's
  step 3 must move `../jit/JitEngineSymbols.cpp` into `EcoProgramLoader` with
  `RuntimeSymbols.cpp`.
- `echoSessionErrors` stays in `EcoJIT` as a debugging aid; `eco-run` does not call it (open
  question 3, settled).

## Open questions for the master

1. **D1 wording** is the index's open decision 1 for the user; this plan assumes it is accepted.
   Otherwise only 07's link line changes (whole-archive kernels); nothing in this plan does.
2. **Debug fallback.** None is provided: no environment variable brings the process search back
   (it would make glibc and musl differ again). The pre-check and the probe name what is missing.
   The plan assumes this stands.
3. **`eco-run`'s echo of session errors under the lazy engine: settled (a).** Appendix A's H2
   (written before the lazy round) had `eco-run` call `echoSessionErrors("eco-run: ")` just before
   `main`. Under M33g a unit that fails after `main` started ends the run with one line that
   already carries the session errors of its link, so the echo would add lines. The master's
   reconciliation list and 07's "Uses from sub-plan 03" adopt (a): `eco-run` never calls it;
   `echoSessionErrors` stays in `EcoJIT` for debugging and for T3d.

## Appendix A: handed to sub-plan 07

07 is implemented after this plan (M16). This is the text 07 adopted ("Uses from sub-plan 03" in
`plans/eco-run-jit-07-host-binary.md`: H1 and H2 in its steps 3-4, H3 in step 4's check, H4 in
step 5, H5 in step 6, H6 in step 7); 07's text is authoritative and none of this is a step of 03.
Kept as the record of what 03 hands over. Line numbers are of 2026-12-14.

**H1. Link line of `eco-run`.** Wherever 07 defines `eco-run` / `EcoRunDriver`
(`runtime/src/jit/EcoRun.cmake` in 07's draft):

```cmake
# Every runtime and kernel symbol JIT code may call (plans/eco-run-jit-03-symbol-table.md): the
# generated table references each one, so the linker pulls every member a guest can use. No
# --whole-archive of kernels, no exported symbols, no dlsym.
target_link_libraries(EcoRunDriver PUBLIC EcoJitSymbols)
target_link_libraries(eco-run PRIVATE EcoRunDriver EcoRuntimeStatic)
```

- No `ECO_RUN_WHOLE_ARCHIVES`, no `-force_load` branch, no `--whole-archive` of kernels, no
  `ENABLE_EXPORTS`, no `if(ECO_STATIC_MUSL) return()` (keep the `WIN32` exclusion if 07 has one).
- `eco-run` must link **no** archive that contains `eco_native_stub.cpp` (`EcoEntryStatic`,
  `EcoEmbedStatic`): `EcoKernel_NativeDriver`'s reference to `eco_native_lower_and_link` could
  bind to the weak stand-in depending on archive order (the trap `compiler/CMakeLists.txt:1067-1072`
  documents). 02 puts `runProgram` in `EcoRuntimeStatic` (02 "Final API"), so `eco-run` needs
  neither archive. Should it ever link one, it must whole-archive `EcoNativeDriverStatic` as `eco`
  does (`"-Wl,--whole-archive" EcoNativeDriverStatic "-Wl,--no-whole-archive"`).

- Glibc-static flags only off musl, as `compiler/CMakeLists.txt:1045` does:
  `if(ECO_STATIC AND NOT ECO_STATIC_MUSL) target_link_options(eco-run PRIVATE -static-libstdc++
  -static-libgcc -Wl,--allow-multiple-definition) endif()`.
- Static musl: the memory functions and malloc are what `eco` links in that flavour (M17). Factor
  `compiler/CMakeLists.txt:894-918` (the `if(ECO_STATIC_MUSL) ... endif()` block inside
  `eco_apply_unified_link`) into `function(eco_link_musl_memfuncs_and_allocator target)` in a file
  both directories include (for example `cmake/EcoMuslAllocator.cmake`, new), call it from
  `eco_apply_unified_link` and for `eco-run`. On glibc, `eco-run` links what `eco` links there: no
  allocator object (glibc malloc). This plan does not decide the allocator (M17).
- Add `eco-run` to the `foreach(t ecoc test stress-test)` of `check-jit-symbols`
  (`runtime/src/jit/symbols/CMakeLists.txt`).

**H2. Error paths in `eco::run`.** Before the guest's `main`: `registerRuntimeSymbols`, the lookups
and `initialize()` (call it explicitly, before `main`, rather than through `invokePacked`) each
turn an error into `eco-run: <text>` on stderr and status 125 (index 3.3); `<text>` names every
missing symbol. Just before calling the guest's `main`: `engine.echoSessionErrors("eco-run: ");`.
(Superseded under the lazy engine: `eco-run` does not call the echo, open question 3; the
pre-`main` error paths are inside 05's `loadProgram`.)

**H3. Checks for 07's steps** (dev, `/work/build`):

- `nm <eco-run> | grep -c ' T Eco_Kernel_WebSocket_'` = 11 (the archive's count) and
  `nm <eco-run> | grep -c ' T Eco_Kernel_Socket_'` = 17: kernels the compiler does not use are in.
- `nm <eco-run> | grep ' eco_native_lower_and_link$'` shows `T` (strong), not `W`.
- `readelf --dyn-syms <eco-run> | grep -c Eco_Kernel_` = 0 (use `nm` without `-D` for the counts
  above; nothing is exported).
- `cmake --build build --target check-jit-symbols`: `<eco-run>: 0 shadowed`.

**H4. Tests in 07's harness** (`run-eco-run-tests.sh` in 07's draft):

- The existing `link-failure` case (`undefined_symbol.mlir`): status 125, stderr starts `eco-run: `
  and contains the undefined name. With this plan the message is `eco-run: Failed to register
  runtime symbols: Symbols not found in the JIT symbol table: [ <name> ]` (or 07's own wording
  before the colon).
- Add a case `http-server-kernel`: `test/eco-system/src/HttpServerMethodsTest.elm`, compiled the
  way 07's harness compiles every case (with the E2E harness's environment,
  `ElmE2ETestBase.hpp:563-567`), run by `eco-run`; its `-- CHECK:` lines in order and `-- EXIT: 0`.
  The compiler imports no `Http.Server`, so this proves a kernel `eco` does not link is available
  to a guest.

**H5. Size** (07 owns it): record `size` (text, data, bss) and `ls -l` of `eco-run`, `ecoc` and
`eco-boot-native` in `/work/build` to the bench folder 01 creates. Estimate: about 82-87 MB
text+data in the `build` preset (`eco-boot-native` 77.9 MB + runtime 1.9 MB + all kernels 3.2 MB +
the used part of ORC/RuntimeDyld, at most 4.3 MB; `ecoc` is 81.6 MB). No threshold: D1 accepted the
cost; if stripped `eco-run` exceeds stripped `eco` by more than 30 MB, look at `--why-extract`
before 15 ships it.

**H6. Docker musl check** (07 owns it; the user runs it on the host with `docker/build-dist.sh`).
In `docker/static-build.Dockerfile`, after the step that builds `eco`:

```dockerfile
RUN --mount=type=cache,target=/ccache,sharing=locked \
    cmake --build build-static --target eco-run \
 && strip -s build-static/<eco-run path> \
 && if readelf -d build-static/<eco-run path> 2>/dev/null | grep -q NEEDED; then \
        echo "FATAL: eco-run has dynamic NEEDED entries" >&2; exit 1; fi \
 && ls -l build-static/compiler/build-kernel/bin/eco build-static/<eco-run path>
```

and after the bundle smoke test (which leaves `/tmp/eco-smoke` with `bin/eco`), a headless program
with known output, built **with `--optimize`** both ways, comparing exit status and stdout without
letting a non-zero status stop the `RUN` (Hello.elm is not usable: the Dockerfile's own comment says
it exits non-zero on a headless runtime):

```dockerfile
RUN cd /tmp/eco-smoke && mkdir -p jitsmoke/src && cd jitsmoke \
 && <write src/Main.elm: an eco/system program that prints three fixed lines through Terminal
     and exits 0, and its elm.json> \
 && ../bin/eco make src/Main.elm --optimize --output=main-aot \
 && ../bin/eco make src/Main.elm --optimize --output=main.mlir \
 && aot_rc=0 && ./main-aot > aot.out || aot_rc=$? \
 && jit_rc=0 && /eco/build-static/<eco-run path> main.mlir > jit.out || jit_rc=$? \
 && [ "$aot_rc" = "$jit_rc" ] && cmp aot.out jit.out \
 && echo "OK: static musl eco-run runs the smoke program like the native build (status $jit_rc)"
```

(07 fills in the program and its `elm.json`, for example from an existing eco/system example
under `compiler/examples/`, and `eco-run`'s argument syntax.) Expected: no NEEDED entries, both
sizes printed, and the `OK:` line. This is also the first musl compile of `JitLibcSymbols.cpp`.

## Appendix B: `runtime/src/jit/symbols/LibcallProbe.cpp`

The complete file of step 1 item 5, as compiled and run in the final pass (clang++ `-std=c++20`
against `/opt/llvm-mlir`, linked with `JitLibcSymbols.cpp`: `eco-jit-libcall-probe: 32
configurations, libcalls seen: ceil cos exp2 floor log memcpy memset pow sin sincos; all listed`,
exit 0). Lines of the embedded IR are longer than 100 columns where the IR needs it.

```cpp
// Compiles a probe module that uses every LLVM intrinsic the eco lowering creates, for each
// target triple, CPU and optimisation level a JIT host may compile with, and checks that every
// function the resulting objects call is in the JIT libcall list (runtime/src/codegen/
// JitLibcSymbols.cpp). Run at build time, before EcoJitSymbols is built
// (plans/eco-run-jit-03-symbol-table.md, M18 (b)). Exit 0 = covered, 1 = a libcall is missing.
//
// test/scripts/check-jit-libcall-probe.sh checks that the probe IR covers every intrinsic op the
// lowering creates: each one has a `; probe-op:` line below and a call in the IR.
#include "JitSymbolTable.h"

#include "llvm/AsmParser/Parser.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/LegacyPassManager.h"
#include "llvm/IR/Module.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Object/ObjectFile.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Target/TargetMachine.h"
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"

#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

const char *kProbeIR = R"ir(
; probe-op: SinOp llvm.sin
; probe-op: CosOp llvm.cos
; probe-op: PowOp llvm.pow
; probe-op: LogOp llvm.log
; probe-op: FFloorOp llvm.floor
; probe-op: FCeilOp llvm.ceil
; probe-op: SqrtOp llvm.sqrt
; probe-op: FAbsOp llvm.fabs
; probe-op: CtPopOp llvm.ctpop
; probe-op: MemcpyOp llvm.memcpy
; probe-op: MemsetOp llvm.memset
; probe-op: ByteSwapOp llvm.bswap
; probe-op: MaximumOp llvm.maximum
; probe-op: MinimumOp llvm.minimum
; probe-op: PtrMaskOp llvm.ptrmask
; probe-op: NoAliasScopeDeclOp - (emits no machine code)
define double @probe_sin(double %x) { %r = call double @llvm.sin.f64(double %x)
  ret double %r }
define double @probe_cos(double %x) { %r = call double @llvm.cos.f64(double %x)
  ret double %r }
define double @probe_tan(double %x) {
  %s = call double @llvm.sin.f64(double %x)
  %c = call double @llvm.cos.f64(double %x)
  %r = fdiv double %s, %c
  ret double %r }
define double @probe_pow(double %x, double %y) { %r = call double @llvm.pow.f64(double %x, double %y)
  ret double %r }
define double @probe_pow2(double %y) { %r = call double @llvm.pow.f64(double 2.0, double %y)
  ret double %r }
define double @probe_pow10(double %y) { %r = call double @llvm.pow.f64(double 10.0, double %y)
  ret double %r }
define double @probe_powhalf(double %x) { %r = call double @llvm.pow.f64(double %x, double 0.5)
  ret double %r }
define double @probe_log(double %x) { %r = call double @llvm.log.f64(double %x)
  ret double %r }
define double @probe_floor(double %x) { %r = call double @llvm.floor.f64(double %x)
  ret double %r }
define double @probe_ceil(double %x) { %r = call double @llvm.ceil.f64(double %x)
  ret double %r }
define double @probe_sqrt(double %x) { %r = call double @llvm.sqrt.f64(double %x)
  ret double %r }
define double @probe_fabs(double %x) { %r = call double @llvm.fabs.f64(double %x)
  ret double %r }
define double @probe_max(double %x, double %y) { %r = call double @llvm.maximum.f64(double %x, double %y)
  ret double %r }
define double @probe_min(double %x, double %y) { %r = call double @llvm.minimum.f64(double %x, double %y)
  ret double %r }
define i64 @probe_ctpop(i64 %x) { %r = call i64 @llvm.ctpop.i64(i64 %x)
  ret i64 %r }
define i32 @probe_ctpop32(i32 %x) { %r = call i32 @llvm.ctpop.i32(i32 %x)
  ret i32 %r }
define i64 @probe_bswap(i64 %x) { %r = call i64 @llvm.bswap.i64(i64 %x)
  ret i64 %r }
define ptr @probe_ptrmask(ptr %p) { %r = call ptr @llvm.ptrmask.p0.i64(ptr %p, i64 -8)
  ret ptr %r }
define void @probe_memcpy(ptr %d, ptr %s, i64 %n) {
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %s, i64 %n, i1 false)
  ret void }
define void @probe_memcpy_big(ptr %d, ptr %s) {
  call void @llvm.memcpy.p0.p0.i64(ptr %d, ptr %s, i64 65536, i1 false)
  ret void }
define void @probe_memset(ptr %d, i8 %v, i64 %n) {
  call void @llvm.memset.p0.i64(ptr %d, i8 %v, i64 %n, i1 false)
  ret void }
define void @probe_memset_big(ptr %d) {
  call void @llvm.memset.p0.i64(ptr %d, i8 0, i64 65536, i1 false)
  ret void }
define void @probe_copy_loop(ptr %d, ptr %s, i64 %n) {
entry:
  %z = icmp eq i64 %n, 0
  br i1 %z, label %done, label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %i1, %loop ]
  %ps = getelementptr i64, ptr %s, i64 %i
  %v = load i64, ptr %ps
  %pd = getelementptr i64, ptr %d, i64 %i
  store i64 %v, ptr %pd
  %i1 = add i64 %i, 1
  %c = icmp eq i64 %i1, %n
  br i1 %c, label %done, label %loop
done:
  ret void }
declare double @llvm.sin.f64(double)
declare double @llvm.cos.f64(double)
declare double @llvm.pow.f64(double, double)
declare double @llvm.log.f64(double)
declare double @llvm.floor.f64(double)
declare double @llvm.ceil.f64(double)
declare double @llvm.sqrt.f64(double)
declare double @llvm.fabs.f64(double)
declare double @llvm.maximum.f64(double, double)
declare double @llvm.minimum.f64(double, double)
declare i64 @llvm.ctpop.i64(i64)
declare i32 @llvm.ctpop.i32(i32)
declare i64 @llvm.bswap.i64(i64)
declare ptr @llvm.ptrmask.p0.i64(ptr, i64)
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)
)ir";

struct Config {
    std::string triple, cpu;
    unsigned level;   // 0-3: the IR pipeline and the code generator level
};

std::vector<Config> configs() {
    std::vector<std::string> triples, cpus;
#if defined(__APPLE__)
    triples = {"arm64-apple-macosx11.0.0"};
    cpus = {"generic", "apple-m1"};
#elif defined(_WIN32)
    triples = {"x86_64-pc-windows-msvc"};
    cpus = {"x86-64", "x86-64-v2", "x86-64-v3"};
#else
    triples = {"x86_64-unknown-linux-gnu", "x86_64-unknown-linux-musl"};
    cpus = {"x86-64", "x86-64-v2", "x86-64-v3"};
#endif
    cpus.push_back(llvm::sys::getHostCPUName().str());   // what EcoJIT's detectHost picks
    std::vector<Config> out;
    for (const auto &t : triples)
        for (const auto &c : cpus)
            for (unsigned l = 0; l <= 3; ++l) out.push_back({t, c, l});
    return out;
}

// The undefined symbols of the probe compiled for `c`, or an error message.
llvm::Expected<std::set<std::string>> undefinedSymbols(const Config &c) {
    llvm::LLVMContext ctx;
    llvm::SMDiagnostic diag;
    std::unique_ptr<llvm::Module> m = llvm::parseAssemblyString(kProbeIR, diag, ctx);
    if (!m) {
        std::string s;
        llvm::raw_string_ostream os(s);
        diag.print("probe", os);
        return llvm::createStringError(llvm::inconvertibleErrorCode(), "probe IR: " + s);
    }
    llvm::Triple triple(c.triple);
    std::string err;
    const llvm::Target *target = llvm::TargetRegistry::lookupTarget(triple, err);
    if (!target) return llvm::createStringError(llvm::inconvertibleErrorCode(), err);
    static const llvm::CodeGenOptLevel kCg[] = {
        llvm::CodeGenOptLevel::None, llvm::CodeGenOptLevel::Less,
        llvm::CodeGenOptLevel::Default, llvm::CodeGenOptLevel::Aggressive};
    std::unique_ptr<llvm::TargetMachine> tm(target->createTargetMachine(
        triple, c.cpu, "", llvm::TargetOptions(), llvm::Reloc::PIC_, std::nullopt,
        kCg[c.level]));
    if (!tm) return llvm::createStringError(llvm::inconvertibleErrorCode(), "no target machine");
    m->setTargetTriple(triple);
    m->setDataLayout(tm->createDataLayout());

    // The IR pipeline the eco backend runs (EcoBackend.cpp, buildPerModuleDefaultPipeline).
    {
        llvm::LoopAnalysisManager lam;
        llvm::FunctionAnalysisManager fam;
        llvm::CGSCCAnalysisManager cgam;
        llvm::ModuleAnalysisManager mam;
        llvm::PassBuilder pb(tm.get());
        pb.registerModuleAnalyses(mam);
        pb.registerCGSCCAnalyses(cgam);
        pb.registerFunctionAnalyses(fam);
        pb.registerLoopAnalyses(lam);
        pb.crossRegisterProxies(lam, fam, cgam, mam);
        static const llvm::OptimizationLevel kOl[] = {
            llvm::OptimizationLevel::O0, llvm::OptimizationLevel::O1,
            llvm::OptimizationLevel::O2, llvm::OptimizationLevel::O3};
        llvm::ModulePassManager mpm = c.level == 0
            ? pb.buildO0DefaultPipeline(llvm::OptimizationLevel::O0)
            : pb.buildPerModuleDefaultPipeline(kOl[c.level]);
        mpm.run(*m, mam);
    }

    llvm::SmallVector<char, 0> buf;
    {
        llvm::raw_svector_ostream os(buf);
        llvm::legacy::PassManager pm;
        if (tm->addPassesToEmitFile(pm, os, nullptr, llvm::CodeGenFileType::ObjectFile))
            return llvm::createStringError(llvm::inconvertibleErrorCode(), "cannot emit objects");
        pm.run(*m);
    }
    auto obj = llvm::object::ObjectFile::createObjectFile(
        llvm::MemoryBufferRef(llvm::StringRef(buf.data(), buf.size()), "probe.o"));
    if (!obj) return obj.takeError();
    std::set<std::string> out;
    for (const llvm::object::SymbolRef &sym : (*obj)->symbols()) {
        auto flags = sym.getFlags();
        if (!flags) return flags.takeError();
        if (!(*flags & llvm::object::SymbolRef::SF_Undefined)) continue;
        auto name = sym.getName();
        if (!name) return name.takeError();
        llvm::StringRef n = *name;
        if ((*obj)->isMachO()) n.consume_front("_");
        if (!n.empty()) out.insert(n.str());
    }
    return out;
}

} // namespace

int main() {
    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();
    std::set<std::string> listed;
    for (std::size_t i = 0; i < eco::jit::kLibcSymbolCount; ++i)
        listed.insert(eco::jit::kLibcSymbols[i].name);

    std::map<std::string, std::vector<std::string>> missing;   // libcall -> configurations
    std::set<std::string> seen;
    std::size_t n = 0;
    for (const Config &c : configs()) {
        auto syms = undefinedSymbols(c);
        if (!syms) {
            std::fprintf(stderr, "eco-jit-libcall-probe: %s %s O%u: %s\n", c.triple.c_str(),
                         c.cpu.c_str(), c.level, llvm::toString(syms.takeError()).c_str());
            return 1;
        }
        ++n;
        for (const std::string &s : *syms) {
            seen.insert(s);
            if (!listed.count(s))
                missing[s].push_back(c.triple + " " + c.cpu + " O" + std::to_string(c.level));
        }
    }
    if (!missing.empty()) {
        std::fprintf(stderr, "eco-jit-libcall-probe: LLVM emits calls to functions missing from "
                             "runtime/src/codegen/JitLibcSymbols.cpp:\n");
        for (const auto &[name, where] : missing)
            std::fprintf(stderr, "  %s (%zu configurations, first: %s)\n", name.c_str(),
                         where.size(), where.front().c_str());
        return 1;
    }
    std::string list;
    for (const std::string &s : seen) list += " " + s;
    std::printf("eco-jit-libcall-probe: %zu configurations, libcalls seen:%s; all listed\n", n,
                list.c_str());
    return 0;
}
```

## As built (2026-12-16)

Implemented as written, steps 0-8, with these differences (evidence in `/tmp/ecorun/03/`):

1. **`~EcoJIT` clears `tableNames_` before it destroys `jit_`.** The design keeps interned
   `SymbolStringPtr`s in `tableNames_`, a member destroyed after `jit_.reset()` in `~EcoJIT`'s
   body; with assertions on, the first engine destroyed after `registerRuntimeSymbols` aborted
   in `~SymbolStringPool` ("Dangling references at pool destruction time"; seen in T2's first
   run). The destructor now clears the set first; the header comment on `tableNames_` says so.
   05's engine must keep the same order for any interned name it holds.
2. **The session error reporter is installed right after `LLJITBuilder::create`**, on
   `(*jit)->getExecutionSession()`, before `addIRModule`, instead of after
   `engine->jit_ = std::move(*jit)`. Same behaviour; no error can be missed between the two.
3. **`externalDeclarationNames` returns nothing for a module with an empty body region** (a
   guard before `body.front()`).
4. **The top-level `add_subdirectory(runtime/src/jit/symbols)` is guarded by
   `ECO_NATIVE_BACKEND AND NOT ECO_GLIBC_OUTPUT_RUNTIME`**: a JVM-only configure (`jvm` preset)
   has no kernel archives to read.
5. **`collectExternalNames` is new**, not moved: `EcoJIT.cpp` had no such function before.
6. **Counts:** the generator wrote 931 symbols (921 functions, 10 data; 02 added
   `eco_set_guest_argv` and one more export), 816 strong; the libcall list has 31 entries on
   Linux. Every one of the 581 hand-table names is in the generated table or the libcall list
   (checked before the hand table was deleted).
7. **Baselines:** step 0's `RuntimeSymbolMap`, `eco-` and `stress-test -n 10` files are
   `/tmp/ecorun/03/base-{unit,eco,stress}.txt`; the `codegen` and `elm` baselines are 02's runs on
   the same tree (`/tmp/ecorun/02/test-codegen.txt` 516/516, `test-elm.txt` 1933/1933), not run
   again. Step 4's and step 5's runs: `/tmp/ecorun/03/step{4,5}-*.txt`, no failure anywhere.
8. Extra documentation beyond step 6: `RuntimeSymbolMapTest.hpp`'s comment, CGEN_095's "listed in
   RuntimeSymbols.cpp" (now the generated table), and the JIT paragraphs and file lists of
   `design_docs/theory/backend/{native-drivers,backend,lowering-passes}.md`. Historical records
   that mention `RuntimeSymbols.cpp` (`design_docs/elm_kernel_functions.csv`, investigation and
   audit notes) are left as they were.
9. Negative controls run by hand: the weak-shadow check on a host with a weak
   `Eco_Kernel_register_all_gc_roots` reports it and fails; the guard with the `ByteSwapOp` line
   removed names `LLVM::ByteSwapOp` and exits 1. The probe's own failure path was not re-run
   (spike 4 did it).
10. `ecoc -emit=jit` now resolves eco/system kernels: `EcoSystemProcessRun.mlir` (a stress
    program) links and runs to its flags check, which fails because no flags are given.

Unverified: macOS (Mach-O `llvm-nm` columns, ld64, the Apple libcall rows), Windows (COFF, the test
link without kernel whole-archives, lld-link), static musl (`JitLibcSymbols.cpp`'s first musl
compile is 07's Docker check).

## Errors found in the index's Part 1

- "about 400 hand-listed runtime and kernel names": 581 (399 through `KERNEL_SYM`, 182 others).
- "resolve against an explicit table and then against the process's exported symbols
  (`DynamicLibrarySearchGenerator::GetForCurrentProcess`)": there is a second process search,
  LLJIT's default process-symbols JITDylib (`LLJIT.h:347`), and LLJIT refuses to build without some
  process-symbols library (spike 1). Removing the generator alone is not enough.
- "where `DynamicLibrarySearchGenerator` finds nothing": in a static musl process it most likely
  fails to be created at all (musl's `dlopen` stub), which makes `EcoJIT::create` return an error
  (**UNVERIFIED**; moot after this plan).
- Not stated in Part 1: `ecoc` links only the elm kernels; 352 archive symbols (237 strong, 115 weak
  embed functions), including lowering-emitted ones (`eco_scratch_*`, `eco_list_pos_view`,
  `Eco_System_registerManager_*`, `Elm_Kernel_List_reverse`), and the libcalls
  `sin`/`cos`/`sincos`/`exp2`/`pow`/`log`/`floor`/`ceil`/`memcpy`/`memset`, resolve today only through
  the process search.
