# Bootstrap Process

The Eco compiler bootstraps through 9 stages. Stages 1–4 produce a fixed-point JS compiler; stage 5 uses it to emit MLIR for the native code path; stage 6 compiles that MLIR to a native ELF executable; stages 7–8 use the native compiler to self-compile and verify a native fixed point. Stage 9 fuses the front-end and the lowering back-end into a single user-facing `eco` binary that is a drop-in replacement for `elm make`.

Each stage has a dedicated CMake target. Building any later stage's target transitively builds all preceding stages, so a clean tree can run the whole chain with a single `cmake --build build --target bootstrap`.

Two E2E test gates fail-fast on backend regressions: **Gate A** after Stage 1 runs the JIT E2E suite through Stage 1's `guida.js` (driven by `compiler/bin/index.js`); **Gate B** after Stages 3+4 runs the AOT E2E suite. Either gate's failure pins the regression to the stages preceding it, before further self-compile cycles burn.

## Prerequisites

One-time CMake configure (only on a fresh checkout or after touching CMake itself):

```bash
cmake --preset build
```

Node.js needs a large heap for self-compilation (Stages 2+). The CMake recipes pin it themselves (`--max-old-space-size=16384`, V8's maximum); to match them when running a stage by hand:

```bash
export NODE_OPTIONS="--max-old-space-size=16384"
```

## Stages

### Stage 1: Stock Elm compiler → `guida.js`

The stock Elm compiler (a SHA256-pinned 0.19.1 binary fetched by `compiler/cmake/toolchain.cmake` into `build/toolchain/bin/`) compiles the Eco compiler source.
The compiler does its IO through eco/system and uses eco/kernel for MVars, GC, hashing and crashes. Stock
Elm cannot compile either package's kernel code, so Stage 1 compiles stock-Elm copies of the modules the
compiler and its tests import (`compiler/scripts/make-stage1-kernels.js`, into
`build/compiler/build-xhr/src-stage1`), whose kernel references are `Debug.todo` stubs.
`compiler/scripts/post-process-stock-elm.js` then links both packages' own JavaScript kernels into
`guida.js` in place of the stubs, as eco's JS backend does for Stages 2–5, and applies the kernel overrides
(plans/stage1-direct-kernel-linking.md). The elm-test bundle gets the same post-processing, through
`compiler/scripts/elm-stock-post-processed`, which the `elm-tests` target gives elm-test-rs as its compiler.
This stage builds **without** `--optimize` because the stubs use `Debug.todo` (which is forbidden by
`--optimize`). From Stage 2 the packages are compiled directly, so `--optimize` is on.

```bash
cmake --build build --target guida
```

Output: `build/compiler/build-xhr/bin/guida.js`

### Gate A: JIT E2E test suite

With `guida.js` built, run the JIT E2E suite. The JIT runner compiles each Elm test through Stage 1's `compiler/bin/index.js` — a Node wrapper that loads `guida.js` — then JITs the resulting MLIR. This validates Stage 1's frontend plus the entire MLIR-codegen + runtime + JIT stack BEFORE we burn cycles on Stages 2–5's self-compiles. A failure here is localised to Stage 1 or the runtime, not a downstream self-compile interaction.

The `full` target wraps clean + default-ALL rebuild (which includes Stage 1) + JIT E2E, so it is the one-shot equivalent of running Gate A from a dirty tree:

```bash
cmake --build build --target full
```

Right after the JIT E2E suite, `full` runs the eco-run quick leg, `run-jit-run-e2e-quick`
(plans/eco-run-jit-10-parity-gate.md): about 140 programs of `test/eco-run-quick.txt` under
`eco-run` on the MLIR the suite just wrote, the process-behaviour script and the negative
controls.

### Stage 2: `guida.js` self-compiles → `eco-boot.js`

The stock-Elm-built compiler compiles itself, now compiling eco/system and eco/kernel as packages, producing a compiler that uses `Eco.Kernel.*` directly.

```bash
cmake --build build --target eco-boot
```

Output: `build/compiler/build-kernel/bin/eco-boot.js`

### Stages 3 & 4: Fixed-point verification

Two more self-compilation rounds verify the compiler reproduces itself identically:

- **Stage 3**: `eco-boot.js` compiles itself → `eco-boot-2.js`
- **Stage 4**: `eco-boot-2.js` compiles itself → `eco-boot-3.js`, then diffs `eco-boot-2.js` against `eco-boot-3.js` — they must be identical (fixed point reached).

```bash
cmake --build build --target eco-boot-verify
```

### Gate B: AOT E2E test suite

With `eco-boot-2.js` produced and verified, run the AOT E2E suite. It compiles each Elm E2E test via Stage 3's `eco-boot-2.js`, lowers to native ELF via `eco-boot-native`, runs the binary, and verifies stdout against `-- CHECK:` patterns. This is the earliest valid point for the AOT gate: failures here pin a regression to Stage 5's MLIR-codegen or to `eco-boot-native` itself, before Stages 5–8's self-compile cycles.

```bash
cmake --build build --target run-aot-e2e
```

Outputs land under `build/test/aot-e2e/<pkg>/` so they coexist with the JIT E2E outputs at `build/test/<pkg>/`.

### Gate B2: eco-run

Beside Gate B, `run-jit-run-e2e` runs the same corpus through the eco-run engine of the AOT runner
(plans/eco-run-jit-10-parity-gate.md): each program is compiled once by Stage 3 and run under
`eco-run`, and the run is judged by the test's own CHECK and EXIT lines, as Gate B judges the
native executable. eco-run is not compared with the native executable. Then a kernel census, the
process-behaviour script and the negative controls run. Outputs land under
`build/test/eco-run-e2e/<pkg>/`.

```bash
cmake --build build --target run-jit-run-e2e
```

The series gate of the eco-run plans also runs, one at a time:

```bash
ECO_E2E_DEV_MODE=1 cmake --build build --target run-jit-run-e2e
ECO_RUN_EXTRA_FLAGS=--eager ECO_RUN_E2E_TAG=eager cmake --build build --target run-jit-run-e2e
ECO_JIT_UNIT_MAX_OPS=0 ECO_GC_WALK_CHECK=1 ECO_RUN_E2E_TAG=units0 cmake --build build --target run-jit-run-e2e
ECO_RUN_EXTRA_FLAGS=--speculate=off ECO_RUN_E2E_TAG=spec-off cmake --build build --target run-jit-run-e2e
ECO_RUN_EXTRA_FLAGS="--speculate=plan --jit-threads=$(nproc)" ECO_JIT_UNIT_MAX_OPS=0 ECO_RUN_E2E_TAG=spec-plan cmake --build build --target run-jit-run-e2e
ECO_JIT_EAGER=1 build/test/test
cmake --build build --target run-jit-run-e2e-gc   # at the end of the series, with the ECO_HEAP_VALIDATE run
```

### Stage 5: `eco-boot-2.js` → `eco-compiler.mlir`

The fixed-point verified compiler compiles itself to MLIR, exercising the native code generation path. It runs with `ECO_MONO_ENGINE=subst` (set by the recipe), the lightest engine on the Node heap. This MLIR only builds the Stage 6 front-end; the optimized MLIR comes from Stage 7a.

The target's recipe wipes any stale `.ecot` typed-object caches under `build/compiler/build-kernel/eco-stuff/` before running — Stages 2–4 (JS output) don't write or invalidate those caches, so leftovers from a previous MLIR build would otherwise cause crashes during monomorphization (e.g. `Union not found: SCC`).

```bash
cmake --build build --target eco-compiler-mlir
```

Output: `build/compiler/build-kernel/bin/eco-compiler.mlir`

### Stage 6: `eco-compiler.mlir` → native ELF executable

The `eco-boot-native` tool (built by CMake from `runtime/src/codegen/eco-boot.cpp`) lowers the MLIR through the full pipeline — Eco dialect → LLVM dialect → LLVM IR → object file — then links with the runtime and kernel static libraries to produce a standalone x86-64 Linux ELF executable.

```bash
cmake --build build --target eco-compiler
```

The `eco-compiler` target transitively builds the `eco-boot-native` tool plus all runtime and kernel libraries it links against.

Output: `build/compiler/build-kernel/bin/eco-compiler`

### Stage 7: Native compiler self-compiles → `eco-compiler-boot`

The native ELF compiler from Stage 6 compiles itself to MLIR (`eco-compiler-boot.mlir`) at the default monomorphization engine, solver + LSS. `eco-boot-native` then lowers that MLIR to a fully bootstrapped native executable. Stage 9 reuses the same MLIR. Both sub-steps are bundled into a single CMake target:

```bash
cmake --build build --target eco-compiler-boot
```

Output: `build/compiler/build-kernel/bin/eco-compiler-boot`

### Stage 8: Native fixed-point verification

A second self-compilation round verifies the bootstrapped compiler reproduces itself identically: `eco-compiler-boot` compiles itself to MLIR, `eco-boot-native` lowers it, and the produced binary is compared byte-for-byte against `eco-compiler-boot`. The `bootstrap` aggregate target chains all three sub-steps plus the final `cmp`:

```bash
cmake --build build --target bootstrap
```

The `bootstrap` target is also the one-shot entry point for the entire chain: on a clean tree it transitively runs every stage from 1 onward, ending with the Stage 4b JS fixed-point check, the Stage 8c intermediate native fixed-point check, and the Stage 9b unified-binary self-compile.

Output: `build/compiler/build-kernel/bin/eco-compiler-boot-2` (identical to `eco-compiler-boot`)

The native self-compiles (Stages 7a, 8a and 9b) run with `--config compiler/cmake/bootstrap/caches-off.json`, which turns off the front end's fragment cache and state file. Otherwise a stage run again would take what it wrote before, and the check would compare a bundle with itself. Those caches have a step of their own at the end of `bootstrap`, the `incremental-build` gate: the compiler is built, edited, and built again with the caches, and the result must be the one of a build without them.

### Stage 9: unified `eco` single-binary compiler

The culmination of the bootstrap chain. Stage 9 fuses the front-end (Stage 6's `eco-compiler`) and the lowering back-end (`eco-boot-native`'s MLIR → ELF pipeline) into a single ELF binary called `eco` — the user-facing drop-in replacement for `elm make`. After Stage 9 there is one tool to install, not three.

The two halves are bridged by a small C ABI (`eco_native_lower_and_link` in `runtime/src/codegen/EcoNativeAPI.h`), exposed to the Elm front-end through the `Eco.NativeDriver.lowerAndLink` kernel intrinsic (`EcoKernel_NativeDriver`, sourced from `eco-kernel/src/eco-kernel/NativeDriver.cpp`). When the front-end is asked for an `--output=<path>` whose extension isn't `.js` / `.html` / `.mlir`, `Terminal.Make.handleElfOutput` writes the MLIR text to a temp file under `eco-stuff/<ver>/build/` and invokes the in-process pipeline via the kernel intrinsic; the temp file is removed on success.

`eco` reuses Stage 7a's optimized `eco-compiler-boot.mlir` (solver + LSS), not Stage 5's `subst`-engine `eco-compiler.mlir`. CMake invokes `eco-boot-native --emit=obj --internalize-keep=eco_main,__eco_init_globals` on that MLIR to produce `eco-stage9.o`, gated on the Stage 8c stamp, then links the object together with `EcoEntryStatic`, `EcoRuntimeStatic`, every `ElmKernel_*` / `EcoKernel_*` static library, and `EcoNativeDriverStatic`. The strong `eco_native_lower_and_link` symbol from `EcoNativeDriverStatic` overrides the weak stub in `EcoEntryStatic` (see `eco_native_stub.cpp`), so the kernel intrinsic resolves to a working implementation only in `eco`; other AOT binaries fall back to the stub and surface a `Task` failure if the intrinsic is ever invoked.

The link uses GNU ld (`-fuse-ld=bfd`) because lld rejects the absolute `R_X86_64_64` relocations the Elm-compiled object carries in its `.llvm_stackmaps` section (GC safepoint addresses tied to local function symbols).

**Phase 3 — direct linker invocation, no `clang++` driver.** `eco-boot-native::linkExecutable` (and its library twin in `EcoNativeDriverStatic` that the unified `eco` binary's kernel intrinsic calls) invokes `/usr/bin/ld` (GNU ld.bfd) directly rather than going through the `clang++` driver. The crt files (`Scrt1.o`, `crti.o`, `crtn.o`, `crtbeginS.o`, `crtendS.o`), `libgcc.a`, gcc libdir, and library search paths are discovered at CMake configure time via `clang -print-file-name=…` / `-print-search-dirs` and baked into `EcoBootConfig.h`. The dynamic linker is the platform ABI constant `/lib64/ld-linux-x86-64.so.2`. As a result, produced AOT binaries can be built and deployed on a host that has `ld` but no `clang++`. Embedding lld as a library would have been the cleaner end-state, but the LLVM 21 install used by the build does not ship lld dev headers/static libs; using ld.bfd directly achieves the same "no `clang++` runtime dependency" goal.

CLI shape — drop-in for `elm make`, output kind dispatched by extension:

```
eco make src/Main.elm --output=foo            # → ELF executable "foo"
eco make src/Main.elm --output=foo.js         # → JavaScript (existing path)
eco make src/Main.elm --output=foo.html       # → HTML (existing path)
eco make src/Main.elm --output=foo.mlir       # → MLIR text (existing path)
```

```bash
cmake --build build --target eco
```

Output: `build/compiler/build-kernel/bin/eco`

### Stage 9b check: unified-binary self-compile

`eco` self-compiles to a second binary, `eco-2`. A successful self-compile is the success criterion — there is deliberately **no** `eco == eco-2` byte-equality check.

```bash
cmake --build build --target eco-verify
```

The two binaries differ by construction and that is expected: only `eco` itself embeds the LLVM/MLIR lowering back-end (the strong `eco_native_lower_and_link` from `EcoNativeDriverStatic`). Programs `eco` produces — including `eco-2` — are ordinary AOT binaries whose kernel intrinsic resolves to the weak stub, with no back-end linked in. So `eco` (~226 MB, ~165k `llvm::`/`mlir::` symbols) is far larger than `eco-2` (~73 MB, none). The meaningful native fixed-point check is Stage 8c, which compares two *non-unified* compilers (`eco-compiler-boot == eco-compiler-boot-2`).

Output: `build/compiler/build-kernel/bin/eco-2`

## All stages in sequence

Stage 1 builds **without** `--optimize` (its kernel stubs use `Debug.todo`). Stages 2–5 use `--optimize`. Stages 6–8 produce and verify a fully bootstrapped native compiler; the native self-compiles (Stages 7a, 8a and the Stage 9b `eco-2` check) also use `--optimize`. Stage 9 fuses everything into the user-facing `eco` binary.

```bash
export NODE_OPTIONS="--max-old-space-size=16384"

cmake --build build --target guida                # Stage 1
cmake --build build --target full                 # Gate A: JIT E2E suite via guida.js
cmake --build build --target eco-boot             # Stage 2
cmake --build build --target eco-boot-verify      # Stages 3+4 + JS fixed-point check
cmake --build build --target run-aot-e2e          # Gate B: AOT E2E suite
cmake --build build --target run-jit-run-e2e      # Gate B2: the corpus under eco-run
cmake --build build --target eco-compiler-mlir    # Stage 5
cmake --build build --target eco-compiler         # Stage 6
cmake --build build --target eco-compiler-boot    # Stage 7
cmake --build build --target eco                  # Stage 9: unified single binary
cmake --build build --target bootstrap            # Stages 8 + 9 + all fixed-point checks
```

CMake handles dependencies between targets, so any of these targets can also be built in isolation from a clean tree — earlier stages will be built on demand. The minimal one-shot equivalent (skipping the two E2E gates) is just:

```bash
export NODE_OPTIONS="--max-old-space-size=16384"
cmake --build build --target bootstrap
```
