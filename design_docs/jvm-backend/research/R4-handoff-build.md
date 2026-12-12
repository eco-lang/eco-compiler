# R4 — Compiler→backend hand-off, `ecoc`, eco C++ API, passes, build system, JDK pin

Research for the planned eco-dialect → JVM bytecode backend (C++ in `runtime/src/codegen`, a
standalone `eco-jvmc` tool first, later `eco make --output=foo.jar`). Read-only on `/work`;
scratch in `/tmp/jvm-plan/r4/`. All line numbers are as of 2026-12-12.

Note on sources: `/work/compiler/mlir` no longer exists. The Elm MLIR library is the published
package `the-sett/elm-mlir` 6.0.0 (`compiler/elm.json:31`), read from
`~/.elm/0.19.1/packages/the-sett/elm-mlir/6.0.0/src/Mlir/...`.

---

## 1. Compiler → backend hand-off

### 1.1 Output kind is chosen by `--output` extension only

`compiler/src/Terminal/Make.elm`

| Piece | Lines | What it does |
|---|---|---|
| module doc | 21-33 | "`.js` → JS, `.html` → page, `.mlir` → MLIR (bytecode unless `--text-mlir`), null device → nothing, **any other name → native executable**". |
| `type Output = JS \| Html \| MLIR \| ELF \| DevNull` | 164-169 | `ELF` = "whatever `Eco.NativeDriver.lowerAndLink` makes of that path" (doc 155-162). |
| `shouldUseTypedOpt` | 326-336 | `MLIR` and `ELF` take the typed (mono) path; JS/HTML the untyped. |
| `handleArtifacts` | 341-360 | dispatch: `Nothing`→`handleDefaultOutput` (368: `index.html`/`elm.js`), `DevNull`→nothing, `JS`→`handleJsOutput`, `Html`→`handleHtmlOutput`, `MLIR`→`handleMlirOutput`, `ELF`→`handleElfOutput`. |
| `handleMlirOutput` | 433-478 | `if ctx.textMlir then Generate.writeMonoMlirStreaming … else Generate.writeMonoMlirStreamingBytecode …` to `target`. Fails with `MakeNonMainFilesIntoJavaScript` if a root has no `main`. |
| `nativeSettings` | 483-497 | `Config.NativeConfig` → `{optLevel, splitCodegen, parallelOpt}`. |
| `handleElfOutput` | 514-600 | writes MLIR (bytecode unless `--text-mlir`) to `<stuff>/<builddir>/build/eco-<basename(target)>.mlir` (534-541), then `GcPoints.preLink`, then `Eco.NativeDriver.lowerAndLink (nativeSettings …) tempMlirPath target rootModuleName` (587), then deletes the temp file (kept on failure). |
| `output` parser / `parseOutput` | 906-946 | `isDevNull` → `DevNull`; a bare `.html`/`.js`/`.mlir` file name → rejected (929); `hasExt ".html"/".js"/".mlir"` → `Html`/`JS`/`MLIR`; empty → rejected; **everything else → `ELF`**. `hasExt` at 1172. |
| `--text-mlir` flag | `Terminal/Main.elm:265-267, 311` | on/off flag; "Output MLIR in text format instead of binary bytecode (for debugging)". |

**Consequence today:** `--output=foo.jar` falls through to `ELF` and the native driver links a
native executable named `foo.jar` (C++ only special-cases `.o`, `.so`, `.node`,
`EcoNativeDriver.cpp:199-213, 304-306`). Under the JS-hosted compiler it fails with
"Eco.NativeDriver.lowerAndLink is not available in the JS bootstrap"
(`eco-kernel-cpp/src/Eco/Kernel/NativeDriver.js`).

### 1.2 Where the bytes are written

* `compiler/src/Builder/Generate.elm:2129-2156` `writeMonoMlirStreaming` → text via
  `File.withStreamingWriter target (MLIR.streamMlirToWriter …)`.
* `compiler/src/Builder/Generate.elm:2162-2185` `writeMonoMlirStreamingBytecode` →
  `MLIR.streamMlirBytecode ecoConfig monoGraph target` (2182).
* `compiler/src/Compiler/GenerateMlir/Backend.elm:342-366` `streamMlirBytecode`: nodes encoded
  in batches of `codegenBatchSize = 256` (375) via `Mlir.Bytecode.StreamEncode.collectAndEncodeOps`,
  then `finishBytecode` (assembles + writes).
* `the-sett/elm-mlir` 6.0.0 `src/Mlir/Bytecode/StreamEncode.elm`: header (249-256) = magic
  `4D 4C EF 52` ("MLïR"), varint **bytecode version 4** (`bytecodeVersion = 4`, 276-277), producer
  string NUL-terminated (the compiler passes `"eco"`), then string / dialect / attrType /
  attrTypeOffset / IR / resource / resourceOffset sections. Version 4 because later versions need a
  properties section and eco ops use none (design_docs/theory/compiler/mlir-generation.md:171-173).
  Eco types are written as their **text** (custom dialect types, no binary encoding), builtin
  types/attrs in MLIR's binary encoding (mlir-generation.md:173). Writer checks nothing; corrupt
  indices only show up as reader errors (mlir-generation.md:175).
* The text form is debugging-only and lossy (drops locations, NaN/inf, some float rounding;
  mlir-generation.md:177). **A JVM backend should consume bytecode.**
* C++ side needs no switch: `mlir::parseSourceFile` sniffs the magic (`mlir::isBytecode`,
  `/opt/llvm-mlir/include/mlir/Bytecode/BytecodeReader.h:81`) — "MLIR's reader recognizes bytecode
  by its first bytes, so the C++ tools need no special handling" (mlir-generation.md:171).

### 1.3 Verified experiment (JS-hosted compiler, no C++)

```
mkdir -p /tmp/jvm-plan/r4/elmpkg && cp /work/test/elm/elm.json /tmp/jvm-plan/r4/elmpkg/
ln -s /work/test/elm/src /tmp/jvm-plan/r4/elmpkg/src          # keep eco-stuff out of /work
cp -a ~/.eco/. /tmp/jvm-plan/r4/ecohome/                        # private ECO_HOME (49 MB)
cd /tmp/jvm-plan/r4/elmpkg
ECO_HOME=/tmp/jvm-plan/r4/ecohome GUIDA_JS_PATH=/work/build/compiler/build-xhr/bin/guida.js \
  node --stack-size=65500 /work/compiler/bin/index.js make src/AddTest.elm \
       --output=/tmp/jvm-plan/r4/AddTest.mlir --builddir=r4add
```

* rc 0, 0.87 s wall, 891-byte file. `od -c`: `M L 357 R \t e c o \0 …` → magic `4D 4C EF 52`,
  then the version as an MLIR prefix varint: `0x09` = (4<<1)|1 → **bytecode version 4**, then the
  producer `eco\0`.
* Same command with `--text-mlir` → plain text starting `module {` in generic form
  (`/tmp/jvm-plan/r4/AddTest.text.mlir`).
* `ecoc AddTest.mlir -emit=mlir` and `ecogen AddTest.mlir --verify-only` both parse the bytecode
  (ecogen loads only eco+func and accepts arith as unregistered ops).
* So: **yes, the JS-hosted compiler produces MLIR (bytecode by default) with no C++ at all.** No
  `--kernel-package`/`--local-package` was needed for `test/elm` (the JIT harness does the same:
  `test/ElmE2ETestBase.hpp:525-560`, `cd <testDir> && GUIDA_JS_PATH=… sh -c '<big stack>' sh
  compiler/bin/index.js make <elm> --output=<x.mlir> [--text-mlir] --builddir=<name>`; it sets no
  ECO_HOME; scripts that want isolation copy `~/.eco` to a private `ECO_HOME`,
  `test/scripts/cli-errors.test.js:230-243`). The AOT runner adds `--optimize --kernel-package
  eco/compiler --local-package=eco/kernel=<repo>/eco-kernel-cpp` (`test/aot_e2e_main.cpp:331-362`).
* `compiler/bin/index.js` just `require(GUIDA_JS_PATH || build/compiler/build-xhr/bin/guida.js)`
  and calls `Elm.Terminal.Main.init()`.

Decoded module (`ecoc -emit=mlir`): `func.func private @AddTest_main_$_0` with `arith.constant`,
`eco.string_literal`, `eco.box`, `eco.dbg`, `eco.call @Elm_Kernel_VirtualDom_text {eco.cse_safe}`,
`eco.return`; `func.func private @main() {eco.list_chunks}`; kernel stub
`func.func private @Elm_Kernel_VirtualDom_text … {is_kernel = true, eco.logical_param_types …}`
whose body is `eco.constant Empty`; and a module-level `eco.type_table`. Dialects the front end
emits: `builtin`, `func` (func.func only), `arith` (constant, addi, subi, muli, andi, ori, xori,
cmpi, cmpf, select, trunci, extui, minsi, maxsi), `scf` (if, while, condition, yield — from
Lambdas/TailRec/Span emitters), and `eco` (116 distinct op names referenced in
`compiler/src/Compiler/GenerateMlir`; 144 op classes in `EcoOps.h.inc`).

