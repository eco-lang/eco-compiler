---
status: partial
updated: 2026-12-18
remaining: "Verify `eco make --output=x.jar` on a full-bootstrap `eco` (run-eco-jar-output-tests); host 2 was checked only on an eco-quick-style binary linked from Stage-1 MLIR. The install/CPack rule for lib/eco-runtime/jvm/eco-runtime.jar exists for the experimental eco-jvm bundle (plans/jvm-static-bundle.md, whose Docker build also runs run-eco-jar-output-tests on a full-bootstrap static eco). Optional: a --via-eco mode of the E2E runner. Everything else is done (close-out 2026-12-13)."
---

# JVM phase 2 — 08: `eco make --output=x.jar`

Parent: [jvm-phase2-00-master.md](jvm-phase2-00-master.md) (T-DRIVER, E9, E10, E11). Needs 01.
Research: `design_docs/jvm-backend/README.md §7.4` part A (every file to touch, with the analogous native code).

## Work

1. **Compiler.** `Terminal/Make.elm`: `Jar` output variant from the `.jar` extension, on the
   typed path; `handleJarOutput` beside `handleElfOutput`: write the bytecode temp file, call
   `Eco.NativeDriver.lowerToJar`, report errors as the native path does. `Config.jvmProfile`
   embedded in the compiler and applied after user config, before the settings hash; a warning
   when it overrides a user key. Jar builds default to their own build dir so native and jar
   builds do not invalidate each other.
2. **Profile equality test**: `test/jvm/eco-jvm-profile.json` equals `Config.jvmProfile`.
3. **Lowering library.** `EcoJvmDriverStatic`: the lowering behind a C entry
   `eco_jvm_lower_to_jar` in `EcoNativeAPI.h` with a weak stub; `eco-jvmc` becomes a thin main
   over it.
4. **Hosts.** Native `eco`: kernel `NativeDriver.lowerToJar` in `eco-kernel` calling the C
   entry; rows in `KernelSetFacts.elm` and `Visibility.elm`; the kernel-licence manifest updated
   by its script. JS-hosted compiler: the JS kernel twin spawns `eco-jvmc` (`ECO_JVMC`, build-tree
   path, `PATH`). JVM host: sub-plan 05 WP H.
5. **Runtime bundling (E10).** `eco-runtime.jar` built stored (uncompressed); the lowering copies
   its entries into the output jar; found through the runtime-file resolver
   (`lib/eco-runtime/jvm/eco-runtime.jar` in a bundle; build-tree path in development;
   `ECO_JVM_RUNTIME` override). Output deterministic.
6. **Tests.** Driver CLI tests for `.jar` (build, run with `java -jar`, error on missing
   runtime, user-config warning); `jvm-e2e` can use `eco make` end to end with `--via-eco`.
7. `jvm-e2e` added to `full` with the `_full_*` optional-suite pattern once T-E2E is green.
8. Read `design_docs/invariants.csv` before editing compiler or driver code; default (non-jar)
   outputs must be unchanged — prove with `elm-tests` and byte-identical MLIR at default.

## Done when

`eco make X.elm --output=x.jar && java -jar x.jar` works from the JS-hosted compiler and the
native `eco`; the driver tests pass; `.jar` no longer builds a native executable.

## Owner and files

One agent, taking the C++/Elm build slot after sub-plan 01 finishes.

## As built (2026-12-12)

- `Terminal.Make`: `Jar` output (`.jar` names; bare `.jar` rejected), typed path, `handleJarOutput`
  (temp MLIR in `<build dir>/build/eco-<name>.mlir`, removed on success), `JVM LOWERING ERROR`
  (`Exit.GenerateJvmDriverError`), success report plus `Run it with: java -jar <jar>`; default build
  dir `jvm` for jar output (an explicit `--builddir` wins).
- `Compiler.Config.jvmProfile` / `forJvm`; `Builder.Eco.Config.loadForJar` forces it after file,
  environment and command line and warns for a file key set the other way. Checked against
  `test/jvm/eco-jvm-profile.json` by `Compiler.ConfigJvmProfileTest` and `test/scripts/jar-output.test.js`.
- `Eco.NativeDriver.lowerToJar : String -> String -> String -> Task String ()`; JS twin spawns
  eco-jvmc; C++ kernel calls `eco_jvm_lower_to_jar` (EcoNativeAPI.h, weak stub in eco_native_stub.cpp);
  Java kernel runs eco-jvmc. One lookup on every host (docs/jvm-backend.md).
- `EcoJvmDriverStatic` (lowering + `lowerFileToJar` + the C entry); `eco-jvmc` is a thin main;
  `--bundle-runtime` copies a stored `eco-runtime.jar` (jvm-runtime now `--no-compress`); manifest
  carries `Enable-Native-Access: ALL-UNNAMED`. `eco`/`eco-quick` link the library whole-archive.
- Tests: `run-jar-output-tests` (all cases), `run-compiler-io-tests` (also runs the JVM-free cases),
  `run-eco-jar-output-tests` / `run-eco-quick-jar-output-tests` (native host), MakeTest cases.
- Item 7: `-DECO_FULL_JVM=ON` adds `run-jar-output-tests` and `jvm-e2e-full` to `full` (off by default).
- Invariant JVM_DRIVER_001.

## Close-out (2026-12-13)

Results: JS host `jar-output.test.js` 9/9 and `run-compiler-io-tests` 20/20; native host `check-eco-jar-output.sh`
6/6 on an eco-quick-style binary linked from Stage-1 MLIR in a scratch tree, its jars byte-identical to the
node host's; JVM host by the bootstrap (the JVM-hosted compiler's `make --output=eco-compiler-3.jar` equals the
eco-jvmc jar, JVM_BOOT_001). Default MLIR and settings hash identical to the pre-edit compiler on 30 tests;
elm-tests 22,565 + 918. Kept `partial`: the "Done when" names the native `eco`, which was not checked as built by
the full bootstrap, and the bundle has no rule placing eco-runtime.jar.
