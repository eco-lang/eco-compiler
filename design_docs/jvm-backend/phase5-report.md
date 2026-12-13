# JVM phase 5 report: strings, hashing, templates, equality

The final measurements of phase 5 (`plans/jvm-phase5-00-master.md`, sub-plan 10). Measured 2026-12-13 by one
agent, alone on the machine (12 CPUs), one job at a time. Heavy jobs ran under `flock /tmp/jvm2/heavy.lock`.
Raw outputs are under `/tmp/jvm5/p10/` (gates `*.txt`, self-compile `why/`, benchmarks `bench/`, budgets
`budget/`, determinism `det/`).

Tools, built from the final tree and checked by behaviour: `eco-jvmc` md5 `14779f0d92c203ec2b06f7b42157811a`
(the installed one; `cmake --build build --target eco-jvmc` had no work to do). The runtime jar was rebuilt by
`jvm-runtime` from the tree: md5 `7bcd05d99bf80d6ccddbe812bcd62c78`, 2,668,102 bytes. It replaced the jar installed at 13:55 (`10592225…`, 2,668,183
bytes), although no source was newer. The rebuild after `full` reproduced `7bcd05d9…` exactly, so the 13:55
jar probably came from an intermediate state of the sources. Census agent `177c09cd3fbe10ed5c4cf78ccebbdc0d`. JDK 27. Compiler jar of the bootstrap: md5
`a68a680942ae82dd2d04b71bb88ba778`, 33,788,409 bytes. The rebuild after native `full` is in §7.

## 1. What was built (from the tree and the sub-plans)

- **Strings (H1–H8; sub-plans 01–03).** `eco.runtime.EStr` is one final class: a `byte[]` (ASCII) or a
  `char[]` (UTF-16), with offset, length and a cached hash. `ERope` is the rope node, `EStrs` holds the
  static operations (1,716 lines), and `EStrBuilder` is the builder. `StrCheck` implements
  `-Deco.strings.check`. Slices longer than 128 units share their parent's array; `uncons` always shares
  the rest. The hot accessors are under the inlining limit (`EStrs.charFrom` 72 bytecode bytes, `restFrom`
  91, `unconsChar` 39, `slice` 82). `Rt.isStr` now throws on a `java.lang.String`: H8 step 4 removed
  acceptance. Literals are `private static final` fields of each generated class, read with `getstatic`.
  Generated code holds no `java.lang.String` value.
- **Uncons fusion (H9; 04).** `runtime/src/codegen/jvm/EcoToJvmUncons.cpp` runs in `eco-jvmc`. The lexer's
  `Compiler_Lexer_Primitives_unsafeIndex` is now one `invokestatic eco/kernel/elm/String.charFrom(JObject)I`
  and a test against −1 (javap of the bootstrap jar, class `P7`).
- **Compiler switches (05).** These are `stringTemplates`, String `++` as `eco.string.append`, and
  `valueEqTypes` (built, off). Profile flip 1 turned on `hashIntrinsic`, `hashedSpine` and
  `arrayTemplates`; flip 2 turned on `stringTemplates` (`profile.md` §4d–4f). `spanIntrinsics` stays off.
- **Hash intrinsics (H10; 06).** `EcoToJvmHash.cpp` holds the typed helpers and `HashSlot`. `ValueHash` now
  uses `instanceof` chains, with no `invokedynamic`.
- **Array and string templates (H11, H12; 07, 08).** `EcoToJvmArray.cpp` and `EcoToJvmString.cpp` emit
  loops at the call site; `eco.runtime.StringLoops` is the helper. 13 compiler classes use it.
- **Equality (H14 stage 1; 09).** `Structural.equal` is split: an entry under 325 bytes, then separate loops
  for customs, records, lists, tuples and dictionary pairs, each 200–304 bytes. Stage 2 (`valueEqTypes`
  lowering) was not built. See §5 for whether its criterion is met.

## 2. Gates (final tree)