### 1.4 C interface and kernel

* `runtime/src/codegen/EcoNativeAPI.h:44-56`:
  `int eco_native_lower_and_link(const char *mlirPath, const char *outputPath, const char
  *rootModule, int optLevel, int splitCodegen, int parallelOpt);` and
  `int eco_native_lower_and_link_bytes(const char *mlirBytes, size_t mlirLen, const char
  *outputPath);` — 0 = success; file may be text or bytecode; output kind by extension (`.o`,
  `.so`/`.node`, else executable).
* Weak stubs returning -1: `runtime/src/codegen/eco_native_stub.cpp` (linked into
  `EcoEntryStatic`/`EcoEmbedStatic`); strong definitions:
  `EcoNativeDriver.cpp:1486-1508` → `eco::compileMlirFileToExecutable` (451-490) /
  `compileMlirBytesToExecutable` (492-530) → `pipelineFromMlirModule` (181-…), which runs
  `buildEcoToLLVMPipeline`, splits, emits, links.
* Elm side: `eco-kernel-cpp/src/Eco/NativeDriver.elm` (`Settings`, `lowerAndLink : Settings ->
  String -> String -> String -> Task String ()`, `lowerAndLinkBytes`), JS stub
  `eco-kernel-cpp/src/Eco/Kernel/NativeDriver.js` (always fails), C++ kernel
  `eco-kernel-cpp/src/eco-kernel/NativeDriver.cpp:31-131` (decodes Strings, builds a Task binding,
  calls `eco_native_lower_and_link` on the stepping thread; non-zero rc → `failString`),
  exports `eco-kernel-cpp/src/eco-kernel/NativeDriverExports.cpp`
  (`Eco_Kernel_NativeDriver_lowerAndLink`, `…Bytes`, under `ECO_KERNEL_GUARD`).
* Kernel registries that list these functions and would need a sibling entry for any new kernel:
  `compiler/src/Compiler/Monomorphize/Solver/KernelSetFacts.elm:1178-1187` (TypeFaithful/Inert),
  `compiler/src/Compiler/IR/Kernel/Visibility.elm:336` and `:441`.
* The product `eco` binary gets the strong symbols by whole-archive linking
  `EcoNativeDriverStatic` (`compiler/CMakeLists.txt:1089-1093` `add_executable(eco …)` +
  `eco_apply_unified_link`, force-load/whole-archive at ~942-1070).

### 1.5 Where a `.jar` (or `--target jvm`) would branch — options

**Option A (smallest, C++-only first cut):** no Elm change. `.jar` already reaches
`handleElfOutput` → `lowerAndLink`. Add `if (pathEndsWith(outputPath, ".jar"))` at the top of
`eco::pipelineFromMlirModule` (`EcoNativeDriver.cpp:181`) or in `compileMlirFileToExecutable`
before LLVM init, and call `eco::jvm::lowerModuleToJar(module, outputPath, opts)`. Downsides: the
Elm doc says "any other name is a native executable"; `GcPoints.preLink` and the native settings
run pointlessly; `rootModule`/settings semantics are LLVM-shaped.

**Option B (clean, recommended for the product):**
1. `Make.elm:164` add `| JAR String`; `parseOutput` (924-946): add `".jar"` to the bare-name
   rejection list (929) and `else if hasExt ".jar" name then Just (JAR name)` before the `ELF`
   fallback; doc 21-33/155-162/918-921; `output.examples` (912).
2. `shouldUseTypedOpt` (326): `Just (JAR _) -> True`.
3. `handleArtifacts` (341): `Just (JAR target) -> handleJarOutput ctx target artifacts`, a copy of
   `handleElfOutput` (514) that writes bytecode to `<stuff>/build/eco-<name>.mlir` and calls a new
   kernel `Eco.JvmDriver.lowerToJar mlirPath jarPath rootModule` (or a new function in
   `Eco.NativeDriver`). Skip `GcPoints.preLink` (only matters before the big LLVM step; keep if
   the JVM lowering is memory-heavy).
4. New C ABI in a header like `EcoNativeAPI.h` (e.g. `EcoJvmAPI.h`):
   `int eco_jvm_lower_to_jar(const char *mlirPath, const char *jarPath, const char *rootModule);`
   + weak stub (pattern of `eco_native_stub.cpp`) + strong definition in a new
   `EcoJvmDriverStatic` linked whole-archive into `eco` next to `EcoNativeDriverStatic`.
5. Kernel plumbing: `.elm` + `Kernel/*.js` stub + C++ kernel + exports (pattern above) and entries
   in `KernelSetFacts.elm` / `Visibility.elm`.

A `--target jvm` flag would instead thread through `Terminal/Main.elm` flags (255-320) and
`FlagsData`; the codebase's convention is *output kind by extension* (Make.elm doc, native-drivers.md
"the build command's choice of output by extension needs no further options"), so `.jar` fits better.

For development, **`eco make --output=x.mlir` (JS-hosted or native) + `eco-jvmc x.mlir -o x.jar`**
needs no Elm change at all.

---

## 2. `ecoc` and the minimal sibling tool

### 2.1 What `ecoc` is

`runtime/src/codegen/ecoc.cpp` (559 lines). Developer tool: parse + verify one `.mlir` (text or
bytecode), run a prefix of the pipeline, print or JIT-run.

Options (lines 133-227): positional input; `-o` (parsed, unused); `-emit=` `mlir` (no passes) |
`mlir-eco` (after `buildEcoToEcoPipeline`) | `mlir-opt` (after `buildEcoToOptPipeline`) |
`mlir-llvm` (default) | `llvm` | `jit` (163-175); `-opt`; `-exe-reachability`;
`-forbid-primitive-boxes`; `-verify-diagnostics` (unused); `-dump-rs4gc-ir=`; `-no-verify-parse`
(226-230). Also MLIR's asm-printer / context / pass-manager CL options (`main` 497-499).
MLIR dumps go to **stderr** via `module->dump()`.

Flow in `main` (488-559): `InitLLVM` → register CL opts → `DialectRegistry registry;
eco::registerRequiredDialects(registry); MLIRContext context(registry);
eco::loadRequiredDialects(context); context.allowUnregisteredDialects();` (507-515) →
`openInputFile` + `SourceMgr` → `loadMLIR` (234-244: `ParserConfig config(&context,
verifyAfterParse); parseSourceFile<ModuleOp>(sourceMgr, config)`) → `verify(*module)` →
`runPipeline` (258-288: `PassManager pm(module->getName()); applyPassManagerCLOptions(pm);
eco::build…Pipeline(pm, opts); pm.run(module)`).

`eco::registerRequiredDialects` = `func::registerAllExtensions` + `LLVM::registerInlinerInterface`;
`eco::loadRequiredDialects` loads eco, func, cf, arith, scf, llvm (`EcoPipeline.cpp:66-78`).

Closest existing analogues for a new tool: **`ecogen`** (`runtime/src/ecogen.cpp`, 140 lines;
parse + verify + print using only `EcoDialect` + func; CMake 381-399) and **`eco-boot-native`**
(`eco-boot.cpp`, MLIR/`.elm`/`.o` → native; CMake 1556-1571, links only `EcoNativeDriverStatic`).

### 2.2 Minimal `eco-jvmc` skeleton

