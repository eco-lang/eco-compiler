---
status: done
updated: 2026-12-13
---

# JVM phase 2 — 09: compiler self-build on the JVM

Parent: [jvm-phase2-00-master.md](jvm-phase2-00-master.md) (T-BOOT, E6, E9). Needs 01, 02, the
kernels in `design_docs/jvm-backend/README.md` §7.4 (bytes, json, regex, time, eco/kernel, System, Terminal,
FNV, Stream, FileSystem, HttpStream stub), and 08's JVM-host driver. Research:
`design_docs/jvm-backend/README.md §7.4` part B (chain, experiment numbers, determinism risks).

## Chain

1. `eco-compiler-jvm-mlir` (J1a): the JS-hosted compiler compiles the compiler under the JVM
   profile → `M1` (about 11 minutes, 10 GB in the experiment).
2. `eco-compiler-jar` (J1b): `eco-jvmc` → `compiler1.jar` (runtime bundled).
3. `jvm-bootstrap-smoke`: `java -jar compiler1.jar` compiles a set of E2E tests (one per suite
   plus the largest programs); each MLIR must equal the JS-hosted compiler's byte for byte.
4. `eco-compiler-jvm-stage2` (J2): `compiler1.jar` compiles the compiler → `M2`, then
   `compiler2.jar`.
5. `jvm-bootstrap`: require `M1 == M2` and `compiler1.jar == compiler2.jar`.

Separate build dirs per stage. JVM options from the experiment and tuning: `-Xmx` (12–16 GB),
stack size via `eco.stack.mb`, `-XX:-DontCompileHugeMethods`.

## Work

1. Kernel ABI check against `design_docs/jvm-backend/README.md` §7.4: every (symbol, descriptor) resolves.
2. Get `compiler1.jar --help`/`--version` running, then a hello-world compile, then the smoke
   set. Each mismatch against the JS-hosted output is a determinism bug: find the kernel or
   runtime cause (hash values, float bits, directory order, string comparison, Dict order,
   integer overflow), fix it at the root, add a self-test pinning it.
3. Stage 2 and the fixed point. Record wall time and peak memory per stage.
4. Performance only as needed to finish in reasonable time (target: stage 2 under 30 minutes):
   measure first (JFR/sampling), then the cheapest lever — direct calls for stamped closures,
   avoiding boxing on hot paths, `Closure.apply` arity fast paths. Each lever keeps phase-1
   semantics and re-runs the E2E gates.
5. CMake targets as named, not part of `full`; documented in `docs/jvm-backend.md`.

## Done when

`jvm-bootstrap` passes from a clean build dir, with times and memory reported.

## Owner and files

One agent with a dedicated slot (at most two other agents active). Owns the bootstrap targets
(`compiler/CMakeLists.txt` additions or `jvm/bootstrap/`), `test/scripts/jvm-bootstrap*.sh`.

## Result (2026-12-12, final compiler sources, guida.js of 16:49:54)

| Step | Host | Wall | User | Peak RSS | Output |
|---|---|---|---|---|---|
| J1a | node, Stage-1 guida.js, `--config` profile | 9:14 | 625 s | 11.6 GiB | M1 14,570,556 B |
| J1b | eco-jvmc `--bundle-runtime` | ~4 s | | 0.35 GB | jar1 20,472,671 B |
| J2 | JDK 27, `-Xmx14g -Xss16m -XX:-DontCompileHugeMethods`, G1 | 5:33 | 473 s | 12.4 GiB | M2 == M1 |
| J2j | same, `make --output=eco-compiler-3.jar` (embedded profile, NativeDriver runs eco-jvmc) | 5:17 | | 11.3 GiB | jar3 == jar1 |
| verify | | | | | M1 == M2, jar1 == jar2 == jar3 |

Each self-compile is cold (own project dir and ECO_HOME without package artifacts). The JVM host is
faster than the JS host, so no performance work was needed. Smoke (`jvm-bootstrap-smoke`, 38 tests ×
default / profile / jar): 114/114 byte-identical (9:31, JOBS=4); the caches the two hosts write for
a test are identical too. No determinism bug was found: no Java change was needed. Hermeticity: the
private ECO_HOME's `registry.dat` is touched just before each compile, so the registry refresh
(Normal policy, 30 minutes) never contacts the package server. Kernel census
`design_docs/jvm-backend/README.md` §5.5 regenerated from M1: 134 kernels, ABI 134/134.

Files: `test/scripts/jvm-bootstrap.sh`, `test/scripts/jvm-bootstrap-smoke.sh`,
`test/jvm/bootstrap-smoke.tsv`, `jvm/bootstrap/CMakeLists.txt` (included from `jvm/CMakeLists.txt`),
`docs/jvm-backend.md` "The compiler on the JVM (bootstrap)".

## Close-out (2026-12-13)

`cmake --build build --target jvm-bootstrap` passed once on the final tree after `full` had cleaned the build:
19:31 wall; J1a 8:47 (10.7 GiB peak), J2 5:20 (12.1 GiB), J2j 5:18 (11.1 GiB); M1 == M2 (14,570,556 bytes),
jar1 == jar2 == jar3 (20,472,778 bytes). Invariant JVM_BOOT_001.
