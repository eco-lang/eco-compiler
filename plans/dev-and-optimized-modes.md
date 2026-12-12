---
status: not-started
updated: 2026-12-11
---

# Dev mode and optimized mode for native builds

An outline plan. It fixes what `--optimize` and `--debug` mean when `eco make` builds a native binary
(or its MLIR), and lists the open pull requests that may supply parts of the work. Each of those PRs is
a candidate, not a given: each is reviewed on its merits and against the flag scheme below.

## Background

Today the build mode does nothing for native output. `Terminal.Make` turns `--debug`/`--optimize` into
`DesiredMode` (`Debug | Dev | Prod`), but only the JavaScript generator (`toBuilder`) reads it.
`handleElfOutput` and `handleMlirOutput` use `ecoConfig` alone, `eco-config.json` or `Config.default`
plus `ECO_*` and CLI overrides. So:

- every native build runs every front-end optimisation (LSS, eta-expansion, bytes fusion, aggregate
  promotion, constructor inlining, sret/psplit), every optional MLIR pass, and LLVM at `-O2`, whether or
  not `--optimize` is given;
- `checkForDebugUses`, which makes `--optimize` reject `Debug.*`, runs only in the JS `prod` path, so a
  native `--optimize` build accepts `Debug.log`;
- `--optimize` with `--debug` is rejected for every output (`MakeCannotOptimizeAndDebug`), because for JS
  `--debug` means the time-travelling debugger.

Outside contributors building large apps have measured dev-loop compile time and sent five PRs that
each trim one part of it. They overlap, and together they decide what "dev mode" means, so they are
considered here as one design rather than merged one by one.

## The flag scheme (native output, including `--output x.mlir`)

| Flags | Mode | Aim | `Debug.*` |
|---|---|---|---|
| none | dev | fastest compile | allowed |
| `--debug` | dev | fastest compile (same as none) | allowed |
| `--optimize` | optimized | fastest binary | compile error, naming the modules |
| `--optimize --debug` | optimized | fastest binary | allowed |

- **Dev mode** chooses, for every setting it touches, the value that compiles fastest while keeping the
  program correct. It must never change what a program does, only how fast it runs.
- **Optimized mode** is today's full pipeline (the current defaults), plus the `Debug.*` check.
- **JavaScript output keeps Elm's meaning**: `--debug` is the debugger, `--optimize` is prod mode, and
  the two together stay an error. So the `--optimize --debug` check moves from `getMode` (before the
  output kind is known) to the point where the output kind is known.
- **Explicit settings win.** A value set in `eco-config.json`, an `ECO_*` variable or a CLI flag
  (`-O`, `--split-codegen`, …) overrides the mode's default. The mode supplies defaults only. This must
  hold whether or not an `eco-config.json` exists (PR 55 applies its dev defaults only when none does).

## Design

1. **One resolved mode.** `Terminal.Make` resolves a build profile (`Dev | Optimized`) plus "Debug
   allowed" once. The front end and the native driver read that profile and nothing else derives its
   own notion of dev or optimized.

   Today `getMode` (`Terminal/Make.elm`) turns the flags into `DesiredMode = Debug | Dev | Prod` and
   throws `MakeCannotOptimizeAndDebug` for `--optimize --debug` before the output kind is known, so
   that combination fails for native and `.mlir` output too, and the type has no value for it.
   `Prod` gains a field:

   ```elm
   type DesiredMode
       = Debug                          -- --debug
       | Dev                            -- neither
       | Prod { debugAllowed : Bool }   -- --optimize, with or without --debug
   ```

   - `getMode` no longer throws: `--optimize --debug` is `Prod { debugAllowed = True }`.
   - JS and HTML output: before `toBuilder`, `Prod { debugAllowed = True }` throws
     `MakeCannotOptimizeAndDebug`, as now, so Elm's meaning is kept.
   - Native and `.mlir` output: `Debug` and `Dev` are dev mode; `Prod` is optimized mode, and
     `debugAllowed` decides whether `checkForDebugUses` runs (step 4).
   - Every existing match on `Prod` (`toBuilder`, and `desiredMode == Prod` in PRs 55 and 44) becomes
     `Prod _`, so the compiler finds each place to update. A fourth constructor (`ProdDebug`) would
     also work, but every such match would then have to handle it explicitly.
 In particular the MLIR pipeline should not infer dev mode from
   `optLevel == 0` (as PR 47 does) if `-O0` can also be asked for in optimized mode, or `-O2` in dev
   mode. Decide which it is: either the profile is passed to the driver, or "dev mode" is defined as
   "optLevel 0" and documented as such.
2. **Mode defaults as a layer.** `Config.default` stays the optimized defaults. Dev mode is a function
   from config to config that changes only the settings that are optimisation-only, applied before the
   file, environment and CLI layers, so they still win. Every switch it changes must be one whose off
   value is a supported, tested configuration.
3. **Which settings dev mode changes.** Each is decided separately, with a measurement of the compile
   time it saves and a check that switching it off is correct:
   - front-end MonoOpt passes (PR 55);
   - LLVM optimisation level (PR 44);
   - optional MLIR passes (PR 47);
   - parallel splitting at `-O0` (PR 43);
   - partition thresholds (PR 45).
4. **`Debug.*` check for native.** Run `checkForDebugUses` (or its equivalent over the objects the
   native path builds) in optimized mode without `--debug`, with the same error as JS.