```cpp
//===- eco-jvmc.cpp - Eco dialect to JVM class-file tool ------------------===//
#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/Func/IR/FuncOps.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/OwningOpRef.h"
#include "mlir/IR/Verifier.h"
#include "mlir/Parser/Parser.h"          // parseSourceFile: text or bytecode, auto-detected
#include "mlir/Pass/PassManager.h"       // only if eco->eco passes are reused
#include "mlir/Support/FileUtilities.h"  // openInputFile / openOutputFile
#include "llvm/ADT/TypeSwitch.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/InitLLVM.h"
#include "llvm/Support/SourceMgr.h"
#include "llvm/Support/raw_ostream.h"

#include "EcoDialect.h"   // eco::EcoDialect, eco::ValueType, ... (needs <build>/include/eco/*.inc)
#include "EcoOps.h"       // eco::CaseOp, eco::CallOp, ...
// #include "Passes.h"    // eco::createRCEliminationPass() etc., if reused

using namespace mlir;
namespace cl = llvm::cl;

static cl::opt<std::string> inputFilename(cl::Positional, cl::desc("<input .mlir>"), cl::Required);
static cl::opt<std::string> outputFilename("o", cl::desc("Output .jar"), cl::init("out.jar"));

int main(int argc, char **argv) {
    llvm::InitLLVM initLLVM(argc, argv);
    cl::ParseCommandLineOptions(argc, argv, "Eco dialect to JVM bytecode\n");

    MLIRContext context;                      // no DialectRegistry needed: no LLVM/inliner extensions
    context.getOrLoadDialect<eco::EcoDialect>();
    context.getOrLoadDialect<func::FuncDialect>();
    context.getOrLoadDialect<arith::ArithDialect>();
    context.getOrLoadDialect<scf::SCFDialect>();
    // Do NOT allowUnregisteredDialects(): a JVM lowering wants every op typed.

    std::string err;
    auto file = openInputFile(inputFilename, &err);
    if (!file) { llvm::errs() << "Error: " << err << "\n"; return 1; }
    llvm::SourceMgr sourceMgr;
    sourceMgr.AddNewSourceBuffer(std::move(file), llvm::SMLoc());

    ParserConfig config(&context, /*verifyAfterParse=*/true);
    OwningOpRef<ModuleOp> module = parseSourceFile<ModuleOp>(sourceMgr, config);
    if (!module) { llvm::errs() << "Error: failed to parse MLIR\n"; return 1; }

    // Optional: reuse the eco->eco stage (see section 4).
    // PassManager pm(&context, ModuleOp::getOperationName());
    // pm.addPass(eco::createRCEliminationPass()); pm.addPass(eco::createEcoPAPSimplifyPass()); ...
    // if (failed(pm.run(*module))) return 1;

    for (auto fn : module->getOps<func::FuncOp>()) {
        if (fn.isDeclaration() || fn->hasAttr("is_kernel")) { /* kernel: map to Java impl */ continue; }
        fn.walk([&](Operation *op) {
            llvm::TypeSwitch<Operation *>(op)
                .Case<eco::CallOp>([&](eco::CallOp c) { /* ... */ })
                .Case<eco::CaseOp>([&](eco::CaseOp c) { /* ... */ })
                .Default([&](Operation *o) { /* error: unsupported op o->getName() */ });
        });
    }
    // module->getOps<eco::TypeTableOp>() for the debug type table.
    return 0;
}
```

For real lowering, a recursive structured emitter over regions (not `walk`) is needed, because
`eco.case`/`eco.joinpoint`/`scf.*` nest regions.

### 2.3 CMake definitions to copy

`runtime/src/codegen/CMakeLists.txt`:

* `ecogen` (381-399) — the template for a lean sibling:
  ```cmake
  add_llvm_executable(ecogen ../ecogen.cpp PARTIAL_SOURCES_INTENDED)
  target_include_directories(ecogen PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_BINARY_DIR}/include)
  set(ECO_ECOGEN_MLIR_LLVM_LIBS MLIRIR MLIRParser MLIRSupport MLIRFuncDialect LLVMSupport)
  target_link_libraries(ecogen PRIVATE EcoDialect ${ECO_ECOGEN_MLIR_LLVM_LIBS})
  target_compile_features(ecogen PRIVATE cxx_std_17)
  target_compile_options(ecogen PRIVATE -Wno-ambiguous-reversed-operator)
  ```
* `ecoc` (405-516): 50-odd sources (ecoc.cpp, EcoBackend, EcoPipeline, LoweringStats,
  RuntimeSymbols, `../jit/EcoJIT.cpp`, the whole allocator and platform runtime, embed), include
  dirs (453-459), `ECO_JIT_MLIR_LLVM_LIBS` (468-475: MLIRIR MLIRParser MLIRPass MLIRSupport
  MLIRTransforms MLIRFuncDialect MLIRFuncAllExtensions MLIRArithDialect MLIRControlFlowDialect
  MLIRSCFDialect MLIRLLVMDialect MLIRLLVMCommonConversion MLIRFuncToLLVM MLIRArithToLLVM
  MLIRControlFlowToLLVM MLIRSCFToControlFlow MLIRReconcileUnrealizedCasts MLIRExecutionEngine
  MLIRTargetLLVMIRExport MLIRBuiltinToLLVMIRTranslation MLIRLLVMToLLVMIRTranslation LLVMSupport
  LLVMCore LLVMOrcJIT), `target_link_libraries(ecoc PRIVATE EcoDialect EcoPasses ElmKernel
  ${ECO_JIT_MLIR_LLVM_LIBS})` (477-482), C++20, `-fexceptions` + `eco_drop_no_exceptions_define`
  (488-489), Threads, `eco::llvm_libunwind`, libcurl.
* Proposed `eco-jvmc` target (everything inside the `if(NOT ECO_GLIBC_OUTPUT_RUNTIME)` MLIR half):
  ```cmake
  add_mlir_library(EcoJvm                       # or add_library(... STATIC) like EcoNativeDriverStatic
      jvm/JvmLowering.cpp jvm/ClassWriter.cpp jvm/JarWriter.cpp
      PARTIAL_SOURCES_INTENDED
      ADDITIONAL_HEADER_DIRS ${CMAKE_CURRENT_BINARY_DIR}/include/eco
      DEPENDS EcoOpsIncGen
      LINK_LIBS PUBLIC EcoDialect MLIRIR MLIRSupport MLIRFuncDialect MLIRArithDialect MLIRSCFDialect)
  add_llvm_executable(eco-jvmc eco-jvmc.cpp PARTIAL_SOURCES_INTENDED)
  target_include_directories(eco-jvmc PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_BINARY_DIR}/include)
  target_link_libraries(eco-jvmc PRIVATE EcoJvm MLIRParser LLVMSupport)   # + EcoPasses MLIRPass if eco->eco passes reused
  target_compile_features(eco-jvmc PRIVATE cxx_std_20)
  target_compile_options(eco-jvmc PRIVATE -Wno-ambiguous-reversed-operator)
  ```
  If `.cpp` files include generated headers, add them to the `OBJECT_DEPENDS
  "${ECO_TABLEGEN_OUTPUTS}"` list (pattern at 216-219 and 252-286) to guard stale depfiles.
  Note `ecogen`/`ecoc` are in ALL (no `EXCLUDE_FROM_ALL`), so `cmake --build build` builds them.

### 2.4 Rebuild cost (estimated from `build/.ninja_log`, not rebuilt)

Build dir uses clang++ via `/usr/lib/ccache`, `ld.lld`, RelWithDebInfo, 12 cores.

| Step | Measured |
|---|---|
| `ecoc.cpp.o` (heavy MLIR/LLVM headers) | 19-27 s |
| `ecogen.cpp.o` | 8-10 s |
| `EcoOps.cpp.o` / `EcoDialect.cpp.o` (dialect, after a `.td` change) | 49-58 s / 32-36 s |
| `Passes/EcoToLLVM.cpp.o` | ~28 s |
| link `ecoc` (162 MB binary) | 0.7-2.4 s |
| link `ecogen` (21 MB) | 0.1-0.4 s |
| link `eco-boot-native` (139 MB) | 0.6-0.7 s |

So an incremental edit of one `eco-jvmc` TU ≈ 10-30 s compile + < 1 s link; touching `Ops.td`
costs ~1 min (dialect) plus every dependent TU. Linking `eco-jvmc` against `EcoDialect` only
(like `ecogen`) keeps it ~20 MB and fast.

### 2.5 Is `EcoDialect` usable without the LLVM lowering libs?

Yes. `add_mlir_dialect_library(EcoDialect EcoDialect.cpp EcoOps.cpp … LINK_LIBS PUBLIC MLIRIR
MLIRSupport MLIRControlFlowInterfaces MLIRSideEffectInterfaces)` (239-254). `EcoOps.cpp`
includes `mlir/Dialect/Func/IR/FuncOps.h` (verifiers look up `func::FuncOp` callees, 76/110/262)
and `../allocator/Heap.hpp` (header constants only), so a consumer must also link
`MLIRFuncDialect` (ecogen does). `ecogen` (21 MB) proves it: EcoDialect + MLIRIR/Parser/Support/
FuncDialect + LLVMSupport, no LLVM codegen. `libEcoDialect.a` = 30 MB, `libEcoPasses.a` = 55 MB.

`EcoPasses` (305-375) is one archive containing both eco→eco passes and EcoToLLVM*, with PUBLIC
links to MLIRLLVMDialect, conversions etc. Linking it only pulls the object files referenced
(static archive semantics), but CMake puts all those MLIR archives on the link line and
`EcoPipeline.cpp` (not in EcoPasses; compiled into each driver) references every pass including
LLVM ones. To reuse only the eco→eco passes cleanly, either call the individual
`eco::create*Pass()` from the JVM driver (no `EcoPipeline.cpp`), or split EcoPasses into
`EcoTransforms` (eco→eco) and `EcoLLVMLowering`.

---

## 3. C++ API cheat-sheet for walking an eco module

