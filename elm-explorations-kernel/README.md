# elm-explorations kernels

The native (C++) and JVM (Java) kernels of the five `elm-explorations/*` packages:

| Elm package | Version | Kernel modules | C++ folder | Java package |
|---|---|---|---|---|
| `elm-explorations/linear-algebra` | 1.0.3 | `MJS` | `src/linear-algebra/` | `eco.kernel.explorations.linearalgebra` |
| `elm-explorations/webgl` | 1.1.3 | `WebGL`, `Texture` | `src/webgl/` | `eco.kernel.explorations.webgl` |
| `elm-explorations/test` | 2.2.1 | `Test`, `HtmlAsJson` | `src/test/` | `eco.kernel.explorations.test` |
| `elm-explorations/markdown` | 1.0.0 | `Markdown` | `src/markdown/` | `eco.kernel.explorations.markdown` |
| `elm-explorations/benchmark` | 1.0.2 | `Benchmark` | `src/benchmark/` | `eco.kernel.explorations.benchmark` |

Java package names cannot contain `-`, so linear-algebra's is `linearalgebra`.

This folder is **not an Elm package**. The packages' Elm sources and JS kernel files come from the
package registry, like every `elm/*` package; eco's JavaScript target uses those JS kernels as they
are. Only the native archives ship in the bundle, and the Java classes in `eco-runtime.jar`. The plan
of the series is `plans/eco-0.3.0-elm-explorations.md`; this folder, its wiring and the checklist
below are its sub-plan 01.

## Layout

```
elm-explorations-kernel/
  CMakeLists.txt                one static library per kernel module, ElmExplorations_<Module>
  README.md                     this file, with the kernel-wiring checklist
  LIBRARY_DEPENDENCIES.md       third-party code
  src/
    ExplorationsKernelExports.h one C-linkage export header for every module
    linear-algebra/  webgl/  test/  markdown/  benchmark/
  jvm/src/eco/kernel/explorations/
    linearalgebra/  webgl/  test/  markdown/  benchmark/
  vendor/                       third-party sources
```

## How the kernels are found

- **Symbols.** A kernel function `Elm.Kernel.<Module>.<name>` is the C symbol
  `Elm_Kernel_<Module>_<name>`, the prefix of the `elm/*` kernels (`elm-kernel/`), because the
  packages' author is a kernel author like `elm` (`Pkg.isKernel`). A module here must therefore never
  share its name with an `elm-kernel` module; `test/scripts/check-kernel-homes.sh` checks it.
- **Native.** `ECO_EXPLORATIONS_KERNEL_MODS` (`runtime/src/codegen/CMakeLists.txt`) lists the
  modules. Every consumer of the kernel module lists walks it: the AOT link line
  (`EcoBootConfig.h` `elmExplorationsLibs()` / `glibcElmExplorationsLibs()`, used by
  `EcoNativeDriver.cpp`), the eco-boot-native dependencies, the four bundle install blocks of the
  root `CMakeLists.txt` (musl release, macOS, Windows, the glibc output-runtime tree), the `eco` link
  (`compiler/CMakeLists.txt` `eco_apply_unified_link`) and the JIT test hosts
  (`test/CMakeLists.txt` `eco_test_link_eco_system`, which whole-archives the libraries so the JIT
  finds their symbols by `dlsym`; there are no `KERNEL_SYM` rows for them in `RuntimeSymbols.cpp`).
- **JVM.** `kernelBindingRules()` in `runtime/src/codegen/jvm/JvmSymbols.cpp` binds
  `Elm_Kernel_<Module>_<name>` to `eco.kernel.explorations.<jpkg>.<Module>.<name>` when an
  explorations row lists `<Module>`. There is one row per package, each with a non-empty module list,
  all **before** the `Elm_Kernel_` catch-all `{"Elm_Kernel_", "eco/kernel/elm/", "", "", {}}`, which
  binds every other module to `eco.kernel.elm.<Module>`. `test/scripts/jvm-check-kernel-table.py`
  (run by `check-jvm`) checks the rows, their copies in `test/scripts/jvm-check-kernel-abi.sh` and
  `test/scripts/jvm-e2e/report.js`, the packages and the jar.