5. **Caches.** Any setting dev mode changes that alters the MLIR must be in `Config.hash`, so an
   artifact built in one mode is never reused in the other. Check this for every setting in step 3.
6. **Help and docs.** `eco make --help`, the settings' help strings and the docs describe the two
   modes and say that explicit settings override them.

## Candidate PRs

All five are by `sjalq`, opened 2026-12-07. Each section says where the PR fits and what to check before
taking it.

### PR 55: skip optimisation-only MonoOpt passes in dev builds

Turns off LSS, eta-expansion, bytes fusion, aggregate promotion, constructor inlining and the
sret/psplit/sretFresh ABI rewrites when not `--optimize`. Reported: warm dev rebuild 58 s → 34 s.

- Fits design step 3 directly.
- Its dev defaults apply only when no `eco-config.json` exists; restructure as the layer in step 2.
- Check that each switch is safe to turn off: the author found that turning off `inline.postMono` broke
  `Regex.replace` callbacks. That is a latent correctness bug that `postMono` hides, and it should be
  reproduced and fixed whatever happens to this PR.
- Check `Config.hash` covers each switch (step 5).

### PR 44: dev builds default to `-O0`, `--optimize` keeps `-O2`

Makes `native.optLevel` a `Maybe Int` (`auto` in the CLI and environment): `Nothing` is `0` in dev mode
and `2` in optimized mode; an explicit level wins. Reported: cold dev build of a 20-module app
4.04 s → 1.12 s, together with PR 43.

- The core of the native dev mode, and the model for step 2 (an unset value resolved by mode).
- Check how an explicit `optLevel` in `eco-config.json` interacts with the mode, and that the `auto`
  spelling fits `plans/native-options-tidy-up.md`.
- `-O0` must be a tested configuration: today almost nothing in CI builds at `-O0`.

### PR 47: skip optimisation-only MLIR and LLVM passes at `-O0`

Adds `EcoPipelineOptions::fastLower` (set when `optLevel == 0`) and skips compare-case rewrite, uncons
fusion, list template, the early GC-free census, fold-project and MLIR CSE, list cursor, capacity-hoist
planning and GC-free propagation; `EcoBackend` also skips capacity hoisting and GC-free leaf
propagation. Reported: MLIR→LLVM translation 8.25 s → 2.80 s, `-O0` partition emit 60.6 s → 33.1 s.

- Fits step 3, but keys off `optLevel == 0`; see step 1.
- Each skipped pass needs an explicit check against `design_docs/invariants.csv` (CGEN_*, HEAP_*) that
  it is optional, that nothing later in the pipeline expects ops or attributes only it produces, and
  that skipping it cannot change GC behaviour (GC-free stamps, capacity hoisting).
- The diff rewrites the comment by the span template passes; confirm those passes still run.

### PR 43: parallel MLIR splitting (EcoSplit) at `-O0`

Removes the `-O0` bail-out in `mlirSplitPartitionCount`, and runs RS4GC in each partition worker at
`-O0` as at `-O2`. Reported: `-O0` backend lowering of the compiler ~63 s → ~25 s.

- Fits step 3 as a dev-mode speed-up; it also makes PR 44's `-O0` default much better.
- Check RS4GC in workers at `-O0` against the GC invariants, and that a partitioned `-O0` binary is
  correct (needs `-O0` tests, as for PR 44).

### PR 45: lower the EcoSplit threshold so medium apps lower in parallel

Lowers `kMinFnsToSplit` 4000 → 256 and the auto partition size 2000 → 128 functions. Reported: a
medium app's `-O2` backend 2.63 s → 0.61 s.

- Not a mode change as written: it applies in both modes, and the measurement is at `-O2`.
- More partitions mean less cross-partition inlining, so in optimized mode it may trade binary speed for
  compile speed, which the scheme says optimized mode must not do. Measure the binaries' speed
  (benchmarks) before taking it for optimized mode; it may belong only to dev mode, as a mode default.

## Testing

- Today the E2E suites, the MLIR-equivalence tests and the compiler's own native stages pass
  `--optimize`, so they test only optimized mode. Dev mode needs its own coverage: at least one E2E
  pass in dev mode (`-O0`, the dev front-end settings, split codegen). Whether that runs on every push
  or nightly is decided with the cost measured; changes to `.github/workflows` are agreed first.
- The `Debug.*` check will reject optimized builds that use `Debug.*`. About 25 compiler modules and many
  test programs do. Each `--optimize` build in CMake and the test harnesses either adds `--debug` or the
  uses are removed; decide which per case.
- Compile-time measurements before and after, for each PR taken, on the same programs (a medium app,
  the compiler's own build).

## Steps (outline)

1. Agree the flag scheme above.
2. Mode plumbing: `Prod { debugAllowed : Bool }` in `DesiredMode`, one resolved profile, the
   mode-defaults layer, and moving the `--optimize --debug` check per output kind. No setting
   changes yet.
3. `Debug.*` check for native optimized builds; add `--debug` where existing builds need it.
4. Add dev-mode test coverage, so each later step is tested in both modes.
5. Review and take (or not) PRs 44 and 43 (LLVM level and `-O0` splitting), then 55 (front end), then
   47 (MLIR passes), each against design step 3 and its checks above. PR 45 is decided separately
   after its binary-speed measurement.
6. Help text and docs.