Generated headers (build tree): `/work/build/runtime/src/codegen/include/eco/`
`EcoOps.h.inc` (32 801 lines, 144 `…Op` classes), `EcoOps.cpp.inc`, `EcoDialect.h.inc`,
`EcoTypes.h.inc`, `EcoEnums.h.inc` (+ `.cpp.inc`), plus `EcoBootConfig.h`. Include them only via
`runtime/src/codegen/EcoDialect.h` (dialect + enums + `GET_TYPEDEF_CLASSES` types) and
`EcoOps.h` (`GET_OP_CLASSES`; also `eco::kCseSafeAttrName = "eco.cse_safe"`,
`eco::isEcoCharType(t)` = `i32`). C++ namespace `::eco` (`Ops.td:30`). Op sources:
`Ops.td` + `EcoArrayOps.td EcoArithOps.td EcoBoolOps.td EcoCharOps.td EcoSpanOps.td
EcoStringOps.td EcoBytesOps.td EcoListOps.td` (`Ops.td:1970-1977`).

Accessors follow MLIR ODS: `getX()` for operand/attr value, `getXAttr()` for the attribute,
`getXMutable()` for operand ranges, region refs for regions; optional attrs return
`std::optional`.

| Op (`Ops.td` line) | C++ class | Operands | Attributes | Regions / results |
|---|---|---|---|---|
| `eco.case` (253) | `eco::CaseOp` | `getScrutinee()` (`!eco.value`, `i1`, `i32`, `i64`) | `getTags() -> ArrayRef<int64_t>`; `getCaseKind() -> StringRef` ("ctor","int","chr","str","bool"); `getStringPatterns() -> optional<ArrayAttr>` (N-1 strings for "str") | `getAlternatives() -> MutableArrayRef<Region>`, each 1 block ending in `eco::YieldOp` (`getValues()`); `getResults()` (may be aggregate types) |
| `eco.yield` (357) | `eco::YieldOp` | `getValues()` | — | parent must be CaseOp |
| `eco.return` (318) | `eco::ReturnOp` | `getResults()` (operands!) | — | function body / joinpoint exit |
| `eco.joinpoint` (393) | `eco::JoinpointOp` | — | `getId() -> uint64_t`; `getJpResultTypes() -> optional<ArrayAttr>` (of TypeAttr) | `getBody()` (block args = jp params; may have several blocks + `cf`-style branches in hand-written tests), `getContinuation()`; no results |
| `eco.jump` (442) | `eco::JumpOp` | `getArgs()` | `getTarget()` (jp id) | terminator |
| `eco.call` (1036) | `eco::CallOp` | `getOperands()` | `getCallee() -> optional<StringRef>` (direct) / `getCalleeAttr() -> FlatSymbolRefAttr`; `getMusttail() -> optional<bool>`; `getRemainingArity()` (indirect: first operand is the closure) | `getResults()` (0 or 1, `Eco_AnyValue`) |
| `eco.papCreate` (1091) | `eco::PapCreateOp` | `getCaptured()` | `getFunction() -> StringRef` / `getFunctionAttr()`; `getArity()`; `getNumCaptured()`; `getSlotKinds() -> ArrayRef<int8_t>`; optional `_fast_evaluator` (the `$cap` clone), `_closure_kind`, `_result_kind` | `getResult()` : `TypedValue<eco::ValueType>` |
| `eco.papCreateGroup` (1148) | `eco::PapCreateGroupOp` | `getOperands()` | `functions`, `fast_evaluators`, `arities`, `num_captured`, `slot_kinds` (ArrayAttr of DenseI8), `capture_counts`, `cross_edges` (mutually recursive closures) | `getClosures()` |
| `eco.papExtend` (1208) | `eco::PapExtendOp` | `getClosure()`, `getNewargs()` | `getRemainingArity() -> optional<uint64_t>`; `getSlotKinds()`; optional `_fast_evaluator`, `_call_kind`, `_result_kind` | `getResult()` (`Eco_AnyValue`) |
| `eco.construct.custom` (960) | `eco::CustomConstructOp` | `getFields()` | `getTag()`, `getSize()`, `getConstructor() -> optional<StringRef>`, `getSlotKinds()`, `getHashSlot() -> bool` | `getResult()` |
| `eco.construct.record` (902) | `eco::RecordConstructOp` | `getFields()` | `getFieldCount()`, `getSlotKinds()` | `getResult()` |
| `eco.construct.list` (708) | `eco::ListConstructOp` | `getHead()`, `getTail()` | `getHeadUnboxed()`, `getHeadKind()` | `getResult()` |
| `eco.project.custom` (1009) | `eco::CustomProjectOp` | `getContainer()` | `getFieldIndex()` | `getResult()` |
| `eco.project.record` (933) | `eco::RecordProjectOp` | `getRecord()` | `getFieldIndex()` | `getResult()` |
| `eco.project.list_head` / `_tail` (742/765) | `eco::ListHeadOp` / `eco::ListTailOp` | `getList()` | — | `getHead()` / result |
| `eco.project.closure` (1294) | `eco::ProjectClosureOp` | | | |
| others to expect | `GetTagOp` (567), `BoxOp`/`UnboxOp` (1501/1521), `ConstantOp` (1544, `eco::ConstantKind` enum e.g. `Empty`), `StringLiteralOp`, `DbgOp` (504), `CrashOp` (463), `ExpectOp`, `GlobalOp`/`LoadGlobalOp`/`StoreGlobalOp` (1419-1475), `TypeTableOp` (529, module-level), `ValueEqOp` (1938), plus the arith/bool/char/string/bytes/list/array/span op families | | | |

Types (`EcoTypes.h.inc`): `eco::ValueType` (`!eco.value`, the boxed heap pointer),
SSA-only aggregates `eco::Tuple2Type`, `eco::Tuple3Type`, `eco::RecordType`, `eco::CustomType`,
`eco::ConsType`, `eco::ClosureEnvType` (REP_AGG_001; carry element types). Primitive SSA types
are builtin: Int `i64`, Float `f64`, Char `i32`, Bool `i1` (`Ops.td:225-229`). Tests:

```cpp
if (llvm::isa<eco::ValueType>(t)) …                // boxed
if (auto tt = llvm::dyn_cast<eco::Tuple2Type>(t)) tt.getFirst(); tt.getSecond();
if (t.isInteger(64)) /*Int*/; if (t.isF64()) /*Float*/; if (eco::isEcoCharType(t)) /*Char*/;
if (t.isInteger(1)) /*Bool in SSA only*/;
```

Invariant reminders for a JVM mapping: only Int/Float/Char are unboxed in heap fields and closures;
Bool is `!eco.value` (embedded True/False) in heap/closure storage (`slot_kinds` say which slots are
unboxed). Function-level attrs seen: `is_kernel`, `eco.logical_param_types`,
`eco.logical_result_types`, `eco.shadow_roots`, `eco.list_chunks`; call attr `eco.cse_safe`.

Walking idioms: `module.getOps<func::FuncOp>()`, `fn.getFunctionType()`, `fn.isDeclaration()`,
`op->getRegions()`, `region.front()` / `block.getArguments()`, `SymbolTable::lookupNearestSymbolFrom
<func::FuncOp>(op, call.getCalleeAttr())`, `llvm::TypeSwitch` for dispatch, and `op->getAttr("x")`
for discardable attributes.

---

## 4. Pass pipeline before LLVM (`runtime/src/codegen/EcoPipeline.cpp`)

Builders nest: `buildEcoToLLVMPipeline` ⊃ `buildEcoToOptPipeline` ⊃ `buildEcoToEcoPipeline`.
Descriptions from `Passes.h:29-165` and `design_docs/theory/backend/lowering-passes.md:34-56`.

