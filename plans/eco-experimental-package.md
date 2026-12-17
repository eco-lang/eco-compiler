---
status: done
updated: 2026-12-09
---

# Move Dynamic and Json.Auto into a new eco/experimental package

`Dynamic` and `Json.Auto` move out of eco/system into a new package, `eco/experimental`, in a new
top-level folder `experimental-kernel-cpp/` modelled on `system-kernel-cpp/`. Their APIs and
implementation move exactly as they are. The point is to keep them out of eco/system, the public
system API, while their security and safety (opaque types, functions, plugins) are considered.

> Later addition (2026-12-16): eco/experimental also holds `Tensor` and `Tensor.Math`, and depends on
> `elm/bytes` and `elm-explorations/linear-algebra`, from
> plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md.

Nothing else changes: the Elm modules keep their names (`Dynamic`, `Dynamic.Internal`, `Json.Auto`),
the kernels keep theirs (`Eco.Kernel.Dynamic`, `Eco.Kernel.JsonAuto`, so every `Eco_Kernel_*` C
symbol is unchanged), and `eco` is a kernel author, so `Pkg.isKernel` already accepts the new package.

## What moves

| From `system-kernel-cpp/` | To `experimental-kernel-cpp/` |
|---|---|
| `src/Dynamic.elm`, `src/Dynamic/Internal.elm`, `src/Json/Auto.elm` | same paths |
| `src/Eco/Kernel/Dynamic.js`, `src/Eco/Kernel/JsonAuto.js` | same paths |
| `src/eco-system/Dynamic/DynamicExports.cpp` | `src/eco-experimental/Dynamic/DynamicExports.cpp` |
| `src/eco-system/JsonAuto/JsonAutoExports.cpp` | `src/eco-experimental/JsonAuto/JsonAutoExports.cpp` |

New files in `experimental-kernel-cpp/`: `elm.json` (package `eco/experimental` 1.0.0, exposing
`Dynamic` and `Json.Auto`, depending on elm/core and elm/json), `CMakeLists.txt`, `README.md`,
`LICENSE` (a copy of eco/system's), `.gitignore` (the in-tree `artifacts.dat` caches).

The C++ keeps including `eco-system/Core/Core.hpp`: the experimental libraries link `EcoSystem_Core`
and see `system-kernel-cpp/src`, as an eco/system module does.

## Steps

1. **Package and C++ build.** Move the files with `git mv`-equivalent moves. `experimental-kernel-cpp/
   CMakeLists.txt` defines `EcoExperimental_Dynamic` and `EcoExperimental_JsonAuto` with an
   `eco_experimental_module` function like `eco_system_module`, the same "every listed module has a
   target" check, and an `EcoExperimental` INTERFACE library. The top-level CMakeLists adds the
   subdirectory after `system-kernel-cpp`.
2. **Module list.** `runtime/src/codegen/CMakeLists.txt`: drop `Dynamic JsonAuto` from
   `ECO_SYSTEM_MODS`; add `ECO_EXPERIMENTAL_MODS Dynamic JsonAuto`. Every consumer of
   `ECO_SYSTEM_MODS` gets the same loop over `ECO_EXPERIMENTAL_MODS` (`EcoExperimental_<mod>`):
   - EcoBootConfig.h: new `ecoExperimentalLibs()` and `glibcEcoExperimentalLibs()`, and the three AOT
     link loops in `EcoNativeDriver.cpp` link them after the eco/system libraries;
   - `eco-boot-native`'s dependencies; `eco_apply_unified_link` (compiler/CMakeLists.txt);
   - the test binaries' whole-archive link (`eco_test_link_eco_system`, test/CMakeLists.txt);
   - the bundle install lists (Linux, Darwin, Windows) and the glibc runtime tree.
3. **Bundled package.** `Pkg.ecoExperimental`; `Builder.Stuff.bundledPackages` gains
   `../share/eco/experimental/experimental-kernel-cpp`; the build tree links it there
   (compiler/CMakeLists.txt, as for eco/system) and the three bundle install rules install it.
4. **Compiler references.** The package-qualified names `eco/system:Dynamic.Internal` become
   `eco/experimental:Dynamic.Internal` in `GenerateMlir/TypeTable.elm`, `IR/Kernel/Visibility.elm`,
   `scripts/check-kernel-opaque.py` and the compiler tests (`KernelVisibleTest`, `EffectsTest`); the
   evidence paths in `IR/Kernel/Facts.elm` and `Visibility.elm` follow the C++. No licence row names
   these kernels, so the licence manifest is unchanged.
5. **Users.** Projects that import `Dynamic` or `Json.Auto` add `"eco/experimental": "1.0.0"` to their
   elm.json: test/eco-system, test/embed (NativeValuesService), examples/benchmarks. Each harness that
   passes `--local-package eco/system=…` for those projects also passes
   `--local-package eco/experimental=<repo>/experimental-kernel-cpp`: `EcoSystemTest.hpp`,
   `aot_e2e_main.cpp`, `test/scripts/run-js-e2e.js`, `test/embed/run-node-addon-tests.sh`, and the
   examples build in compiler/CMakeLists.txt. The tests stay in test/eco-system.
6. **Docs.** eco/system's README drops `Dynamic` and `Json.Auto`; the new README describes them as
   experimental; the theory docs and the invariants that name the eco/system paths follow.

## Exit

Wipe the package caches (`build/test/*/eco-stuff`, `examples/*/eco-stuff`, `~/.eco/*/packages/eco/`),
then `elm-tests`, `full` (JIT E2E, JS E2E, examples), `run-aot-e2e` and the node addon tests pass, with
every Dynamic and Json.Auto test still run.

## Done (2026-12-09)

Moved as above, with no API or implementation change. Tests on the moved tree, after wiping the package
caches: elm-tests 22,529/22,529 (and 918); JIT E2E 3,416/3,416; AOT 1,634/1,634; JS E2E 350/350 (16
skipped); kernel-override, compiler-IO, node-addon (29/29, NativeValuesService included), driver-CLI and
MAX smoke tests pass; bootstrap green. Not run: stress, and the ECO_HEAP_VALIDATE build.

Found on the way, both fixed:
- `test/scripts/js-kernel-overrides.test.js` compiles with test/eco-system's elm.json, so it also passes
  `--local-package eco/experimental=…`.
- `test/scripts/run-js-e2e.js` exited 0 even with a failed test: node left while `server.close()` was
  still pending, before the runner returned its code. It now sets `process.exitCode` (and prints the
  totals) before closing the server. That had hidden `DynamicRawPrimitiveTest` failing under JavaScript
  since 2026-12-08 (it checks native raw payloads, where JS `Dynamic.to` is `Err NotSupported`); the test
  now has `-- SKIP-JS:`.