| Gate | Result | Phase 4 |
|---|---|---|
| E2E tier `--tier e2e --strings-check --box-census` (BOXES enforced) | **1,913 pass, 6 skip, 0 fail** (4:44 wall). Strings check: 1,684 runs checked, **0 literal records, 0 records of missed producers**. BOXES **33/33** within the limit; 1 within only by the allow-list (`elm/KernelCallOverAppliedTest`, U1 `Closure.holdC`, 1 box). Kernel census: 354 declarations, 0 unresolved | 1,913 / 6 / 0; 33/33 |
| stress tier (`n=10,m=50,seed=1`, strings check, census) | **115/115**; 0 string records | 115/115 |
| `jvm-e2e-forbid` (tiers e2e + stress) | **2,028 pass, 6 skip, 0 fail** | 2,028 / 6 / 0 |
| `jvm-fixtures` / `run-jvm-fixtures.js --self-test` | **243/243** / **4,170/4,170** checks | 243 / 4,090 |
| `run-jvm-e2e.js --self-test` | 203/203 unit cases; the parser is identical to `CheckPatterns.hpp` on 2,176 sources | same |
| `jvm-selftest` | **62 programs; target exit 0, but 2 programs crash unnoticed**: `runtime.PrinterTest` and `runtime.PrinterRawSlotsTest` throw `StrCheck$Violation: java.lang.String used as an Elm value` on their worker thread (§8.1). The other 59 report 0 failures (`Smoke` prints no count by design) | 50/50 |
| `jvm-classfile-test` / `jvm-dialect-test` / `jvm-lowering-test` | **82 / 28 / 33** passed, 0 failed | 82 / 23 / 22 |
| `run-jar-output-tests` | **9/9** | 9/9 |
| kernel ABI | G1 **77/77**, G2 **83/83**, workers **88/88**, compiler **122/122** (the census after flip 2), **21** twin rows, 0 missing | 77/83/88/134, 21 |
| guards `check-jvm-shape-access.sh` / `check-jvm-array-access.sh` | **both fail** (§8.2): 10 direct shape-field references outside the shape classes and 8 array casts/tests outside `JsArrays`, all from phase-5 code | both OK |
| `check-jvm-kernel-boxing.sh` | report written (not a gate) | |
| determinism | M1 lowered on 1, 4 and 12 CPUs (`taskset`): **three byte-identical jars, identical to jar1** (`a68a6809…`). 9.07 s / 676 MB on one CPU, 4.36 s / 472 MB on four, 4.26 s / 475 MB on twelve | identical; 9.3 / 4.4 / 4.6 s |
| `jvm-bootstrap-smoke` | **114 same, 0 different** (default, profile, jar) | 76 same (§4d) |
| `jvm-bootstrap` | **fixed point: M1 == M2** (14,613,260 bytes, md5 `8b9f6f71…`), **jar1 == jar2 == jar3** (33,788,409 bytes, md5 `a68a6809…`). J1a 10:13 / 11.6 GiB; **J2 1:15.07 / 9.1 GiB; J2-jar 1:20.35 / 10.2 GiB**; 12:58 wall in total | M1 14,603,523, jar 33,248,485 B; J2 4:40–4:52 |
| native `elm-tests` (`ECO_HOME` unset) | **passed**: eco/system 918/918, compiler front end 22,592/22,592 (2:50) | 918 / 22,566 |
| native `full` (`ECO_HOME` unset) | **passed** (17:16): 3,448/3,448 native, JS E2E 351 / 16 skip (§7) | passed |

The 6 skips are the same as in phases 2–4: five `-- SKIP-JVM:` tests and one `-- JS-ONLY:` test. No timing
flake occurred in any run (`LiveHttpUpgradeGoneTest`, `WebSocketHeartbeatTest` and `ProcessRunDurationTest`
passed every time), so nothing was rerun.

### 2.1 Box census (run time), against phase 4