| # | Pass (line) | Does | JVM backend |
|---|---|---|---|
| **Stage 1 — eco→eco** (`buildEcoToEcoPipeline`, 80-101) | | | |
| 1 | `RCElimination` (81) | fails on any RC op (incref/decref/free/reset…) | **reuse** (cheap guard) |
| (v) | `CheckEcoClosureCaptures` (86, `ECO_LOWERING_VALIDATION` only) | papCreate capture/signature checks | reuse in debug |
| 2 | `EcoPAPSimplify` (89) | saturated papCreate+papExtend → direct call; fuse extend chains | **reuse** (fewer closures on the JVM too) |
| (v) | `VerifyAfterPAPSimplifyPass` (91; `ECO_HEAP_VALIDATE` or `ECO_VERIFY_AFTER_PAPSIMPLIFY`) | module verify | reuse |
| 3 | `EcoCompareCaseRewrite` (96) | `compare`+case on Order → nested Bool cases; may declare `Elm_Kernel_Utils_cmp3` | **reuse** |
| 4 | `EcoUnconsFusion` (98) | `String.uncons` only tag-tested/projected → `eco_string_uncons_char/rest` calls (declares them) | reuse only if the JVM runtime provides those two helpers; else skip |
| 5 | `UndefinedFunction` (100) | fails if a direct `eco.call` callee is undeclared (CGEN_011) | **reuse** |
| **Stage 2 — eco→scf + fold slot** (`buildEcoToOptPipeline`, 126-155) | | | |
| 6 | `JoinpointNormalization` (130) | stamps `scf_candidate` on loop-shaped joinpoints | optional |
| 7 | `EcoControlFlowToSCF` (131) | eligible `eco.case` → `scf.if`/`scf.index_switch`, candidate joinpoints → `scf.while`; leftovers stay eco | optional: structured scf is easy to emit as JVM bytecode, but the JVM lowering must handle residual `eco.case`/`eco.joinpoint` anyway |
| 8 | `EcoListTemplate` (135) | cons-accumulating `scf.while` → chunk builds on the native scratch stack (only with `eco.list_chunks`, which the front end stamps on `main`) | **skip** (native runtime/GC-specific) |
| 9 | `EcoEarlyGcFreeCensus` (140) | measurement only (`ECO_GCFREE_CENSUS`) | skip |
| 10 | `EcoSpanTemplate` (141) | JsArray callback ops → `eco.span` loops | skip; lower `eco.array.*` callback ops directly (span cursors are native-pointer shaped) |
| 11 | `EcoFoldProject` (152, on unless `ECO_MLIR_FOLD=0`) | project-of-construct / get_tag-of-construct folding | **reuse** (pure eco→eco, before cse_safe is stripped) |
| 12 | `CSE` (154, off unless `ECO_MLIR_CSE`) | unsound (NaN identity) | skip |
| **Stage 2.5 / 3 — GC + LLVM** (`buildEcoToLLVMPipeline`, 157-204) — all LLVM/GC-specific, **not for JVM** | | | |
| 13 | `EcoMarkGCLeafCalls` (163) | copies kernel `eco.gc_leaf` onto calls | — |
| 14 | `EcoGCPrepare` (164) | groups allocations, strips `eco.cse_safe` | — |
| (v) | `EcoGCLivenessAudit` (166) | validation | — |
| 15 | `SpanToLLVM` (170) | span ops → LLVM | — |
| 16 | `EcoToLLVM` (171) | eco → LLVM dialect (incl. leftover case/joinpoint) | — |
| 17 | `EcoListCursor` (176) | list-walk loops → cursor (LLVM bodies) | — |
| (v) | `EcoBoxedStoreVerify` (181) | validation | — |
| 18 | `EcoTailConversions` (185) | scf→cf→llvm, reconcile casts | — |
| 19 | `EcoReachability` (191, closed world, `ECO_REACH_MLIR`) | erase unreachable symbols, internalize | idea reusable, but this pass runs on LLVM dialect; for JVM write a small eco-level reachability from `main` (eco has `EcoSymbolGraph.cpp`) |
| 20 | `EcoCapHoistPlan` (196) | capacity hoisting plan (CGEN_074) | — |
| 21 | `EcoGcFreePropagation` (201) | gc-leaf stamps (CGEN_072) | — |
| 22 | `EcoEarlyGcFreeCensusReport` (203) | measurement | — |

Recommendation: the JVM driver builds its own `PassManager` with 1, 2, 3, (4), 5, 11 (and
optionally 6-7) by calling the `eco::create*Pass()` factories, rather than
`buildEcoToOptPipeline` (which would drag in 8 and 10).

---

## 5. Build system

### 5.1 Organisation and top-level targets

* Presets (`CMakePresets.json`): `build` → `build/` (RelWithDebInfo, asserts on), `dev` → `debug/`,
  `release` → `build-static/` (musl static), `mac-*`, `win-*`, `*-frontend`
  (`ECO_FRONTEND_ONLY`). lld via `CMAKE_EXE_LINKER_FLAGS_INIT=-fuse-ld=lld`.
* `CMakeLists.txt:665` `add_subdirectory(test EXCLUDE_FROM_ALL)`; 669-685 (unless
  `ECO_FRONTEND_ONLY`) `runtime/src/codegen`, `elm-kernel-cpp`, `eco-kernel-cpp`,
  `system-kernel-cpp`, `experimental-kernel-cpp`; 690-692 `compiler` (unless
  `ECO_GLIBC_OUTPUT_RUNTIME`). `test/` is added **before** `compiler/`, so test targets depend on
  compiler outputs by file path, not target name (`test/CMakeLists.txt:452-459, 547-551`).
* `compiler/CMakeLists.txt`: `guida` (217, ALL; Stage 1 `build/compiler/build-xhr/bin/guida.js`),
  `eco-system-elm-tests` (233), `run-js-e2e` (303), `run-js-kernel-override-tests` (315),
  `run-compiler-io-tests` (329), `elm-tests` (347), `eco-boot` (466), `eco-boot-2` (491),
  `eco-boot-3` (521), `eco-boot-verify` (534), `eco-compiler-mlir` (605), `eco-compiler` (629),
  `eco-compiler-boot` (686), `add_executable(eco EXCLUDE_FROM_ALL …)` (1089), `eco-bootstrap`
  (1179), `eco-verify` (1213), `bootstrap` (1245).
* Top-level: `check` (1690-1733: source-rule scripts, `cmake --build`, static asserts, kernel
  symbol checks, build `test`, run `test/test` with `TEST_FILTER`), `run-tests` (1736), `stress`
  (1745), `run-node-addon-tests` (1768), `run-driver-cli-tests` (1781), `full` (1814-1866: same
  checks + `clean` + build + core tests + `test/test` + `${_full_js_e2e}` + node-addon + driver-cli +
  `${_full_max_smoke}`), `tla-canary` (1629), `rebuild` (1675).
* `runtime/src/codegen/CMakeLists.txt`: tablegen (174-200, `EcoOpsIncGen`), `EcoDialect` (242),
  `EcoPasses` (311), `ecogen` (381), `ecoc` (405), `EcoRunner` (520), runtime archives
  (620-797), `EcoNativeDriverStatic` (797), `eco-boot-native` (1556). LLVM pin check
  `cmake/EcoLlvmPin.cmake` (`eco_check_llvm_pin()`), MLIR via `find_package(MLIR REQUIRED CONFIG)`
  (CMAKE_PREFIX_PATH=/opt/llvm-mlir).

### 5.2 How external tools are pinned today

* **CMake fetch pattern** `compiler/cmake/toolchain.cmake` (included by `compiler/CMakeLists.txt:63`):
  `TOOLCHAIN_DIR=${CMAKE_BINARY_DIR}/toolchain`, `bin/`, `cache/` (17-20); `eco_fetch(name url
  sha out)` with retries/timeouts and its own SHA-256 check (40-78; cache vars
  `ECO_FETCH_RETRIES/TIMEOUT/INACTIVITY_TIMEOUT`); per-platform `if(CMAKE_SYSTEM_NAME …
  CMAKE_SYSTEM_PROCESSOR …) set(X_URL …) set(X_SHA …)` table with FATAL_ERROR for unknown
  platforms (85-115); fetch only `if(NOT EXISTS "${BIN}")`, unpack with `file(ARCHIVE_EXTRACT)`
  (157-187); expose as cache vars `ELM_EXECUTABLE` etc. (191-197).
* **`deps/versions.env`**: the single place for versions; plain `KEY=VALUE`, whole-line comments,
  readable by sh, CMake, GitHub Actions, PowerShell. Current keys: `MAX_VERSION`, `LLVM_FOLLOWS`,
  `LLVM_COMMIT`, `LLVM_DESCRIBE`, `UV_VERSION`, `PYTHON_VERSION`, `WIN_CLANG_VERSION`,
  `WIN_CLANG_SHA256`. "Change them with scripts/deps.sh … not by hand."
* **`cmake/EcoVersions.cmake`** (22 lines): reads every `^[A-Z][A-Z0-9_]*=` line into
  `ECO_PIN_<KEY>`; requires `LLVM_COMMIT LLVM_FOLLOWS MAX_VERSION UV_VERSION PYTHON_VERSION`;
  adds `versions.env` + `deps/max/uv.lock` to `CMAKE_CONFIGURE_DEPENDS`. Included by
  `cmake/EcoLlvmPin.cmake:13` and `cmake/EcoMax.cmake:16` (`include_guard(GLOBAL)`).
* **`scripts/deps.sh`** (259 lines): `show | get KEY | max | llvm | follow-max | uv | python |
  win-clang VERSION | lock | check [--offline] | max-pin | latest-max | artifact PLATFORM`.
  `win-clang` (235-248) is the model for a downloaded-binary pin: resolve asset name, fetch its
  sha256 from the upstream API, `set_var KEY VALUE` both keys. `check` (149-…) validates formats.