- **Inventory.** `python3 scripts/explorations-kernel-inventory.py --allow-missing` lists every kernel
  function of the five packages with its native, JVM and `design_docs/elm_kernel_functions.csv`
  status.
- **A kernel the compiler calls.** Both monomorphization engines turn a `[glsl| |]` shader literal into a
  call of `Elm.Kernel.WebGL.shader` (source, attribute names, uniform names), which no package source
  names; it is implemented beside the webgl kernels and has a CSV row, but the inventory, which counts
  package references, does not list it (plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md).

## Tests

- `test/elm-explorations`: plain programs that behave the same under eco and Elm 0.19.1. They run on
  the native JIT and AOT, the JVM, eco's JS target and stock Elm; expected output is recorded from
  stock Elm (`node test/scripts/run-elm-e2e.js --project elm-explorations --record <Test>`).
- `test/eco-elm-explorations`: eco-specific programs, with `eco/system` and `eco/experimental` as
  local packages. They run on the native JIT and AOT, the JVM and eco's JS target.
- `test/eco-divergence`: differences from Elm, with a `-- DIVERGENCE:` line
  (`design_docs/elm-divergence.md`). Its `elm.json` has the five packages and `eco/system`.

Every compiler downloads the packages on first use, so the first run of these suites needs the
network (eco's `~/.eco`, the JVM runner's private home, the stock runner's `ELM_HOME`).

## The kernel-wiring checklist

Every change that adds a kernel function follows these steps. `<pkg>` is the folder (`webgl`),
`<jpkg>` the Java package (`webgl`), `<Module>` the kernel home (`WebGL`), `<name>` the function.

**Once per module:**

1. Append `<Module>` to `ECO_EXPLORATIONS_KERNEL_MODS` (`runtime/src/codegen/CMakeLists.txt`).
2. Add `elm_explorations_module(<Module> src/<pkg>/<Module>Exports.cpp [more .cpp])` to
   `elm-explorations-kernel/CMakeLists.txt`, followed by
   `target_link_libraries(ElmExplorations_<Module> PRIVATE ElmKernel_<X> ...)` for the Elm kernel
   archives whose symbols it calls (never `PUBLIC ElmKernel`). Re-run `cmake --preset build`.
3. Add or extend the JVM row `{"Elm_Kernel_", "eco/kernel/explorations/<jpkg>/", "", "",
   {"<Module>", ...}}` in `kernelBindingRules()` (`runtime/src/codegen/jvm/JvmSymbols.cpp`),
   before the `Elm_Kernel_` catch-all; mirror it in the tables of
   `test/scripts/jvm-check-kernel-abi.sh` (`explPkg`, a `split` line per package) and
   `test/scripts/jvm-e2e/report.js` (`EXPLORATIONS_MODULE_PACKAGE`); add a `// MAP:` line to
   `test/jvm/lowering/kernel-binding.mlir`.
4. Create `elm-explorations-kernel/jvm/src/eco/kernel/explorations/<jpkg>/<Module>.java`
   (`public final class <Module>`, private constructor, a header comment naming the C++ file it
   ports, as `elm-kernel/jvm/src/eco/kernel/elm/Regex.java` does).

**Per function:**

5. Declare `Elm_Kernel_<Module>_<name>(...)` in `src/ExplorationsKernelExports.h`, under the
   module's section. Parameters and result follow the compiler's ABI (`elm-kernel/src/KernelExports.h`):
   `int64_t` for Int, `double` for Float, a Char received as `uint64_t` (low 32 bits used) and
   returned as `uint32_t`, `HPtr` for everything else, Bool included (REP_ABI_001, KERN_006). The
   parameter count is the arity of the kernel's alias annotation in the package, or of its
   reference's type when it has no alias (MONO_037).
6. Define it in `src/<pkg>/<Module>Exports.cpp` inside `extern "C"`; helpers stay in an anonymous
   namespace (only `Elm_Kernel_*` may be an unmangled C name: `check-kernel-c-symbols.sh`). Follow
   `design_docs/theory/kernels/kernels.md`: root heap values across every allocation and every call
   into Elm (`Elm::StackRootGuard`; one `RootedSlots` record for a buffer), no C++ pointer in a heap
   object, IO only inside a Task binding (`Elm::Platform::makeBinding`,
   `runtime/src/platform/TaskBinding.hpp`; KERNEL_TASK_IO_001), closures applied through
   `eco_apply_closure`. Primitive boxes are forbidden at run time: an Int, Float or Char goes in a
   heap field or result in its unboxed form.
7. Write the Java twin as a `public static` method of the same name (`name_` for a Java reserved
   word), with the descriptor the ABI gives (`long`, `double`, `int`, else `Object`). It ports the
   C++, not the JS, and its output equals the C++ byte for byte (JVM_KERN_001, JVM_KERN_002).
8. A browser-only function that has no counterpart follows D9 of `plans/kernel-lib-bug-fixes.md`
   (`elm-kernel/src/NotSupportedNatively.hpp`): a Task that can fail fails, anything else calls
   `unsupportedNatively("<Elm function>")`; for webgl, the series' decision D2 (values are built,
   `toHtml` renders an empty `<canvas>`, `Texture.load` fails) overrides this.