| Run | Phase 4 | Phase 5 | Causes |
|---|---:|---:|---|
| E2E tier, 1,684 programs | 8,232 | **8,232** | W1 6,240 (4 programs), W3 1,484 (4), U1 485 (24), K3 23 (3); 1,654 programs make none. Identical by cause |
| stress tier, 115 programs | 150 | **150** | K3 150 (2 programs) |
| compiler compiling HashTypedTest (`jvm-box-census-programs.sh compiler`) | 418 | **418** | U1 418 (`Closure.holdJ`). Output is identical with and without the agent; 5.36 s plain (phase 4: 5.92 s) |
| BenchRecordFold / BenchListInt / BenchDictInt | 0 / 0 / 0 | **0 / 0 / 0** | |

No box outside the allow-list anywhere (forbid mode, above).

## 3. Self-compile: before and after

The same method as `self-compile-performance.md` §1–§2. The scripts are copied to `/tmp/jvm5/p10/why/bin/`
(paths changed only). Each run is cold: a fresh project and a fresh `ECO_HOME` with no package artifacts.
Each uses the J2 command line (`-Xmx14g -Xss16m -XX:-DontCompileHugeMethods`, G1, `--config=test/jvm/eco-jvm-profile.json`)
and the bootstrap's jar. The output was byte-identical to M2 (`cmp`). Run `jvm1` has no JFR and gives the
headline (GC log, safepoint log, `-XX:+CITime`). Run `jvm3` has JFR `settings=profile`, with the
`EcoMain` `halt`→`exit` override first on the class path, and gives the proportions. `nat1` and `nat3warm`
are the same-day native baselines (`/tmp/jvm2/driver/bk/bin/eco`, the binary phase 4 used).

| | phase 4 JVM | **phase 5 JVM** | native (today) | phase 5 / native |
|---|---:|---:|---:|---:|
| wall, cold | 284.5 s | **76.8 s** (JFR run 76.0 s) | 63.3 s (phase 4: 63.1) | 1.21x |
| user / sys | 369.1 / 6.7 s | 163.3 / 4.3 s | 98.4 / 2.4 s | |
| mutator thread CPU | 276.9 s | **73.2 s** (`eco-main`) | 62.2 s (`eco`) | 1.18x |
| GC thread CPU | 37.1 s | 25.4 s (workers 21.0, concurrent 4.4) | 37.1 s (mark 21.5, tenure 8.2, cmark 7.4) | |
| JIT thread CPU | 53.9 s | 64.5 s (CITime: 67.8 s; C1 5.9 s for 18,894 methods, C2 61.4 s for 6,910) | none | |
| GC pauses | 5.3 s (1,866 young) | **2.35 s** (45 young/mixed, 4 remark, 4 cleanup); safepoints 2.36 s in all | 4.0 s | |
| allocation | 2,756 GB | **≈ 107 GB**: 101.6 GB from GC-log heap deltas plus 5.4 GB of eden live at exit; JFR sample weights give 107.9 GB | ≈ 157 GB (phase 4 figure) | 0.7x |
| peak RSS | 11.3 GB | 12.4 GB (JFR run 10.6 GB; bootstrap J2 9.1 GiB) | 7.4 GB | |
| warm compile (artifacts present) | 52.6 s | **45.2 s** (mutator 43.1 s, JIT 48.9 s), with JFR as in phase 4 | 40.7 s (mutator 39.8 s) | 1.11x |

Peak RSS is about 1 GB higher than in phase 4 even though allocation fell 26x. The likely cause: at
`-Xmx14g`, G1 sizes eden by pause time, and with far fewer collections it let eden grow to about 6.6 GB.
At exit, eden held 5.5 GB, the survivors 0.2 GB and the old generation 2.5 GB. The JFR run peaked at
10.6 GB.

### 3.1 Phase timeline and split (JFR, `eco-main` samples)

6,743 `eco-main` samples over 71.8 s of mutator CPU: **10.65 ms per sample**. That matches phase 4's
non-lexer calibration of 10.5 ms. Phase rules (`why/bin/timeline.py`): a sample belongs to the latest
pipeline phase found in its 64 frames, in the order MLIR, then mono, then type, then parse. Truncated
stacks put about 15–20% of the mono window into "type check".