* **Docker** `docker/eco-dev.Dockerfile`: build args without defaults for the pinned things
  (`LLVM_IMAGE`, `UV_VERSION`, `LLVM_COMMIT`) passed by `local-dev/build-images.sh:61-64` from
  `scripts/deps.sh get`; other tools are `ARG X_VERSION` + `ARG X_SHA256` + `curl` +
  `sha256sum -c` (TLA block 146-227). **The existing Temurin 21 JRE** (153-180): `ARG
  TEMURIN_VERSION=21.0.12.1+1`, per-arch SHA args, URL
  `https://github.com/adoptium/temurin21-binaries/releases/download/jdk-${ver/+/%2B}/OpenJDK21U-jre_${arch}_linux_hotspot_${ver/+/_}.tar.gz`,
  unpacked to `/opt/java`, `ln -s /opt/java/bin/java /usr/local/bin/java`, `ENV JAVA_HOME=/opt/java`.
  It is **gated on `INSTALL_TLA=1`**, and CI builds eco-dev with `INSTALL_TLA=0` (comment 127-129),
  so CI images have no Java at all. `PATH` is replaced wholesale at 260 (hence symlinks into
  `/usr/local/bin`).

### 5.3 Proposal: pinned JDK

**(a) `deps/versions.env`** (append, following the WIN_CLANG precedent):

```sh
# The JDK the JVM backend's tests run on (and javac/javap for checking its output): an Eclipse
# Temurin build, OpenJDK<JDK_FEATURE>U-jdk_<arch>_<os>_hotspot_<JDK_VERSION with + as _>, from
# github.com/adoptium/temurin<JDK_FEATURE>-binaries release jdk-<JDK_VERSION>. Pin with
# scripts/deps.sh jdk FEATURE (reads the sha256s from api.adoptium.net).
JDK_FEATURE=27
JDK_VERSION=27.0.1.1+4
JDK_SHA256_LINUX_X64=005e57ee860978acfeeff1be2b30f770664fe2b941e9b803c61c76992086d107
JDK_SHA256_LINUX_AARCH64=fc6986815165fc9506eb6a01ace00942f5c91c993102355ab01cea3e2de9736d
JDK_SHA256_MAC_AARCH64=bd5ff11de5e247372e8b27df700938bd02fe8fe81e24cd297e1daeb027d3151b
JDK_SHA256_WINDOWS_X64=e3e9ac4d0f9213ae8b79021063bcfe3111aabf42b94b9a28e836fe75e719fd87
```

(If the backend should run on the LTS instead, the same keys with `JDK_FEATURE=25`,
`JDK_VERSION=25.0.5.1+2`; see §6.) Add `scripts/deps.sh jdk FEATURE` (query
`/v3/assets/latest/<F>/hotspot?os=…&architecture=…&image_type=jdk`, take
`binary.package.checksum`, `set_var` all keys), `show` line, and `check` regexes
(`^[0-9]+$`, version `^[0-9.]+\+[0-9]+$`, 64-hex shas). Leave them out of EcoVersions.cmake's
required list (only the JVM option needs them) or require them only when the option is on.

**(b) CMake fetch → `build/toolchain/jdk`** — new `cmake/EcoJdk.cmake`, included from the JVM
test wiring (only `if(ECO_JVM)`; default ON on Linux/macOS developer presets, OFF in `release`):

```cmake
include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/EcoVersions.cmake")       # ECO_PIN_JDK_*
include("${CMAKE_SOURCE_DIR}/compiler/cmake/toolchain.cmake") # eco_fetch(); or move eco_fetch to cmake/EcoFetch.cmake
set(ECO_JDK_DIR "${CMAKE_BINARY_DIR}/toolchain/jdk")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
    set(_os linux) ; set(_arch x64)     ; set(_ext tar.gz); set(_sha "${ECO_PIN_JDK_SHA256_LINUX_X64}")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(_os linux) ; set(_arch aarch64) ; set(_ext tar.gz); set(_sha "${ECO_PIN_JDK_SHA256_LINUX_AARCH64}")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND CMAKE_SYSTEM_PROCESSOR STREQUAL "arm64")
    set(_os mac)   ; set(_arch aarch64) ; set(_ext tar.gz); set(_sha "${ECO_PIN_JDK_SHA256_MAC_AARCH64}")
elseif(WIN32)
    set(_os windows); set(_arch x64)    ; set(_ext zip)   ; set(_sha "${ECO_PIN_JDK_SHA256_WINDOWS_X64}")
else()
    message(FATAL_ERROR "No pinned JDK for ${CMAKE_SYSTEM_NAME}/${CMAKE_SYSTEM_PROCESSOR}; add a row to cmake/EcoJdk.cmake")
endif()
string(REPLACE "+" "%2B" _tag "jdk-${ECO_PIN_JDK_VERSION}")
string(REPLACE "+" "_"   _fv  "${ECO_PIN_JDK_VERSION}")
set(_file "OpenJDK${ECO_PIN_JDK_FEATURE}U-jdk_${_arch}_${_os}_hotspot_${_fv}.${_ext}")
set(_url  "https://github.com/adoptium/temurin${ECO_PIN_JDK_FEATURE}-binaries/releases/download/${_tag}/${_file}")
set(_stamp "${ECO_JDK_DIR}/.eco-jdk-${ECO_PIN_JDK_VERSION}")      # re-fetch when the pin moves
if(NOT EXISTS "${_stamp}")
    file(REMOVE_RECURSE "${ECO_JDK_DIR}")
    eco_fetch("JDK ${ECO_PIN_JDK_VERSION}" "${_url}" "${_sha}" "${TOOLCHAIN_CACHE}/${_file}")
    file(ARCHIVE_EXTRACT INPUT "${TOOLCHAIN_CACHE}/${_file}" DESTINATION "${ECO_JDK_DIR}.tmp")
    file(GLOB _top LIST_DIRECTORIES true "${ECO_JDK_DIR}.tmp/*")    # jdk-27.0.1.1+4/ (mac: …/Contents/Home)
    file(RENAME "${_top}" "${ECO_JDK_DIR}")
    file(REMOVE_RECURSE "${ECO_JDK_DIR}.tmp")
    file(TOUCH "${_stamp}")
endif()
if(APPLE) set(ECO_JAVA_HOME "${ECO_JDK_DIR}/Contents/Home") else() set(ECO_JAVA_HOME "${ECO_JDK_DIR}") endif()
set(ECO_JAVA_EXECUTABLE  "${ECO_JAVA_HOME}/bin/java${CMAKE_EXECUTABLE_SUFFIX}"  CACHE FILEPATH "Pinned java")
set(ECO_JAVAC_EXECUTABLE "${ECO_JAVA_HOME}/bin/javac${CMAKE_EXECUTABLE_SUFFIX}" CACHE FILEPATH "Pinned javac")
set(ECO_JAVAP_EXECUTABLE "${ECO_JAVA_HOME}/bin/javap${CMAKE_EXECUTABLE_SUFFIX}" CACHE FILEPATH "Pinned javap")
```

Notes: a stamp keyed on the version (the elm tools use `if(NOT EXISTS bin)` because they never
move; a JDK pin will). ~140 MB per download; the cache dir keeps the archive. Never let a
system `java` on PATH silently substitute (cf. memory "link profile by user flag": no silent
switching).

**(c) Dockerfile layer** (separate from the TLA JRE, so CI can get it without `INSTALL_TLA`):

```dockerfile
# Pinned JDK for the JVM backend (javac/javap + running generated .jar files): deps/versions.env
# JDK_*; local-dev/build-images.sh passes them. INSTALL_JDK=0 skips it.
ARG INSTALL_JDK=1
ARG JDK_FEATURE
ARG JDK_VERSION
ARG JDK_SHA256_AMD64
ARG JDK_SHA256_ARM64
RUN set -eu; \
    [ "${INSTALL_JDK}" = "1" ] || exit 0; \
    case "$(dpkg --print-architecture)" in \
      amd64) A=x64;     S="${JDK_SHA256_AMD64}" ;; \
      arm64) A=aarch64; S="${JDK_SHA256_ARM64}" ;; \
      *) echo "no JDK pinned for $(dpkg --print-architecture)" >&2; exit 1 ;; \
    esac; \
    TAG="jdk-$(echo "${JDK_VERSION}" | sed 's/+/%2B/')"; \
    FILE="OpenJDK${JDK_FEATURE}U-jdk_${A}_linux_hotspot_$(echo "${JDK_VERSION}" | tr + _).tar.gz"; \
    curl -fsSL -o /tmp/jdk.tgz "https://github.com/adoptium/temurin${JDK_FEATURE}-binaries/releases/download/${TAG}/${FILE}"; \
    echo "${S}  /tmp/jdk.tgz" | sha256sum -c -; \
    mkdir -p /opt/jdk; tar -xzf /tmp/jdk.tgz -C /opt/jdk --strip-components=1; rm /tmp/jdk.tgz; \
    for t in java javac javap jar jshell; do ln -sf /opt/jdk/bin/$t /usr/local/bin/$t; done; \
    javac -version
```

