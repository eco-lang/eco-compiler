---
status: partial
updated: 2026-12-03
remaining: "Verify elm-tests, full E2E, bootstrap Stage 4b/8c, and benchmark against fast-compile-v2"
---

# Frontend Loading and Encoding Optimization (Package 5)

## Profiling Summary

Baseline Linux measurements on `perf/fast-compile-v2` (99ce98d1):

- `econaught` warm no-op (`app-noop`): 1.295 s median (min 1.279 s), 313 MB RSS, 8.35 MB Elm allocations.
  - Binary startup before `eco_main()` (`eco --version`): ~0.50 s CPU, 270 MB RSS (32.9 MB `.llvm_stackmaps` parsed eagerly in `runtime/src/allocator/StackMap.cpp:133` — outside Package 5 ownership).
  - Linux `/usr/bin/ld` BFD link on warm manifest hit: ~0.66 s (100% of backend warm time in `ECO_LOWERING_TIMELINE=1` — outside Package 5 ownership, Package 3).
  - Elm front-end (`Details.load` + `Build.fromPathsWith` + `writeDetails`): ~112 ms (`dependency check` 87 ms + `parse / check / build` 25 ms), 8.17 MB Elm allocations on 0 compiled modules.
  - First warm no-op after any edit (`app-prime #2`): misses `monoSig` in `Terminal/Make.elm:620-653` because `monoSig` hashes pre-build `ctx.details.locals` (94.10 MB allocated — outside Package 5 ownership, Package 3).
- `econaught` touch-only source (`app-touch-types`): 1.704 s median (+409 ms vs `app-noop`), 508 MB RSS, 94.36 MB allocations.
- `econaught` touch-only `elm.json` (`app-touch-elm.json`): recompiles all 5 modules, 188.50 MB allocations.
- `econaught` warm `.mlir` emit (`--stats`): `dependency check` 87 ms, `parse / check / build` 25 ms, untimed `loadTypedObjects + merge + prepareRoot + preMono` 185 ms, `monomorphization` 154 ms, `representation` 19 ms, `inline + simplify` 6 ms, `global optimization` 5 ms, `MLIR codegen` 93 ms.
- Artifact sizes:
  - `econaught`: `d.dat` = 314 KB, `i.dat` = 311 KB (99% of `d.dat` duplicates `i.dat`); `typed-artifacts.dat` total = 988 KB across 9 packages.
  - Self-compile: `d.dat` = 643 KB, `i.dat` = 495 KB (77% duplicate; JS builds also duplicate `o.dat`, 1.6 MB+).

## Changes

All edits are strictly within Package 5's exclusive file ownership (`Builder/Deps/Details.elm`, `Builder/Build.elm`, `Builder/Generate.elm`, and frontend tests).

1. **Decouple `Extras` (`i.dat`/`o.dat`) from `d.dat` and load lazily** (`Details.elm`, `Build.elm`, `Generate.elm`):
   - Make `Details.Extras` an ADT (`ArtifactsCached | ArtifactsFresh Interfaces Opt.GlobalGraph`) and remove `extras` from `detailsEncoder`/`detailsDecoder` (bump `detailsFormatVersion` from `1` to `2`).
   - Verify `i.dat` (and `o.dat` for untyped builds) exist on disk during `Details.load`; load them lazily in `Details.loadInterfaces` and `Details.loadObjects`.
   - In `Builder.Build`, skip loading `i.dat` and skip rewriting `d.dat` when all roots are inside, all modules are `SCached`/`SForeign`/`SKernel`, no cycle or root problem exists, no dependency's `lastChange` exceeds an importer's `lastCompile`, and every cached artifact file exists on disk. Also skip rewriting `d.dat` in `writeDetails` when no module compiled.
   - In `Builder.Generate.debug`, load `i.dat` lazily via `Details.loadInterfaces` when `artifacts.deps` is empty.

2. **Section `typed-artifacts.dat` to eliminate discarded decoding** (`Details.elm`):
   - Format v2 header (`0xEC 0x54 0x02` + `uint32 BE metaLen`) precedes `(fingerprints, ifaces)` and `(typedGraph, typeEnv)`.
   - `checkArtifactCache` decodes only `(fingerprints, ifaces)` and skips `typedGraph + typeEnv`.
   - `loadSinglePackageTypedArtifacts` skips `metaLen` bytes and decodes only `(typedGraph, typeEnv)`, avoiding 311–495 KB of discarded `Interface` decoding on every monomorphizing build.

3. **Content-aware `elm.json` and touch-only source invalidation** (`Details.elm`, `Build.elm`):
   - Store `outlineHash` (`Codec.Sha1.hex` of `elm.json`) in `Details` (`d.dat` v2). When `elm.json` mtime changes but its SHA-1 hash matches, reuse `Details` with `locals` preserved.
   - Store `contentHash` (`Details.contentHash`: length + forward/reverse/half `Eco.Hash.stringWithSeed`, bit-identical on JS and native) in `Details.Local`. When a cached module's mtime changes with unchanged path and no docs needed, verify `contentHash` before marking `SChanged`; identical bytes stay `SCached`.

## Rationale for Leaving `Backend.elm` `Array.toIndexedList` Unchanged

`Compiler/GenerateMlir/Backend.elm:326-331` converts `nodes` to a list specifically so `streamNodesStep` releases already-emitted `MonoNode`s for GC during bytecode streaming. Replacing it with an array + index would retain all `MonoNode`s for the entire codegen phase (risking peak RSS regression on self-compile) for a <2 ms transient allocation.

## Verification Gates

- `elm-tests` including new `Builder.Deps.DetailsCodecTest` (codec round-trips, version rejection, sectioned `typed-artifacts.dat` decoders, content hash sensitivity, JS/native parity).
- `cmake --build build --target full` (E2E JIT + JS + static checks + folder cycle check).
- `cmake --build build --target eco` (bootstrap Stages 1–9, Stage 4b JS and Stage 8c native byte-identical fixed points).
- `benchmarks/incremental-cache-check.sh` (warm == cold parity, touch/body/iface/sem/shape edits, `--builddir`).
- `eco-bench.js` comparing `fast-compile-v2` vs `frontend-loading` (5 reps, wall + RSS).