**Compiler tables** (`compiler/src/Compiler/IR/Kernel/Visibility.elm`):

9. Every type the C++ builds or reads by layout, and every dummy single-constructor type of a
   module that imports a kernel, goes in `kernelOwned`, with a comment citing the C++ file. A
   dummy type also goes in `opaqueTypes`, and in `functionBearingTypes` if its values hold
   closures. Run `python3 scripts/check-kernel-opaque.py` (it scans `~/.eco/*/packages`) and make
   it pass.
10. Add a `kernelUse` entry: in `transparentKernels` if the C++ never builds or looks inside a
    custom value, else in `inspectingKernels` with the types it builds or reads (records it reads
    by field index count: their field order is alphabetical; a `Maybe` it reads is
    `( "elm/core:Maybe", "Maybe" )`). Building a kernel-owned dummy type, a `Task` or a
    virtual-dom node counts as building it: the precedents are `Scheduler.succeed`
    (`Inspects [Task]`), the Json decoder builders (`Inspects [Decoder]`) and `VirtualDom.node`
    (`Inspects` eco/system `Html.Dom` `Node`, `Maybe`, `VirtualDom` `Node`). Cite the C++ file in
    the comment.
11. Facts (`Facts.elm`), lambda-set licenses (`KernelSetFacts.elm`) and types (`KernelTypes.elm`)
    are optional; a kernel without a row is treated conservatively. Add one only with the audit
    the module requires; a license needs lines in `kernel-license-files.csv` and
    `kernel-license-audit.csv`, which `check-kernel-license-manifest.sh` checks.

**Bookkeeping and tests:**

12. Update the function's row in `design_docs/elm_kernel_functions.csv`: `C++ Export` `yes`,
    `Referenced From` without "(not installed)", `Visibility` the `kernelUse` verdict
    (`Transparent` or `Inspects`), `Inspected Types`, `C++ Body` (`path:line`), `Evidence` (one
    sentence on what the body reads and builds).
13. Add E2E tests: a behaviour Elm shares goes in `test/elm-explorations` with CHECK lines
    recorded from stock Elm (`node test/scripts/run-elm-e2e.js --project elm-explorations --record
    <Test>`); an eco-specific one in `test/eco-elm-explorations` (record from the JS target with
    `run-js-e2e.js --record` where the JS target is the reference); a difference from Elm in
    `test/eco-divergence` with a `-- DIVERGENCE:` line. Use `-- SKIP-JS:` only where the behaviour
    exists natively only, with the reason; use `-- JS-ONLY:` for a test of the JS target's own
    behaviour. Native JIT and AOT skip it, and so does the JVM runner
    (`test/scripts/jvm-e2e/directives.js` applies `JS-ONLY` as a skip, "as native"), so no
    `-- SKIP-JVM:` is needed; `run-elm-e2e.js` (stock Elm) ignores it, so such a test lives in
    `test/eco-elm-explorations`, which stock Elm does not run.
14. Run `python3 scripts/explorations-kernel-inventory.py --allow-missing` and check the new rows.