Ordering/conflict: place it **after** the TLA block and decide `JAVA_HOME`. A JDK 27 runs TLC and
Apalache (they need ≥ 21), so the cleanest end state is to drop the separate JRE and point
`JAVA_HOME=/opt/jdk` (and the `tlc`/`apalache-mc` wrappers, which call `java` on PATH) at the JDK;
until then the `ln -sf` makes `/usr/local/bin/java` the JDK. Pass the args from
`local-dev/build-images.sh` (`--build-arg JDK_FEATURE="$(scripts/deps.sh get JDK_FEATURE)"` …).
Per memory: ask before editing `.github/workflows`; no model checks in CI. The CMake fetch (b)
should be skippable when `ECO_JAVA_HOME`/`-DECO_JAVA_EXECUTABLE=` already points at a JDK of the
pinned feature version (check `java -version` output in CMake), so the image's JDK is used
without a second 140 MB download.

---

## 6. Latest Java release (queried 2026-12-12, network OK)

`curl -sS https://api.adoptium.net/v3/info/available_releases` (saved in
`/tmp/jvm-plan/r4/adopt/releases.json`):

* `most_recent_feature_release`: **27** (GA)
* `most_recent_feature_version`: 28 (in development / EA, not GA), `tip_version`: 29
* `most_recent_lts`: **25**; `available_lts_releases`: 8, 11, 17, 21, 25
* `available_releases`: 8, 11, 16-27

`/v3/assets/latest/27/hotspot?os=<os>&architecture=<arch>&image_type=jdk` — release
**`jdk-27.0.1.1+4`** (semver 27.0.1+100000004) for every platform:

| Platform | URL | sha256 | size |
|---|---|---|---|
| linux x64 | https://github.com/adoptium/temurin27-binaries/releases/download/jdk-27.0.1.1%2B4/OpenJDK27U-jdk_x64_linux_hotspot_27.0.1.1_4.tar.gz | `005e57ee860978acfeeff1be2b30f770664fe2b941e9b803c61c76992086d107` | 142 746 421 |
| linux aarch64 | …/jdk-27.0.1.1%2B4/OpenJDK27U-jdk_aarch64_linux_hotspot_27.0.1.1_4.tar.gz | `fc6986815165fc9506eb6a01ace00942f5c91c993102355ab01cea3e2de9736d` | 141 655 252 |
| mac aarch64 | …/jdk-27.0.1.1%2B4/OpenJDK27U-jdk_aarch64_mac_hotspot_27.0.1.1_4.tar.gz | `bd5ff11de5e247372e8b27df700938bd02fe8fe81e24cd297e1daeb027d3151b` | 138 176 968 |
| windows x64 | …/jdk-27.0.1.1%2B4/OpenJDK27U-jdk_x64_windows_hotspot_27.0.1.1_4.zip | `e3e9ac4d0f9213ae8b79021063bcfe3111aabf42b94b9a28e836fe75e719fd87` | 142 778 498 |

(`…` = `https://github.com/adoptium/temurin27-binaries/releases/download`.)

For comparison, LTS 25 linux x64: `jdk-25.0.5.1+2`,
https://github.com/adoptium/temurin25-binaries/releases/download/jdk-25.0.5.1%2B2/OpenJDK25U-jdk_x64_linux_hotspot_25.0.5.1_2.tar.gz,
sha256 `760f91b22c3efc9bd1b64ff950598231be82928cc807e30691a0e7a2995a62c0`.

Class-file major version = feature + 44: **Java 27 → 71**, Java 25 → 69, Java 21 → 65 (matches
the Dockerfile's "Java 21+ (class file 65)" note, line 117). Implication: classes stamped 71 will
**not** load on the JRE 21 now on PATH (`java -version`: Temurin 21.0.12.1+1, no `javac`). Make
the emitted major version a writer parameter (e.g. target 65 or 69 unless a 27-only feature is
needed); since major ≥ 50/51 the writer must emit `StackMapTable` frames (the verifier requires
them), which is the main non-trivial part of a hand-written class writer.

---

## 7. C++ facilities for a class-file / jar writer, and conventions

### 7.1 Facilities in tree

* **CRC-32 (ZIP polynomial)**: `llvm::crc32(ArrayRef<uint8_t>)` and incremental
  `llvm::crc32(uint32_t, ArrayRef<uint8_t>)` in `/opt/llvm-mlir/include/llvm/Support/CRC.h:24,28`
  (LLVMSupport; LLVM implements it itself when zlib is off). Do **not** use
  `runtime/src/allocator/Crc32c.cpp` — that is CRC-32C (Castagnoli), over String units.
* **Compression**: our LLVM is built with `LLVM_ENABLE_ZLIB 0` and `LLVM_ENABLE_ZSTD 0`
  (`/opt/llvm-mlir/include/llvm/Config/llvm-config.h:96,99`; `LLVMConfig.cmake:204,210`), so
  `llvm::compression::zlib` is unavailable. System zlib is in the image (`zlib1g-dev`,
  Dockerfile:33) and already used by `system-kernel-cpp` (Stream/ZlibFeed.hpp, WsDeflate.cpp) and
  linked as `-lz` by the native driver (`EcoNativeDriver.cpp:694, 1270`); libzip is vendored only
  for eco-kernel (`eco-kernel-cpp/CMakeLists.txt:44-90`). Not needed for a stored jar.
* **Byte writing**: `llvm::raw_ostream` / `raw_svector_ostream` / `raw_fd_ostream`,
  `llvm::support::endian::Writer(os, llvm::endianness::big)` (`llvm/Support/EndianStream.h`) for
  class files (big-endian u1/u2/u4), `llvm::support::endian::write32le/16le` for ZIP
  (little-endian), `llvm::FileOutputBuffer` (`llvm/Support/FileOutputBuffer.h`) for atomic output,
  `llvm::ConvertUTF*` for modified-UTF-8 if needed, `mlir::openOutputFile` /
  `llvm::ToolOutputFile` (`ecogen.cpp:118-133` uses it).
* **A STORED-only ZIP/jar writer needs nothing else**: per entry a local file header (sig
  0x04034b50, version 10/20, flags 0 — *no* data descriptor bit, because `java.util.zip`
  `ZipInputStream` refuses STORED entries whose sizes aren't in the local header — method 0, DOS
  time/date, CRC-32, compressed = uncompressed size, name) + data; then central directory entries
  (0x02014b50) and the end-of-central-directory record (0x06054b50); ZIP64 only beyond 65 535
  entries / 4 GiB. A runnable jar wants `META-INF/MANIFEST.MF` as the first (or second after the
  `META-INF/` dir) entry with `Manifest-Version: 1.0` and `Main-Class: …` (CRLF line ends, trailing
  newline). Verify with the pinned `jar tf`, `javap -v -c`, and `java -Xverify:all -jar`
  (`-Xverify` is deprecated but still honoured; plain runs verify app classes anyway).

### 7.2 Conventions an implementer must follow

* **C++ style** (`/work/STYLE.md`): C++20; header guards `ECO_<FILENAME>_H` (or `#pragma once`,
  match the directory); files/classes PascalCase, functions camelCase, members/locals
  snake_case; 4-space indent, braces on the same line, 120 soft / 140 hard columns; every
  class/struct gets a `/** */` doc comment, every public method a `//` comment, fields inline `//`
  comments, `// ========== Section ==========` headings; comments are full sentences ending in
  periods; exceptions only for allocation failure, `assert`/`static_assert` for invariants, early
  return / `nullptr` for recoverable errors. In practice `runtime/src/codegen` mixes LLVM style
  (2-space in `ecogen.cpp`, `EcoOps.cpp`) and 4-space (`ecoc.cpp`, `EcoPipeline.cpp`); new files
  should follow STYLE.md (4 spaces) like `ecoc.cpp`. File headers use the
  `//===- name - description ---===//` banner with a prose overview (see `ecoc.cpp:1-31`).
  MLIR code is compiled with LLVM's `-fno-exceptions` unless the target opts in (ecoc does:
  `-fexceptions` + `eco_drop_no_exceptions_define`), so the JVM writer should avoid exceptions.