| wall (10 s buckets) | MLIR | mono | type check | lexer/parse | other |
|---|---:|---:|---:|---:|---:|
| 0–10 s | 0 | 0 | 50% | 19% | 31% (build, canonicalise, I/O) |
| 10–20 s | 0 | 0 | 79% | 0 | 21% |
| 20–30 s | 0 | 0 | 89% | 0 | 11% |
| 30–40 s | 0 | 71% | 19% | 0 | 9% |
| 40–60 s | 0 | 78–82% | 16–21% | 0 | 2% |
| 60–70 s | 41% | 59% | 0 | 0 | 0 |
| 70–76 s | 100% | 0 | 0 | 0 | 0 |

| phase | native (phase 4, gdb, ±3 s) | phase 4 JVM | **phase 5 JVM** |
|---|---:|---:|---:|
| parse/lex | ≈ 1 s | ≈ 203 s | **≈ 1.6 s** |
| type check | ≈ 22 s | ≈ 32 s | ≈ 25.6 s (by wall window about 30 s, which includes canonicalisation) |
| monomorphize | ≈ 20 s | ≈ 32 s | ≈ 28.2 s |
| MLIR generation and writer | ≈ 8 s | ≈ 8 s | ≈ 9.5 s |
| other | ≈ 11 s | ≈ 9 s | ≈ 6.8 s |

### 3.2 Where the time goes now (inclusive shares of all 6,762 samples; seconds at 10.65 ms)

| area | share | seconds | phase 4 |
|---|---:|---:|---|
| **`eco.runtime.Structural` on the stack** | **9.33%** | **≈ 6.7 s** | 4.1% (about 10 s) |
| strings: `EStrs`/`EStr`/`ERope`/`EStrBuilder`/`StringLoops` | 9.89% | ≈ 7.1 s | 45% (lexer) |
| …of which `Rt.stringCompare` → `EStrs.compare` → `Arrays.compare` → `ArraysSupport.mismatch` | 7.39% | ≈ 5.3 s | |
| …`Rt.stringEq` | 1.21% | ≈ 0.9 s | |
| `eco.kernel.elm.String` kernels | 0.92% | ≈ 0.7 s | |
| hashing: `ValueHash`/`FNV`/`Hashed`/`HashOps` | 7.84% (`ValueHash` 5.74%) | ≈ 5.6 s | 5.6% of cold, about 13 s |
| `eco.runtime.JsArrays` (leaf) | 8.19% | ≈ 5.9 s | 2.5% |
| `Array_getHelp`/`setHelp` (program, inclusive) | 19.99% | ≈ 14 s | 4.2% (leaf) |
| a closure call under a kernel/runtime loop (`ListOps`, `JsArrays`, `ListBuilder`, `StringLoops`, kernel `JsArray`/`List`/`String`/`Dict`; callee bodies included) | 13.0% | ≈ 9.3 s | 5.5% |
| interpreter (leaf frame type) | 4.16% | ≈ 3.0 s | 1.25%, about 3.5 s |
| lexer `unsafeIndex` | 0.03% | ≈ 0 | 63% |

Top leaf methods: `ArraysSupport.mismatch` 7.57% (458 samples under `EStrs.compare` and 54 under
`EStrs.equal`), `Array_getHelp` 7.20%, `JsArrays.length` 6.99%, `Rt.getTag` 3.62%, `readPointCellS` 2.85%,
`Structural.customs` 2.71%, `Pap.call1` 2.56%, `Structural.equal` 1.60%, `Array_setHelp` 1.52%,
`ValueHash$Hasher.slot` 1.51%.

Leaf frame types: 66.9% inlined, 28.9% compiled, 4.16% interpreted.

**`Structural`.** All 631 samples enter through `Structural.equal`, none through compare. The callers are
`Kv_getHelp` (the `Data.HashMap` bucket key compare, four instances, 4.8%),
`TypeTable.findStamped` (0.75%) and the mono solver (`classifyApp`, `sameCanTypeIgnoringArrows`,
`classifyLambdaHead`, `sameGlobalAncestors`; about 1%).

