# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

This is **Eco**, an Elm compiler optimizing and runtime system. It consists of:

1. **Compiler** (`compiler/`): An Elm compiler written in Elm that generates MLIR
2. **Runtime** (`runtime/`): A C++20 code generation backend that lowers the MLIR via LLVM, and a runtime with garbage collection.
3. **Elm Kernel C++** (`elm-kernel/`): C++ implementations of Elm's kernel functions

## Invariants

**CRITICAL:** Before modifying any codegen, runtime, or representation-related code, ALWAYS read `design_docs/invariants.csv` and verify changes comply with the relevant invariants:

- **REP_*** invariants define the four representation models (ABI, SSA, Heap, Logical) and their boundaries
- **CGEN_*** invariants define MLIR codegen rules
- **HEAP_*** invariants define runtime heap layout and GC rules
- **FORBID_*** invariants define what NOT to do

Key representation rules:
- Only Int, Float, and Char are unboxed in heap fields and closures (NOT Bool)
- Bool is always `!eco.value` in heap/closure storage (True/False are embedded HPointer constants)
- SSA representation, ABI representation, and Heap representation are independent unless explicitly linked by an invariant

Before modifying GC concurrency code (`runtime/src/allocator/`), read `test/tla/README.md`: the
TLA+ models under `test/tla/` describe that code. A `tla-canary` failure means investigate the
models it names first (`test/tla/README.md`, "The canary"); never just repair the hash.

## Commit messages

Follow `GITSTYLE.md` for every commit message. In particular, commits carry NO tool or
assistant attribution trailers: no `Co-Authored-By:` naming an AI, no `Claude-Session:` link,
no "Generated with ..." line. The few past commits that carry such trailers are mistakes, not
precedent.

## Plans

Every file under `plans/` opens with a YAML front-matter header:

```yaml
---
status: done            # done | partial | not-started | superseded | abandoned
updated: 2026-10-27     # when the status was last checked against the code
remaining: "..."        # required iff partial
superseded_by: "..."    # required iff superseded (a plans/*.md path, or a short description)
---
```

Add it to a new plan, and update `status` and `updated` when the plan's work lands or is dropped.

## Start up

When Clause Code first starts running:

    1. Familiarize yourself with @design_docs/invariants.csv, @THEORY.md and all child files under @design_docs/theory/.
    2. Update your memories around these files to keep them fresh.

## Build Commands

### Initial Setup
```bash
# Configure build (RelWithDebInfo type but -O2 -g -UNDEBUG, so asserts stay
# on — the standard bootstrap config; use this unless you specifically need
# one of the others)
cmake --preset build

# Configure build (Debug: full assertions + stats + kernel tracing)
cmake --preset dev

# Configure build (Release: static musl, shippable binary; no JVM backend)
cmake --preset release

# One backend only: JVM (build-jvm, ECO_NATIVE_BACKEND=OFF) or native
# (build-native, ECO_JVM_BACKEND=OFF)
cmake --preset jvm
cmake --preset native
```

Run `cmake --list-presets` for the full set (also `mac-build`,
`mac-frontend`, `win-build`, `win-frontend`).

### Building
```bash
# Build all targets
cmake --build build

# Build specific target
cmake --build build --target test
cmake --build build --target eco
```

### Build modes of `eco make` (native and MLIR output)

Without `--optimize`, a native or MLIR build is in dev mode (`Config.devDefaults`, fastest compile,
cache in `eco-stuff/<ver>[/<builddir>]/dev`); with it, optimized mode (`Config.default`), which
refuses `Debug.*` unless `--debug` is also given. **Every development, test, bootstrap and benchmark
build uses optimized mode**: `--optimize`, plus `--debug` when the program uses `Debug.*` (the E2E
test programs do; the compiler does not). Then changes to dev mode's defaults never change what
those builds compile, test or measure. An optimized build keeps no caches for the next one (the
setting `incremental` is off); give `--incremental=on` or `ECO_INCREMENTAL=1` where caches are wanted. Dev mode is for users' edit-compile loops and has its own
test coverage. See `plans/dev-and-optimized-modes.md`.

### Running Tests

Run the tests ONCE, redirecting stdout and stderr to a temporary file:

```
<test command> 2>&1 | tee /tmp/test_output.txt
```

**MANDATORY:** Do NOT run the tests more than once. Use `grep`, `head`, `tail` on
`/tmp/test_output.txt` to extract failure information. If you need to see different
parts of the output, read the file — do NOT re-run the tests.

Compiler front-end tests with elm-test-rs:

```bash
cmake --build build --target elm-tests
```

The `elm-test-rs` binary is fetched by CMake into `build/toolchain/bin/`
(see `compiler/cmake/toolchain.cmake`). For manual filtering:

```bash
build/toolchain/bin/elm-test-rs --project build/compiler/build-xhr --compiler compiler/scripts/elm-stock-post-processed --fuzz 1
```

Keep the `--compiler` wrapper: it links eco's JS kernels into the test bundle and applies the kernel
overrides, as Stage 1 gets them; without it the bundle crashes when it loads.

Full E2E tests including the backend and runtime:

**Almost always use `--target full`** to avoid consuming stale `.mlir` files. Only use `--target check` if you are certain only C++ code has changed and no `.mlir` regeneration is needed.

```bash
# Default: full rebuild of compiler + run E2E tests (preferred)
cmake --build build --target full

# Only if exclusively C++ changes (no Elm/MLIR changes):
cmake --build build --target check

# To filter and just run a subset of the tests
TEST_FILTER=elm cmake --build build --target full
TEST_FILTER=codegen cmake --build build --target full
```

The JVM backend has its own gates (`docs/jvm-backend.md`, `docs/build-targets.md`):

```bash
cmake --build build --target eco-jvm        # guida + eco-jvmc + the runtime jar
cmake --build build --target check-jvm      # fast JVM tests
cmake --build build --target full-jvm       # rebuild Stage 1, check-jvm, JVM E2E + stress, .jar output tests
cmake --build build --target bootstrap-jvm  # the compiler's self-build on the JVM
```