* **Invariants** (`/work/design_docs/invariants.csv`, 840 lines): **semicolon-separated**,
  header `id;phase;category;status;description;source`; `#` comment lines group sections
  (`# ===…`, `# MLIR CODEGEN PHASE - …`, cross-phase last). `status` ∈ enforced (343), tested (66),
  documented (58), implemented (14), retired (7), implied, structural. Prefix scheme:
  `<AREA>_<NNN>` with 3-digit numbers (`CGEN_`, `HEAP_`, `REP_<sub>_`, `FORBID_<sub>_`, `MONO_`,
  `LSS_`, `BFOPS_`, `SPAN_`, `PORT_`, `SYS_`, `JSGEN_` …); retired ids are never reused (see the
  LSS_012 note). Samples:
  ```
  REP_ABI_001;CrossPhase;ABI;enforced;At all function call boundaries (kernel or compiled), every parameter and result whose monomorphized Elm type is Int, Float, or Char is passed and returned as a pass-by-value MLIR primitive (Int→i64, Float→f64, Char→i32 …) …;…
  CGEN_011;MLIR_Codegen;Functions;enforced;Every function referenced by eco.call must have a corresponding func.func definition or declaration in the module … the UndefinedFunction pass validates this invariant …;…
  JSGEN_001;JS_Codegen;KernelOverrides;enforced;Stock kernel code in JavaScript output (elm/core, elm/bytes, elm/json, ...) is changed only by kernel overrides …;…
  ```
  A JVM backend's rules would follow the `JSGEN_` precedent: e.g. `JVMGEN_001;JVM_Codegen;<Category>;
  documented;…;runtime/src/codegen/jvm/…`, in a new `# JVM CODEGEN PHASE - …` section. Per
  CLAUDE.md, read the REP_*/CGEN_*/HEAP_*/FORBID_* rows before touching codegen; key: only
  Int/Float/Char are unboxed in heap fields and closures, Bool is always `!eco.value` in storage.
* **Plans** (`/work/CLAUDE.md`): every `plans/*.md` starts with YAML front matter `status:` (done |
  partial | not-started | superseded | abandoned), `updated: YYYY-MM-DD`, `remaining:` iff
  partial, `superseded_by:` iff superseded; update `status`/`updated` when work lands or is dropped.
* **Commits** (`/work/GITSTYLE.md`): imperative capitalized subject, no period, ~50-70 chars, no
  scope prefixes/tags/ticket numbers, names the concrete thing; blank line; body wrapped at 100
  columns, present tense, one paragraph per concern, explains why; **no AI attribution trailers**
  (no `Co-Authored-By:` an AI, no `Claude-Session:`, no "Generated with"). Per memory: write commit
  messages only when asked.
* **Tests**: run the suites once, `… 2>&1 | tee /tmp/test_output.txt`, inspect the file (CLAUDE.md).

---

## 8. Hooking a JVM E2E runner into CMake

Existing sibling runners:

* **JIT E2E** (the `test` binary, `test/CMakeLists.txt:119`; harness `test/ElmE2ETestBase.hpp`):
  compiles via Stage 1 `compiler/bin/index.js` (guida.js), runs MLIR in-process via EcoRunner;
  run by `check`/`full`/`run-tests` with `TEST_FILTER`. Shadow trees
  `${CMAKE_BINARY_DIR}/test/<pkg>/` (elm.json copy + `src` link) per package in
  `ELM_TEST_PACKAGES` (15-71).
* **AOT E2E** (`test/aot_e2e_main.cpp`, 908 lines; CMake 485-563 inside `if(NOT WIN32)`):
  `add_executable(aot-e2e-runner aot_e2e_main.cpp …/platform/Spawn.cpp)`, C++20, `-fexceptions`,
  `REPO_ROOT`/`BUILD_DIR`/`AOT_PORT_HOST` compile definitions, OpenSSL for the in-process HTTP test
  server; parallel shadow tree `${CMAKE_BINARY_DIR}/test/aot-e2e/<pkg>/` (98-113) with only the
  inner `eco-stuff`/`elm-stuff` in `ADDITIONAL_CLEAN_FILES` (never the scaffold, 527-536);
  per test: Stage 3 `eco-boot-2-runner.js make --optimize --builddir=aot_e2e_<stem> --kernel-package
  eco/compiler --local-package=eco/kernel=… --output=<x.mlir>` → `eco-boot-native <x.mlir> -o <elf>`
  (`ECO_AOT_EXTRA_FLAGS` hook) → run, check `-- CHECK:`/`-- CHECK-NOT:` (`test/CheckPatterns.hpp`),
  `-- SKIP-AOT: <reason>`, `-- XFAIL-NATIVE:`, `-- LINUX-ONLY:`; concurrency `AOT_E2E_JOBS` (4);
  target `run-aot-e2e` (562-570): `COMMAND sh -c "$<TARGET_FILE:aot-e2e-runner>
  $${TEST_FILTER:+--filter "$$TEST_FILTER"}"`, `DEPENDS aot-e2e-runner aot-port-host
  ${AOT_E2E_BOOTSTRAP_DEPS}` (file paths, because `compiler/` is added after `test/`),
  `WORKING_DIRECTORY ${CMAKE_BINARY_DIR}`, `USES_TERMINAL`. It is **not** part of `full`.
* **JS E2E** (`test/scripts/run-js-e2e.js`, Node, no deps): mirrors projects into
  `<build>/test/js-e2e/<name>/project`, compiles with Stage 1 to `.js`, runs with node, same
  directives plus `-- SKIP-JS:`; target `run-js-e2e` in `compiler/CMakeLists.txt:303-309`
  (`DEPENDS guida`), added to `full` through `set(_full_js_e2e COMMAND ${CMAKE_COMMAND} --build …
  --target run-js-e2e …)` (`CMakeLists.txt:1795-1803`, used at 1859).
* Optional-suite pattern in `full`: `set(_full_max_smoke)` / `if(TARGET run-max-smoke) set(…
  COMMAND ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-max-smoke) endif()`
  (1809-1812, used at 1862).

Recommended wiring for a JVM runner:

1. Tool target `eco-jvmc` in `runtime/src/codegen/CMakeLists.txt` (§2.3), in ALL.
2. Runner: the cheapest first cut is a Node script `test/scripts/run-jvm-e2e.js` modelled on
   `run-js-e2e.js` (Stage 1 compile to bytecode `.mlir` — no Stage 2/3 needed, as §1.3 shows —
   then `eco-jvmc x.mlir -o x.jar`, then `${ECO_JAVA_EXECUTABLE} -jar x.jar`, CHECK directives,
   new `-- SKIP-JVM: <reason>` directive). Alternative: a C++ `jvm-e2e-runner` copied from
   `aot_e2e_main.cpp` (reuses CheckPatterns.hpp, TestHttpServer, spawn helpers) with a shadow tree
   `${CMAKE_BINARY_DIR}/test/jvm-e2e/<pkg>/`. Use a per-test `--builddir=jvm_e2e_<stem>`.
3. Target, in `test/CMakeLists.txt` (C++ runner) or `compiler/CMakeLists.txt` (Node runner, next to
   `run-js-e2e`, where `guida` is visible as a target):
   ```cmake
   if(ECO_JVM AND NOT WIN32)
     add_custom_target(run-jvm-e2e
       COMMAND ${CMAKE_COMMAND} -E env GUIDA_JS_PATH=${BUILD_XHR_DIR}/bin/guida.js
               ECO_JVMC=$<TARGET_FILE:eco-jvmc> JAVA=${ECO_JAVA_EXECUTABLE}
               sh -c "${NODE_EXECUTABLE} ${CMAKE_SOURCE_DIR}/test/scripts/run-jvm-e2e.js --build-dir ${CMAKE_BINARY_DIR} --repo-root ${CMAKE_SOURCE_DIR} $\${TEST_FILTER:+--filter \"$$TEST_FILTER\"}"
       DEPENDS guida eco-jvmc
       COMMENT "Running the Elm E2E tests on the JVM target"
       USES_TERMINAL)
   endif()
   ```
4. `full`: add `set(_full_jvm_e2e)` / `if(TARGET run-jvm-e2e) set(_full_jvm_e2e COMMAND
   ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target run-jvm-e2e) endif()` and splice
   `${_full_jvm_e2e}` after `${_full_js_e2e}` once the suite is green; until then keep it a
   standalone target like `run-aot-e2e`. `check` only rebuilds and runs `test/test`; leave it alone.
5. Codegen-level golden tests: `test/codegen/*.mlir` (393 files) are hand-written MLIR run by the
   `test` binary through EcoRunner; a JVM equivalent (`eco-jvmc` on a `.mlir`, `javap`/run, FileCheck
   style patterns) could reuse those inputs.

---

## Scratch artefacts

`/tmp/jvm-plan/r4/AddTest.mlir` (bytecode), `/tmp/jvm-plan/r4/AddTest.text.mlir` (text),
`/tmp/jvm-plan/r4/make-bc.log`, `/tmp/jvm-plan/r4/adopt/*.json` (Adoptium API responses),
`/tmp/jvm-plan/r4/elmpkg/` (shadow project), `/tmp/jvm-plan/r4/ecohome/` (private ECO_HOME copy).