**String compare.** `Rt.stringCompare` comes from `Dict_get` (247 of 458 samples), `Dict_insertHelp` and
`Dict_removeHelp`: String-keyed `Dict`s. It is a new hot spot. `EStrs.compare` calls `Arrays.compare` on the
two byte arrays, whose vectorised `mismatch` has a set-up cost that dominates on short keys. EStrBench
measures `cmp20` at 5.4–7.5 ns, against 1–2 ns for `java.lang.String` (RB).

### 3.3 The lexer step allocates nothing

`unsafeIndex` is lowered to `String.charFrom(long, Object) → int` (javap above). JFR allocation samples whose
stack holds `unsafeIndex`, `charFrom`, `restFrom`, `unconsChar` or `unconsRest`: **0 bytes of 107.9 GB**.
Everything under `Compiler_Parse_*` allocates 0.87 GB (0.8%), all of it for the AST and tokens. In the
micro-benchmark (§4.1) `charFrom` measures 0.28 ns and 0 B per step.

## 4. Micro-benchmarks (final runtime jar, `eco-jvmc` `14779f0d…`)

### 4.1 Lexer step (T-LEX): `/tmp/jvm5/p03a/bench/LexBench.java` over 200 KB, through the real kernels

| row | phase 4 (`before2`) | sub-plan 03 (`after2`) | **final** |
|---|---:|---:|---:|
| `uncons (slice i len s)` (unfused) | 284,999 ns, 1,195,106 B | 12.47 ns, 112 B | **6.15 ns, 32 B** |
| lexer walk, uncons the rest | 187,240 ns, 597,126 B | 22.87 ns, 80 B | **3.03 ns, 32 B** |
| `charFrom(i, s)` (fused, what the compiler runs) | | 0.86 ns, 0 B | **0.28 ns, 0 B** |
| `charFrom` + `restFrom` | | 3.52 ns, 32 B | 4.78 ns, 32 B |
| `length s` | 14,700 ns, 200,016 B | 0.15 ns | 0.11 ns, 0 B |
| append short | 12.71 ns, 64 B | 11.15 ns, 32 B | 8.22 ns, 32 B |
| `String.foldl` 52 chars | 14.43 ns, 64 B | 10.25 ns, 0 B | 5.70 ns, 0 B |
| trim 52 | 39.25 ns, 288 B | 44.57 ns, 88 B | 12.69 ns, 88 B |
| split " " 52 | 245.2 ns, 960 B | 181.6 ns, 608 B | 143.0 ns, 608 B |
| `toInt "123456"` | 26.90 ns, 48 B | 33.79 ns, 24 B | 28.24 ns, 24 B |

RB's `EStrBench` (`research5/RB-method/bench/real/run.sh`, `CP=` the runtime jar; median ns, B/op; mono /
mixed profiles):

| row | mono | mixed |
|---|---|---|
| `idx` | 0.06, 0 B | 0.06, 0 B |
| `unc` (unfused) | 19.4 (min 9.9), 112 B | 12.1, 112 B |
| `fused` | 2.80, 32 B | 5.04, 32 B |
| `fusedEsc` | 7.69, 32 B | 3.70, 32 B |
| `eq20` | 5.65, 0 B | 6.74, 0 B |
| `cmp20` | 5.44, 0 B | 6.85, 0 B |
| `fnv20` | 9.11, 0 B | 9.20, 0 B |
| `crc20` | 10.98, 0 B | 13.37, 0 B |
| `hash20cached` | 1.37, 0 B | 1.88, 0 B |
| `app10+10` | 11.28, 64 B | 11.49, 64 B |

These are within the spread of sub-plan 01's final run (`/tmp/jvm5/p01/bench-final.txt`).

### 4.2 Hashing (`/tmp/jvm5/cpp/bench/java/hb/HashBench`; mode "old" is the walker only; ns per hash)

| case | RC baseline (`RC-method/bench-results.txt`) | final, walker | final, typed / slot |
|---|---:|---:|---:|
| (Int, Int) tuple | 15.54 | 3.68 | **2.63** (typed chain) |
| (Int, String) tuple | | 10.69 | **3.87** (typed chain) |
| MonoType-like node, `FNV.hashed` | 134.97 | 92.21 | **3.64** (slot) |
| node, `ValueHash.hash` | 135.17 | 90.48 | **3.34** (slot) |

### 4.3 Array fold (`/tmp/jvm5/cpp/bench/proj/src/FoldBench.elm`: 8 Int folds over a 100,000-element Array, 2,000 rounds, so 1.6 G elements)

Each configuration was compiled by the JS-hosted compiler and lowered by the tree's `eco-jvmc`. Three runs
each, whole-program wall:

| config | wall | ns per element (including start-up) |
|---|---:|---:|
| `arrayTemplates`/hash off | 2.49 / 2.50 / 2.50 s | ≈ 1.56 |
| on (the profile's setting) | **0.69 / 0.68 / 0.71 s** | ≈ 0.43 |

That is 3.6x. RD §7.1 predicted 5.2x for the polluted kernel site against a call-site loop.

### 4.4 Equality (`/tmp/jvm5/p09/bench/p09/EqBench2`, with the inputs built by `EStrs.fromJava`; one JVM, median of 11, ns)

| case | p09 baseline (java.lang.String) | p09 new (java.lang.String) | **final (EStr)** |
|---|---:|---:|---:|
| strings | 9.58 | 2.02–2.34 | **5.47** |
| custom `Ident s` | 15.38 | 3.73–5.08 | 8.66 |
| custom 2-level | 50.54 | 22.4–22.8 | 25.50 |
| record {row,col} | 12.88 | 3.21–3.25 | 3.81 |
| custom tag differs | 11.39 | 2.41–2.44 | 2.17 |
| tuple (String, Int) | 32.32 | 8.10–8.30 | 12.02 |
| list of 8 Ints | 18.27 | 14.0–14.2 | 12.44 |
| 5-slot custom | 114.20 | 66.6–71.4 | 66.68 |
| cmp tuple (Int, Int) | 2.10 | 1.50–1.55 | 1.46 |
| cmp list of Strings | 14.87 | 10.2–12.2 | **16.77** |
| cmp Int | 2.38 | 1.33–1.56 | 1.23 |

The stage-1 split holds for the non-String rows. Rows with a String are 2–4 ns slower than p09's
`java.lang.String` run: equality and compare of EStr cost 5–7 ns against `String`'s intrinsic. String
compare of a list is now slower than p09's baseline. This matches the self-compile hot spot in §3.2.

### 4.5 Phase-3/4 benchmark set

| benchmark | phase 3 | phase 4 final | **phase 5** |
|---|---:|---:|---:|
| BenchRecordFold / BenchListInt / BenchDictInt (`research3/RA-method/run-bench.sh`, then 4 more runs; median of 5) | 5.71 / 1.65 / 3.22 s | 5.73 / 1.73 / 3.25 s | **5.30 / 1.72 / 3.17 s** (RecordFold 4.99–5.72) |
| RA patterns (`research4/RA-method/elm/run-elm-bench.sh`, N and 2N, 5 runs; ns / B per call) | | P1 8.85–9.14 / 24, P2 10.88 / 24, P3 2.77 / 14.0, P4 3.36 / 0, P5 4.25 / 0, P6 0.81 / 0.3, P7 1.20 / 0, P8 4.48–4.89 / 5.9, P9 4.88–5.23 / 8.0 | **P1 9.55 / 24, P2 10.68 / 24, P3 2.79 / 14.3, P4 3.34 / 0, P5 4.44 / 0, P6 0.82 / 0.3, P7 1.09 / 0.1, P8 4.81 / 5.9, P9 4.83 / 8.0**; every checksum equal |

There is no regression beyond run-to-run spread.

## 5. Budgets

| measure | budget | phase 4 | **phase 5** |
|---|---|---:|---:|
| compiler `--version`, cold JVM (15 runs, wall by `date +%N`) | ≤ 250 ms | 210 ms | **212 ms** median (205–241) |
| hello-world start-up (`java -jar hello.jar`, built by the JVM-hosted compiler; 15 runs) | ≤ 70 ms | 50 ms | **53 ms** median (49–68) |
| compiler jar | ≤ 36 MB | 33,248,485 B | **33,788,409 B** (+540 KB; 20,284 entries) |
| runtime jar | | 2,602,224 B (phase-4 `fbb0a0d2…`, estimated as `e1fd272c…` 2,598,526 + 3,698) | **2,668,102 B** (+66 KB, +2.5%) |

## 6. Targets

| Id | Target | Result | Met |
|---|---|---|---|
| T-LEX | `uncons (dropLeft i s)` under 10 ns, at most one small object | unfused 6.15 ns / 32 B (one rest slice); the fused form the compiler runs is 0.28 ns / 0 B; 0 bytes allocated by the lexer step in the self-compile | **met** |
| T-SELF | cold J2 ≤ 110 s, stretch 80 s | 76.8 s (J2 in the bootstrap: 75.1 s) | **met, stretch met** |
| T-ALLOC | ≤ 200 GB | ≈ 107 GB (GC log 101.6 + 5.4 live eden; JFR 107.9) | **met** |
| T-STR | no Elm value is a `java.lang.String`; full E2E with the check on | 1,913 pass, 0 string records; stress 0 records | **met** for programs. Two runtime self-tests still pass `java.lang.String` values and crash (§8.1) |
| T-GATES | every phase-4 gate | E2E, stress, fixtures, forbid, jar output, ABI, census, determinism, smoke, bootstrap, native `elm-tests` and `full` pass (§7) | **missed in two places**: the `jvm-selftest` blind spot with two un-migrated tests (§8.1) and the two access guards (§8.2) |
| T-BUDGET | `--version` ≤ 250 ms, hello ≤ 70 ms, jar ≤ 36 MB | 212 ms, 53 ms, 33.79 MB | **met** |
| T-EXACT | output byte-identical to native | the E2E gate passes (1,913) | **met** |

H14 stage-2 criterion ("more than 2 s of the self-compile in `Structural`"): **met: about 6.7 s** (9.33% of
samples). Stage 2 was not built. It needs a decision (§9).

## 7. Native regression and tool rebuild

Alone on the machine, each run once with `ECO_HOME` unset (`env -u ECO_HOME`), under both locks. Outputs:
`/tmp/jvm5/p10/native-{elm-tests,full}.txt`.

| Gate | Result |
|---|---|
| `elm-tests` | **passed**: eco/system 918/918, compiler front end 22,592/22,592 (2:50) |
| `full` | **passed** the first time (17:16 wall). Native test binary **3,448/3,448**. JS-target E2E **351 passed / 16 skipped**. JS kernel override, compiler IO, Node addon, driver-cli and MAX smoke checks all passed; 0 failures |

`full` deleted `eco-jvmc` and the runtime jar from the build tree, as in phase 4. Rebuilt with
`cmake --build build --target eco-jvmc jvm-runtime jvm-box-census` from the unchanged tree:
- `eco-jvmc` **`14779f0d92c203ec2b06f7b42157811a`**, identical;
- runtime jar **`7bcd05d99bf80d6ccddbe812bcd62c78`**, identical to this run's earlier rebuild;
- census agent `d0af9d92…`, which is not byte-reproducible (phase 4 §7).

Behaviour after the rebuild:
- 63 E2E tests (filter `StringK,Uncons,HashTyped,ArrayTemplate,Eq`, strings check on) pass, with 0 string
  records;
- kernel ABI G1 77/77, with 21 twin rows.

## 8. Open items and anomalies

### 8.1 `jvm-selftest` passes with two crashed self-tests

`runtime.PrinterTest` and `runtime.PrinterRawSlotsTest` construct Elm values from Java literals (labels
`"one"`, `"v"`, …). Since H8 step 4 removed acceptance (`Rt.isStr` → `StrCheck.stray`), each test throws
`StrCheck$Violation: java.lang.String used as an Elm value` in its worker thread. Because `main` only
`join`s that thread, the process exits 0 and the target reports success. Both were reproduced alone
(`/tmp/jvm5/p10/selftest-runtime.*.txt`: exit 0, no check summary).

These are two of the files the master plan's "42 test files change only their construction of inputs"
rule covers. They were missed. The fix is test-only and needs an owner:
- route their inputs through the test helper;
- make the two `main`s exit non-zero when the worker thread dies, or make the target fail on a missing
  summary line.

Until then, the printer self-tests do not check anything.

### 8.2 Access guards fail on phase-5 code

`test/scripts/check-jvm-shape-access.sh` reports 10 direct references:
- `Structural` and `ValueHash$Hasher` read `Custom.tag` and `Cons.tail`;
- `EStrs` reads `Cons.tail`;
- the tests `HashOpsTest` and `StructuralAgreementTest` construct shapes directly.

`check-jvm-array-access.sh` reports 8 casts and tests (`[D [I [J [Object`) in `ValueHash$Hasher.array`.

All of these come from the phase-5 equality and hash rewrites (direct field reads on hot paths, for
inlining). Either allow-list them with their reason, or route them through `Shapes`/`JsArrays`
accessors. This is for the owner of sub-plans 06 and 09, or the close-out. Outputs:
`/tmp/jvm5/p10/guard-*.txt`.

### 8.3 New hot spot: String compare in String-keyed `Dict`s

This takes 7.4% of the self-compile (≈ 5.3 s), almost all in `ArraysSupport.mismatch` under `EStrs.compare`.
EStr compare and equality cost 5–7 ns for 20-unit keys, against 1–2 ns for `java.lang.String`
(EStrBench, EqBench2). A scalar loop for short byte-form keys, with `Arrays.compare` only beyond 16–32
bytes, would probably recover most of it. Not measured.

### 8.4 Other anomalies

- **Peak RSS** rose from 11.3 to 12.4 GB at `-Xmx14g` while allocation fell 26x. Eden sizing is the likely
  cause (§3).
- **The installed runtime jar differed from the tree's build** (`10592225…` against `7bcd05d9…`, 81 bytes).
  The tree's jar reproduces exactly (§7), so the installed one predates the final sources. Every gate here
  ran on `7bcd05d9…`.
- **Plan front matter** is stale: sub-plans 02, 03 and 09 say `not-started` and the master plan
  `not-started`, though the work is in the tree. This is for the close-out.
- **JIT CPU** (64.5 s) now nearly equals mutator CPU on the cold compile and exceeds it on the warm one
  (48.9 against 43.1 s). It runs on other cores, but interpreter time is 3 s (4.2% of samples). An AOT
  cache or CDS archive (phase-4 item) is now a larger relative lever.
- **Remaining gap to native** is 1.21x cold and 1.11x warm. The largest JVM-only items are
  `Array_getHelp`/`JsArrays.length` (persistent Array walks, ≈ 14 s inclusive), `Structural` 6.7 s,
  String compare 5.3 s and hashing 5.6 s.

## 9. Decisions needed

1. **H14 stage 2.** The criterion is met (≈ 6.7 s in `Structural`, more than 2 s). Most of it is
   `Data.HashMap` bucket key equality (`Kv_getHelp`, 4.8%) and `TypeTable.findStamped`. Per-type `eq`
   methods would cover them. Cheaper alternatives may get most of it: a typed key compare in
   `Kv_getHelp`'s specialisations, for example.
2. **Who fixes §8.1 and §8.2.** Both are test or guard changes, not product behaviour.
3. **Whether to act on §8.3** (String compare fast path) before the close-out.
