# JVM phase 5 report: strings, hashing, templates, equality

The final measurements of phase 5 (`plans/jvm-phase5-00-master.md`, sub-plan 10). There were two runs, both
on 2026-12-13, each by one agent alone on the machine (12 CPUs), one job at a time, with heavy jobs under
`flock /tmp/jvm2/heavy.lock`:

- **First run** (raw data under `/tmp/jvm5/p10/`). Its findings led to the later fixes.
- **Final re-gate run** (raw data under `/tmp/jvm5/regate/`). It ran on the final tree, after these
  changes:
  1. the fix round: the printer self-tests repaired, a worker-thread failure now fails its self-test,
     guard references routed through accessors, and a short String compare fast path;
  2. typed equality: `eco-jvmc` generates `eco/program/Eq.eq$<id>` methods, and the JVM profile has
     `valueEqTypes: true`;
  3. the string library: a vectorisable `indexOf`, composed and cached rope hashes, hash-based
     inequality for long Strings, and native's append policy that hashes long unhashed parts;
  4. `eco.runtime.StructuralAgreementTest` added to the shape guard's allow-list (user-approved).

Unless a number is labelled "first run", it is from the final run.

**Tools of the final run.** The runtime jar is `8bb2582d0f5546b33f2dbf9ba6ec7917` (2,674,348 bytes); the
`jvm-runtime` rebuild had no work to do. `eco-jvmc` is `00347f9bf2ce76509420b65e19add484`. The brief expected
`438dc1a6…`, but the binary installed at 18:43 was not the tree's build: `cmake --build build --target eco-jvmc`
recompiled all 19 objects, `EcoToJvmEquality.cpp` among them, and relinked. Its behaviour is the same. Both
binaries lowered all 5,577 corpus `.mlir` files under `build/test-jvm/corpus/jvm` to byte-identical jars,
and failed identically on the three `CompilerIssue2281LongLineListTest` inputs, which exceed the
method-size limit (`/tmp/jvm5/regate/jvmc-eq/result-all.txt`). The two binaries have the same size and
different build ids. Census agent: rebuilt. JDK 27.0.1.1. Compiler jar of the bootstrap:
`ee1dd36a0afbcca354d6ae8a0b78c541`, 33,832,256 bytes. First run: `eco-jvmc` `14779f0d…`, runtime `7bcd05d9…`,
compiler jar `a68a6809…`.

## 1. What was built (from the tree and the sub-plans)

- **Strings (H1–H8; sub-plans 01–03).** `eco.runtime.EStr` is one final class: a `byte[]` (ASCII) or a
  `char[]` (UTF-16), with offset, length and a cached hash. `ERope` is the rope node, `EStrs` holds the
  static operations, `EStrBuilder` is the builder, and `StrCheck` implements `-Deco.strings.check`.
  - Slices longer than 128 units share their parent's array; `uncons` always shares the rest.
  - The hot accessors are under the inlining limit.
  - `Rt.isStr` throws on a `java.lang.String`: H8 step 4 removed acceptance.
  - Literals are `private static final` fields of each generated class.
  - Since the first run, the library also has a vectorisable `indexOf`, rope hashes composed from their
    parts and cached, inequality decided by the hash for long Strings, and native's append hash policy.
- **Uncons fusion (H9; 04).** `EcoToJvmUncons.cpp`. The lexer's `unsafeIndex` is one `String.charFrom` call.
- **Compiler switches (05).** `stringTemplates`, `eco.string.append` for String `++`, and `valueEqTypes`. The
  JVM profile now has `hashIntrinsic`, `hashedSpine`, `arrayTemplates`, `stringTemplates` and **`valueEqTypes`**
  on; `spanIntrinsics` stays off.
- **Hash intrinsics (H10; 06).** `EcoToJvmHash.cpp`, `HashSlot`, and `ValueHash` without `invokedynamic`.
- **Array and string templates (H11, H12; 07, 08).** `EcoToJvmArray.cpp`, `EcoToJvmString.cpp` and
  `StringLoops`.
- **Equality (H14).** Stage 1 is the split `Structural.equal`. **Stage 2 is now built**:
  `EcoToJvmEquality.cpp` generates one `Eq.eq$<id>(Object,Object)Z` per type it can specialise, and falls
  back to `Structural` otherwise (reserved tags, type variables).

## 2. Gates (final tree)

| Gate | Final run | First run | Phase 4 |
|---|---|---|---|
| E2E tier `--tier e2e --strings-check --box-census` (BOXES enforced) | **1,913 pass, 6 skip, 0 fail** (whole corpus recompiled for the new profile). Strings check: 1,684 runs, **0 literal records, 0 records of missed producers**. BOXES **33/33** within the limit, 1 only by the allow-list (`elm/KernelCallOverAppliedTest`, U1 `Closure.holdC`). Kernel census 354 declarations, 0 unresolved | 1,913 / 6 / 0 | 1,913 / 6 / 0 |
| stress tier (`n=10,m=50,seed=1`, strings check, census) | **115/115**, 0 string records (1:16) | 115/115 | 115/115 |
| `jvm-e2e-forbid` (e2e + stress) | **2,028 pass, 6 skip, 0 fail** (5:19) | 2,028 / 6 / 0 | 2,028 / 6 / 0 |
| `jvm-fixtures` / `run-jvm-fixtures.js --self-test` | **243/243** / **4,185/4,185** checks | 243 / 4,170 | 243 / 4,090 |
| `run-jvm-e2e.js --self-test` | 203/203 unit cases; parser identical to `CheckPatterns.hpp` on 2,176 sources | same | same |
| `jvm-selftest` | **62 programs, exit 0.** Each was also run by hand (`/tmp/jvm5/regate/selftest-hand/summary.tsv`): all 62 exit 0, none prints an exception, and 61 print a summary with **0 failures** (680,743 checks in all; `Smoke` prints no count by design). `PrinterTest` 83 checks and `PrinterRawSlotsTest` 24 now really run | 62, but 2 crashed unnoticed on a worker thread | 50/50 |
| `jvm-classfile-test` / `jvm-dialect-test` / `jvm-lowering-test` | **82 / 29 / 35** passed, 0 failed | 82 / 28 / 33 | 82 / 23 / 22 |
| `run-jar-output-tests` | **9/9** | 9/9 | 9/9 |
| kernel ABI | G1 **77/77**, G2 **83/83**, workers **88/88**, compiler census **122/122**, **21** twin rows, 0 missing. The final M1's `is_kernel` declarations are exactly the census's 122 symbols | same | 77/83/88/134, 21 |
| `check-jvm-shape-access.sh` | **OK, 0 references, exit 0** (1,121 classes) | failed (10 references) | OK |
| `check-jvm-array-access.sh` | **OK** (827 classes; 126 array casts in 52 methods, all in allowed places) | failed (8) | OK |
| `check-jvm-kernel-boxing.sh` | report written (not a gate): 818 sites, 9 allow-listed | 818 / 9 | |
| determinism | M1 lowered on 1, 4 and 12 CPUs (`taskset`): **three byte-identical jars, identical to jar1** (`ee1dd36a…`). 9.63 s / 685 MiB, 4.45 s / 476 MiB, 4.69 s / 480 MiB | identical; 9.07 / 4.36 / 4.26 s | identical |
| `jvm-bootstrap-smoke` | **114 same, 0 different** (default, profile, jar; 8:07) | 114 / 0 | 76 same |
| `jvm-bootstrap` | **fixed point: M1 == M2** (14,617,144 bytes, md5 `cf120cb4…`), **jar1 == jar2 == jar3** (33,832,256 bytes, `ee1dd36a…`), and the JVM-hosted `make --output=.jar` equals jar1. J1a 9:28.7 / 9,654 MiB; **J2 1:15.72 / 9,965 MiB**; **J2j 1:20.84 / 10,610 MiB**; 12:15 in total | M1 14,613,260; jar 33,788,409; J2 1:15.07 / 9.1 GiB; J2j 1:20.35 | J2 4:40–4:52 |
| native `elm-tests` (`ECO_HOME` unset) | see §7 | passed | passed |
| native `full` (`ECO_HOME` unset) | see §7 | passed | passed |

The 6 skips are the same as in phases 2–4: five `-- SKIP-JVM:` tests and one `-- JS-ONLY:` test. No timing
flake occurred: `LiveHttpUpgradeGoneTest`, `WebSocketHeartbeatTest` and `ProcessRunDurationTest` passed in
every run, so nothing was rerun.

### 2.1 Box census (run time), against phase 4

| Run | Phase 4 | Final run | Causes |
|---|---:|---:|---|
| E2E tier, 1,684 programs | 8,232 | **8,232** | W1 6,240 (4 programs), W3 1,484 (4), U1 485 (24), K3 23 (3); 1,654 programs make none. The `.causes.tsv` is identical to the first run's |
| stress tier, 115 programs | 150 | **150** | K3 150 (2 programs) |
| compiler compiling HashTypedTest (`jvm-box-census-programs.sh compiler`) | 418 | **418** | U1 418 (`Closure.holdJ`). Output identical with and without the agent; 5.40 s plain |
| BenchRecordFold / BenchListInt / BenchDictInt | 0 / 0 / 0 | **0 / 0 / 0** | |

There is no box outside the allow-list anywhere (forbid mode, above). Typed equality added none.

## 3. Self-compile

The method is that of `self-compile-performance.md` §1–§2. The scripts are copies in
`/tmp/jvm5/regate/why/bin/` (only the paths changed), and the runs are in `/tmp/jvm5/regate/why/runs/`.
- Each run is cold: a fresh project and a fresh `ECO_HOME` with no package artifacts.
- Each uses the J2 command line (`-Xmx14g -Xss16m -XX:-DontCompileHugeMethods`, G1,
  `--config=test/jvm/eco-jvm-profile.json`) and a copy of the final bootstrap's jar (`ee1dd36a…`).
- Every run's output was byte-identical to M2 (`cmp`).
- Three plain runs, `jvm1a`, `jvm1b` and `jvm1c`, ran with a GC log, a safepoint log and `-XX:+CITime`,
  each starting at load below 2.
- `jvm3` is the JFR run (`settings=profile`, with the `EcoMain` `halt`→`exit` override).
- `jvm5warm` is a warm rerun in jvm3's project, with JFR as in phase 4.
- `nat1` and `nat3warm` are the same-day native runs with `/tmp/jvm2/driver/bk/bin/eco` (md5
  `f00e487c…`, unchanged).

| | jvm1a | jvm1b | jvm1c | **median** |
|---|---:|---:|---:|---:|
| wall, cold | 76.64 s | 73.11 s | 74.18 s | **74.2 s** |
| user / sys | 155.9 / 5.4 s | 166.7 / 3.5 s | 168.7 / 4.2 s | 166.7 / 4.2 s |
| mutator thread CPU (`eco-main`) | 73.3 s | 68.9 s | 70.3 s | **70.3 s** |
| GC thread CPU (workers + concurrent) | 19.9 + 4.5 s | 22.2 + 3.9 s | 20.2 + 5.7 s | 25.9 s |
| JIT thread CPU (CITime total; C2) | 59.0 s (62.4; 55.8) | 68.8 s (73.6; 66.9) | 69.7 s (74.2; 67.4) | 68.8 s |
| GC pauses (young/mixed collections) | 2.19 s (46) | 2.40 s (48) | 2.31 s (49) | **2.31 s** |
| allocation (GC-log heap deltas + eden at exit) | 100.5 + 5.3 GB | 103.9 + 1.6 GB | 107.7 + 0.0 GB | **≈ 106 GB** |
| peak RSS | 12.06 GB | 10.02 GB | 10.31 GB | **10.3 GB** |

| | phase 4 JVM | first run | **final run (median)** | native (today) | final / native |
|---|---:|---:|---:|---:|---:|
| wall, cold | 284.5 s | 76.8 s | **74.2 s** (range 73.1–76.6; JFR run 74.0 s; bootstrap J2 75.7 s) | 63.5 s (first run 63.3) | **1.17x** |
| user / sys | 369.1 / 6.7 s | 163.3 / 4.3 s | 166.7 / 4.2 s | 99.2 / 2.4 s | |
| mutator thread CPU | 276.9 s | 73.2 s | **70.3 s** | 62.2 s (`eco`) | 1.13x |
| GC thread CPU | 37.1 s | 25.4 s | 25.9 s | 37.6 s (mark 21.3, cmark 8.2, tenure 8.1) | |
| JIT thread CPU | 53.9 s | 64.5 s | 68.8 s | none | |
| GC pauses | 5.3 s | 2.35 s | 2.31 s | (4.0 s, first run) | |
| allocation | 2,756 GB | ≈ 107 GB | **≈ 106 GB**; JFR sample weights 107.7 GB | | |
| peak RSS | 11.3 GB | 12.4 GB | 10.3 GB (range 10.0–12.1) | 7.4 GB | |
| warm compile (artifacts present) | 52.6 s | 45.2 s | **43.7 s** (mutator 41.2 s, JIT 47.0 s, RSS 8.0 GB), with JFR | 40.8 s (mutator 39.8 s) | 1.07x |

Allocation is in the units the first run used: `gcsum.py` reports MiB/1,024 and `es.py` uses 2^30, so
"GB" here means GiB. Peak RSS varies by 2 GB between identical runs: it depends on how far G1 lets eden
grow before a collection. In `jvm1a` eden held 5.3 GB at exit; in `jvm1c` it held 0.

### 3.1 Phase timeline and split (JFR `jvm3`, `eco-main` samples)

6,541 `eco-main` samples over 69.9 s of mutator CPU: **10.69 ms per sample**. The phase rules are those of
`timeline.py`.

| wall (10 s buckets) | MLIR | mono | type check | lexer/parse | other (canonicalise, build, I/O) |
|---|---:|---:|---:|---:|---:|
| 0–10 s | 0 | 0 | 49% | 19% | 32% |
| 10–20 s | 0 | 0 | 82% | 0 | 18% |
| 20–30 s | 0 | 0 | 86% | 0 | 14% |
| 30–40 s | 0 | 90% | 6% | 0 | 4% |
| 40–60 s | 0 | 82–85% | 14–17% | 0 | 1–2% |
| 60–70 s | 69% | 31% | 0 | 0 | 0 |
| 70–74 s | 99% | 0 | 0 | 0 | 1% |

| phase | native (phase 4, gdb, ±3 s) | phase 4 JVM | first run | **final run** |
|---|---:|---:|---:|---:|
| parse/lex | ≈ 1 s | ≈ 203 s | ≈ 1.6 s | **≈ 1.6 s** |
| type check | ≈ 22 s | ≈ 32 s | ≈ 25.6 s | **≈ 24.0 s** |
| monomorphize | ≈ 20 s | ≈ 32 s | ≈ 28.2 s | **≈ 27.7 s** |
| MLIR generation and writer | ≈ 8 s | ≈ 8 s | ≈ 9.5 s | **≈ 10.1 s** |
| other | ≈ 11 s | ≈ 9 s | ≈ 6.8 s | ≈ 6.4 s |

### 3.2 Where the time goes now

Inclusive shares of all 6,563 samples; seconds at 10.69 ms. The first-run column applies the same
patterns to the first run's recording (6,762 samples).

| area | **final** | seconds | first run |
|---|---:|---:|---:|
| `eco.runtime.Structural` on the stack | **5.42%** | ≈ 3.8 s | 9.33% (≈ 6.7 s) |
| generated `Eq.eq$<id>` on the stack | 2.19% | ≈ 1.5 s | (none) |
| either (all structural equality) | **7.13%** | **≈ 5.0 s** | 9.33% |
| strings: `EStrs`/`EStr`/`ERope`/`EStrBuilder`/`StringLoops` | **13.03%** | ≈ 9.1 s | 9.89% (≈ 7.1 s) |
| …`Rt.stringCompare` (String-keyed `Dict`s) | **8.44%** | ≈ 5.9 s | 7.39% (≈ 5.3 s) |
| …of which leaf `EStrs.compare` / leaf `ArraysSupport.mismatch` | 7.76% / 0.64% | | (in `mismatch`: 7.57%) |
| …`Rt.stringEq` | 2.22% | ≈ 1.6 s | 1.21% |
| …`EStrs.append`/`concat`/`join` (and helpers) | 2.07% | ≈ 1.45 s | 1.04% (≈ 0.74 s) |
| …CRC (`crcBytes`/`crcChars`/`crcWide`/raw-hash helpers) | 1.33% | ≈ 0.92 s | 0.27% (≈ 0.19 s) |
| `eco.kernel.elm.String` kernels | 1.20% | ≈ 0.8 s | 0.92% |
| hashing: `ValueHash`/`FNV`/`Hashed`/`HashOps` | 7.92% (`ValueHash` 5.81%) | ≈ 5.6 s | 7.84% (≈ 5.6 s) |
| `eco.runtime.JsArrays` | 8.47% | ≈ 5.9 s | 8.19% |
| `Array_getHelp`/`setHelp` (program, inclusive) | 20.84% | ≈ 14.6 s | 19.99% |
| a closure call (`Pap`/`Closure`/`fn.*`) below a kernel/runtime loop (`ListOps`, `JsArrays`, `ListBuilder`, `StringLoops`, kernel `JsArray`/`List`/`String`/`Dict`) | 14.34% | ≈ 10 s | 14.97% (the first run reported 13.0% under a narrower rule) |
| interpreter (leaf frame type) | 4.31% | ≈ 3.0 s | 4.16% |
| lexer `unsafeIndex` | 0.06% | ≈ 0 | 0.03% |

Top leaf methods:

| leaf | share |
|---|---:|
| `EStrs.compare` | 7.76% |
| `Array_getHelp` | 7.25% |
| `JsArrays.length` | 7.25% |
| `Rt.getTag` | 3.50% |
| `readPointCellS` | 3.20% |
| `Structural.customs` | 2.97% |
| `Pap.call1` | 2.53% |
| `EStrs.equal` | 2.06% |
| `ValueHash$Hasher.slot` | 1.94% |
| `Array_setHelp` | 1.68% |

Leaf frame types: 68.2% inlined, 27.5% compiled, 4.3% interpreted.

**Does the new append hash policy cost the self-compile? Barely: about 0.8 s, about 1% of mutator
time.** The split of all CRC samples (`why/bin/crcsplit.py`), by the first classifying frame above the
outermost CRC frame:

| reached from | samples | seconds | first run |
|---|---:|---:|---:|
| `append`/`concat`/`join`: `Rt.stringAppend` → `EStrs.append` → `composeTwo` → `composeRaw`/`hashRaw`, and `joinArray`/`concatArray` → `composeParts` | **72** | **≈ 0.77 s** | 0 |
| hashing proper (`ValueHash.stringHash` → `EStrs.hash`, `HashOps.mixString`) | 14 | ≈ 0.15 s | 18 (≈ 0.19 s) |
| equality/compare | 0 | 0 | 0 |

The policy's whole cost is the samples with `composeTwo`/`composeParts`/`composeRaw`/`cachedRaw` on the
stack: 1.20%, about 0.84 s. Append as a whole went from about 0.74 s to 1.45 s. The cold wall time did not
rise: 74.2 s median against 76.8 s. Allocation is unchanged (≈ 106 against 107 GB), and the policy
allocates nothing (0 JFR allocation samples under the compose helpers).

**Structural equality.** Typed equality moved about a quarter of it into `Eq.eq$` methods: 2.19%, mostly
`Kv_getHelp` specialisations in P40/P74/P71. It cut the total from 9.33% to 7.13% (≈ 6.7 → 5.0 s). The
largest remaining caller still reaches `Structural.equal` through `Rt.valueEq`: one `Data.HashMap`
`Kv_getHelp` specialisation, `P73.Kv_getHelp_$_38427`, with 172 samples (≈ 1.8 s). Next are
`TypeTable.findStamped` (57 samples) and `sameCanTypeIgnoringArrows` (18). Their key types get no typed
method (§9.3).

**String compare.** This is still the largest String cost, and it grew: 5.3 → 5.9 s. The short-run fast
path (`SHORT_RUN` = 12) replaced the vectorised `mismatch` (now 0.64% leaf) with a per-unit loop in
`EStrs.compare`, which is now the top leaf at 7.76%. On short keys whose first difference falls at a
varying position, the loop is slower than `Arrays.compare`. §4.6 measures 9.5 against 5.9 ns per
compare, and §9.2 has the details.

**`Rt.stringEq`** rose from 0.9 to 1.6 s. Typed equality calls it directly where `Structural` used to
answer, so the cost moved here from `Structural`; none of it is hashing (0 CRC samples under
equality).

### 3.3 The lexer step allocates nothing

JFR allocation samples whose stack holds `unsafeIndex`, `charFrom`, `restFrom`, `unconsChar` or `unconsRest`
total 25 MB of 107.7 GB. All 25 MB come from one sample, `String.uncons` →
`unconsRest` → `restFrom` → `share` in `Compiler_Parse_Number_charAtPos`: the number parser's `uncons`, not
the lexer step. Allocation under `unsafeIndex` is 0. Everything under `Compiler_Parse_*` is 1.32% of
allocation.

## 4. Micro-benchmarks (final runtime jar `8bb2582d…`)

Scripts: `/tmp/jvm5/regate/micro/run.sh` (the first run's sources, recompiled against the final jar) and
`micro/fold/run.sh`.

### 4.1 Lexer step (T-LEX): `LexBench` over 200 KB, through the real kernels

| row | phase 4 | first run | **final** |
|---|---:|---:|---:|
| `uncons (slice i len s)` (unfused) | 284,999 ns, 1,195,106 B | 6.15 ns, 32 B | **3.06 ns, 32 B** |
| lexer walk, uncons the rest | 187,240 ns, 597,126 B | 3.03 ns, 32 B | 5.69 ns, 32 B |
| `charFrom(i, s)` (fused, what the compiler runs) | | 0.28 ns, 0 B | **0.29 ns, 0 B** |
| `charFrom` + `restFrom` | | 4.78 ns, 32 B | 2.32 ns, 32 B |
| `length s` | 14,700 ns | 0.11 ns | 0.12 ns |
| append short | 12.71 ns, 64 B | 8.22 ns, 32 B | 11.84 ns, 32 B |
| `String.foldl` 52 chars | 14.43 ns | 5.70 ns | 7.37 ns, 0 B |
| trim 52 | 39.25 ns, 288 B | 12.69 ns, 88 B | 12.46 ns, 88 B |
| split " " 52 | 245.2 ns, 960 B | 143.0 ns, 608 B | 176.4 ns, 608 B |
| `toInt "123456"` | 26.90 ns | 28.24 ns | 26.14 ns |

Rows of 3–12 ns move by ±50% between single runs of this benchmark: compare the first run's `uncons`
and `walk` rows, which swapped. Append short went from 8.2 to 11.8 ns. Its 32-unit result is below
`HASH_MIN`, so the hash policy does not apply; this is within the run-to-run spread of `app10+10` below
(10.7–27.8 ns).

RB `EStrBench` (mono / mixed; median ns, B/op): `idx` 0.065 / 0.062; `unc` 20.6 (min 10.4) / 12.2;
`fused` 2.98 / 3.03; `fusedEsc` 7.01 / 3.14; `eq20` 5.62 / 6.80; `cmp20` 5.76 / 8.30; `fnv20` 9.23 / 9.28;
`crc20` 12.71 / 13.18; `hash20cached` 1.37 / 1.84; `app10+10` 16.6 (min 10.7) / 11.6, 64 B. All are within
the first run's spread, except `cmp20` mixed: 8.30 against 6.85.

### 4.2 Hashing (`HashBench`; ns per hash)

| case | RC baseline | first run, walker / typed-slot | **final, walker / typed-slot** |
|---|---:|---:|---:|
| (Int, Int) tuple | 15.54 | 3.68 / 2.63 | 3.85 / **2.67** |
| (Int, String) tuple | | 10.69 / 3.87 | 11.42 / **3.76** |
| MonoType-like node, `FNV.hashed` | 134.97 | 92.21 / 3.64 | 80.68 / **3.26** |
| node, `ValueHash.hash` | 135.17 | 90.48 / 3.34 | 80.28 / **3.27** |

### 4.3 Array fold (`FoldBench`: 1.6 G elements; compiled now by the JS-hosted compiler, lowered by the final `eco-jvmc`; three runs each)

| config | first run | **final** |
|---|---:|---:|
| `arrayTemplates`/hash off | 2.49 / 2.50 / 2.50 s | 2.53 / 2.64 / 2.51 s |
| on (first run's profile) | 0.69 / 0.68 / 0.71 s | **0.69 / 0.72 / 0.69 s** |
| today's profile (`valueEqTypes`, `stringTemplates` too) | | 0.68 / 0.67 / 0.68 s |

That is 3.6x, as before. All results equal `33333935321000`.

### 4.4 Equality (`EqBench2`: `Structural.equal` called directly, one JVM, median of 11, ns)

| case | p09 baseline | first run | **final** |
|---|---:|---:|---:|
| strings | 9.58 | 5.47 | 5.89 |
| custom `Ident s` | 15.38 | 8.66 | 8.67 |
| custom 2-level | 50.54 | 25.50 | 21.69 |
| record {row,col} | 12.88 | 3.81 | 5.06 |
| custom tag differs | 11.39 | 2.17 | 2.14 |
| tuple (String, Int) | 32.32 | 12.02 | 11.30 |
| list of 8 Ints | 18.27 | 12.44 | 14.05 |
| 5-slot custom | 114.20 | 66.68 | 63.15 |
| cmp tuple (Int, Int) | 2.10 | 1.46 | 1.49 |
| cmp list of Strings | 14.87 | 16.77 | 13.81 |
| cmp Int | 2.38 | 1.23 | 1.23 |

This measures `Structural`, not the generated `Eq.eq$` methods. It shows no regression beyond ±1.5 ns.

### 4.5 Phase-3/4 benchmark set

| benchmark | phase 4 final | first run | **final** |
|---|---:|---:|---:|
| BenchRecordFold / BenchListInt / BenchDictInt (`run-bench.sh` plus 4 runs; median of 5) | 5.73 / 1.73 / 3.25 s | 5.30 / 1.72 / 3.17 s | **5.19 / 1.73 / 3.21 s** (RecordFold 3.77–5.93) |
| RA patterns P1–P9 (`run-elm-bench.sh`; ns / B per call) | P1 8.85–9.14 / 24 … P9 4.88–5.23 / 8.0 | P1 9.55, P2 10.68, P3 2.79, P4 3.34, P5 4.44, P6 0.82, P7 1.09, P8 4.81, P9 4.83 | **P1 9.28 / 24, P2 9.67 / 24, P3 2.66 / 14.1, P4 3.39 / 0, P5 4.05 / 0, P6 0.72 / 0.3, P7 1.30 / 0, P8 4.22 / 5.9, P9 4.76 / 8.0**; every checksum equal |

No regression beyond run-to-run spread.

### 4.6 `EStrs.compare` on short keys (new; `/tmp/jvm5/regate/micro/cmp/CmpBench.java`)

The same class runs against both runtime jars, twice each: random keys `"n%07d"` (8 units) and 20-unit
keys with 19 units shared.

| keys | first-run runtime `7bcd05d9…` | final runtime `8bb2582d…` |
|---|---:|---:|
| 8 units, first difference varies | 5.97 / 5.87 ns | **9.50 / 9.45 ns** |
| 20 units, 19 shared | 6.79 / 6.80 ns | 6.89 / 6.71 ns |

The fast path is 60% slower on short keys whose difference falls at a varying position. This is the
cause of the `dc-sortby-string` regression (§5).

## 5. Compute benchmark suite (229 workloads, native vs JVM)

The full suite was re-run with the final tools exactly as before: same method, sizes and harness. The
result set is written up in `benchmarks-native-vs-jvm.md`, section "Final tree", beside the earlier run;
raw JSON is in `benchmarks-native-vs-jvm/final-tree/`.

| geomean JVM / native | earlier run | **final tree** |
|---|---:|---:|
| native sizes, steady (20:15) | 1.10 | **1.02** |
| native sizes, default warm-up (3/11) | 1.20 | **1.08** |
| 226 workloads with native ≥ 10 ms, steady | 1.09 | **1.00** |
| JavaScript sizes, default | 1.18 | **1.08** |
| string-search category, steady | 5.39 | **1.99** |
| strings category | 0.88 | 0.69 |
| seqdict/seqset/kv | 1.06 | 0.90 |

Workloads more than 15% slower than the earlier run, by JVM steady time. Each was checked by an A/B rerun
of both `bench.jar`s, alternating, three times:
- **`string-search-affix-utf8` 4.0x, `-rope` 2.2x, `-flat` 1.9x (real).** 82% of samples are in
  `EStrs.crcBytes` under `append` → `composeTwo`. Each round does `dropRight 1 p ++ "Z"`, which slices a
  1,023-unit affix into a fresh unhashed `EStr`, and the new policy then CRCs it on every `++`. CRC is
  table-driven below 4,096 bytes.
- **`dc-sortby-string` 1.25x (A/B 1.21x, real).** The short compare fast path (§4.6).
- **`ja-roundtrip` 1.64x and `list-filter-map` 1.22x.** Bimodal JIT outcomes; the default-warm-up
  figures did not move (0.97x and 0.93x).
- **Ten others at 1.16–1.52x steady** (`dc-array-map-boxed`, `list-filter`, `list-map`, `dc-sortby-int`,
  `dc-sortby-float`, `cb-array-filter-kernel`, `dc-list-mapn-float`, `bytes-dynamic`,
  `flatarray-map-string`, `array-build`). They were 0.82–1.09x in the A/B: noise.

## 6. Budgets

| measure | budget | phase 4 | first run | **final** |
|---|---|---:|---:|---:|
| compiler `--version`, cold JVM (15 runs, wall by `date +%s%N`) | ≤ 250 ms | 210 ms | 212 ms | **220 ms** median (213–229) |
| hello-world start-up (`java -jar hello.jar`, built by the JVM-hosted compiler; 15 runs) | ≤ 70 ms | 50 ms | 53 ms | **53 ms** median (50–64) |
| compiler jar | ≤ 36 MB | 33,248,485 B | 33,788,409 B | **33,832,256 B** (20,287 entries) |
| runtime jar | | 2,602,224 B | 2,668,102 B | **2,674,348 B** |

## 7. Native regression and tool rebuild (final run)

Run last, alone on the machine, each once with `ECO_HOME` unset (`env -u ECO_HOME`), under both locks.
Outputs: `/tmp/jvm5/regate/native-{elm-tests,full}.txt`.

| Gate | Final run | First run |
|---|---|---|
| `elm-tests` | **passed**: eco/system 918/918, compiler front end **22,593/22,593** (2:50) | 918 / 22,592 |
| `full` | **passed** the first time (17:05 wall). Native test binary **3,448/3,448**; JS-target E2E **351 passed / 16 skipped** (eco-system 282 + 16 skipped, elm-conformance 69). The remaining checks end `OK: 0 failure(s)` | passed (17:16), 3,448, 351 / 16 |

`full` deleted `eco-jvmc` and the runtime jar from the build tree, as before. Rebuilt with
`cmake --build build --target eco-jvmc jvm-runtime jvm-box-census` from the unchanged tree:
- `eco-jvmc` **`00347f9bf2ce76509420b65e19add484`**, identical to this run's earlier rebuild;
- runtime jar **`8bb2582d0f5546b33f2dbf9ba6ec7917`**, identical;
- census agent `35e2892a…`, which is not byte-reproducible (phase 4 §7).

Behaviour after the rebuild:
- 63 E2E tests (filter `StringK,Uncons,HashTyped,ArrayTemplate,Eq,StringSearch,EqTyped`, strings check
  on) pass, with 0 string records;
- kernel ABI G1 77/77, with 21 twin rows;
- the shape guard is OK.

## 8. Targets (final run)

| Id | Target | Result | Met |
|---|---|---|---|
| T-LEX | `uncons (dropLeft i s)` under 10 ns, at most one small object | unfused 3.06 ns / 32 B (one rest slice); the fused `charFrom` the compiler runs is 0.29 ns / 0 B; 0 bytes allocated by the lexer step in the self-compile | **met** |
| T-SELF | cold J2 ≤ 110 s, stretch 80 s | 74.2 s median of three (73.1–76.6); bootstrap J2 75.7 s | **met, stretch met** |
| T-ALLOC | ≤ 200 GB | ≈ 106 GB (GC log plus eden at exit; JFR 107.7) | **met** |
| T-STR | no Elm value is a `java.lang.String`; full E2E with the check on | E2E 1,913 pass and stress 115, both with 0 string records; the self-tests that crashed in the first run now pass with real counts | **met** |
| T-GATES | every phase-4 gate | all pass (§2, §7), including `jvm-selftest` with every program checked by hand and both access guards | **met** (the first run missed it on the self-tests and the guards) |
| T-BUDGET | `--version` ≤ 250 ms, hello ≤ 70 ms, jar ≤ 36 MB | 220 ms, 53 ms, 33.83 MB | **met** |
| T-EXACT | output byte-identical to native | E2E gate 1,913 pass | **met** |

H14 stage 2 was built. It moved about 1.7 s from `Structural` into typed methods. About 3.8 s still goes
through `Structural`, mostly one `Kv_getHelp` specialisation (§9.3).

## 9. Open items and anomalies

### 9.1 The append hash policy: small in the compiler, large in the affix benchmarks

The self-compile spends about 0.8 s (1%) in CRC reached from `++`/`concat`/`join` (§3.2), and the cold
wall did not rise. The `string-search-affix-*` workloads are 2–4x slower (§5). The cost is
`dropRight`/`dropLeft` slices over 128 units: each is a fresh `EStr` with no hash, and it is CRC'd once
per append, scalar, below 4,096 bytes. Possible remedies, none measured:
- a faster CRC for 128–4,096 bytes (`java.util.zip.CRC32C` over a `byte[]` view; the wide path already
  uses it from 4,096);
- not filling the hash of a short-lived shared slice. This diverges from native's policy, but only in
  when the cache is filled, not in the hash value.

### 9.2 The short String compare fast path is a regression (repaired, see §11)

`SHORT_RUN` = 12 sends keys of up to 12 units through a per-unit loop. It is 60% slower than the earlier
`Arrays.compare` on 8-unit keys (9.5 against 5.9 ns, §4.6), it causes `dc-sortby-string`'s 1.21x, and it
did not reduce the self-compile's String-compare share: 7.39% → 8.44% (≈ 5.3 → 5.9 s). Reverting it, or
keeping only the first-unit test before `Arrays.compare`, is a one-line change for the owner of
`EStrs`.

### 9.3 Typed equality misses the hottest `Kv_getHelp`

`P73.Kv_getHelp_$_38427` still calls `Rt.valueEq` → `Structural.equal`: 172 samples, ≈ 1.8 s. So do
`TypeTable.findStamped` and the mono solver's comparisons. Other `Kv_getHelp` specialisations use
`Eq.eq$`. Either the key type has a reserved tag or a type variable, or `eco.value.eq` there carries no
type. Not investigated further.

### 9.4 Other anomalies

- **The installed `eco-jvmc` was not the tree's build** (`438dc1a6…` installed; the tree builds
  `00347f9b…`). The two lower all 5,577 corpus inputs to identical jars. Every gate here used the rebuilt
  `00347f9b…`.
- **Peak RSS** varies 10.0–12.1 GB between identical cold runs (eden sizing). The phase-4 to phase-5
  comparison of RSS is within that noise.
- **JIT CPU** (68.8 s median) now nearly equals mutator CPU cold and exceeds it warm (47.0 against
  41.2 s). An AOT cache or CDS archive is a larger relative lever than any remaining mutator item but
  `Array_getHelp`.
- **Plan front matter** is stale (master and sub-plans still `not-started`). This is for the close-out.
- The remaining gap to native is 1.17x cold and 1.07x warm. The largest JVM-only items:
  - the persistent `Array` walk, ≈ 14.6 s inclusive;
  - String compare, ≈ 5.9 s;
  - hashing, ≈ 5.6 s;
  - structural equality, ≈ 5.0 s.

## 10. Decisions needed

1. **Revert or narrow the short String compare fast path** (§9.2). The measurements say revert.
   **Resolved: narrowed, see §11.**
2. **The affix regression** (§9.1): accept it as native's policy, or add a faster mid-size CRC, or skip
   filling a hash for shared slices.
3. **Typed-equality coverage of `P73.Kv_getHelp`** (§9.3): investigate, or accept about 1.8 s.

## 11. Compare fast path narrowed (2026-12-13, after the re-gate)

This answers decision 1 (§10) and §9.2. Raw data is in `/tmp/jvm5/cmpfix/`.

**What changed.** `EStrs.compare` and `compareUnits` keep the first-unit test. After it, a byte-form run
of fewer than `SHORT_BYTES` = 8 units goes through the scalar loop, and a char-form run of fewer than
`SHORT_CHARS` = 4 units does too. Longer runs go through `Arrays.compare`. These are the JDK's own
limits: `ArraysSupport.mismatch` also compares shorter runs one element at a time, but behind two range
checks, and from 8 bytes (4 chars) it reads 8 bytes at once. The old `SHORT_RUN` = 12 sent 8-12-unit keys
through the per-unit loop, which mispredicts when the first difference falls at a varying position.

The raw results are unchanged. All variants give the same digest over 2,000,000 random pairs of every
form (byte, char, mixed, offset slices, Empty, identical objects). `compare` is 214 bytecode bytes and
`compareUnits` 211, both under the 325-byte limit. `Rt.stringCompare` is unchanged.

**Why not a full revert.** These variants were measured:
- (a) plain `Arrays.compare`, as before the fix round;
- (b) a first-unit test, then `Arrays.compare`;
- (c) the re-gate's code;
- (d) this change.

(a) and (b) remove the 8-unit regression, but they lose 9-14% against (c) on `dict-string` and `word-freq`.
Those keys are shorter than 8 units, and there the JDK path costs more than the scalar loop. Only (d)
wins on both kinds of key.

Micro-benchmark: ns per compare, the best of 2×15 repetitions, each case in its own JVM.

| keys | (a) revert | (b) first unit | (c) re-gate | **(d) this** |
|---|---:|---:|---:|---:|
| 8 units, `n%07d`, difference at a varying position | 5.08 | 4.99 | 8.68 | **5.49** |
| 8 units, differ at unit 0 | 3.08 | 2.28 | 2.52 | **2.19** |
| 8 units, differ at the last unit | 5.11 | 5.22 | 6.00 | **5.08** |
| 8 units, equal (distinct objects) | 4.12 | 4.14 | 5.88 | **4.25** |
| decimal keys, 1-6 units | 5.75 | 4.35 | 4.17 | **4.22** |
| words, 2-7 units | 4.35 | 2.47 | 2.59 | **2.61** |
| 20 units, 19 shared | 6.23 | 5.94 | 6.67 | **6.21** |
| 100 units, 99 shared | 7.79 | 7.67 | 8.00 | **8.18** |
| UTF-16, 8 units, varying position | 6.04 | 5.84 | 8.63 | **6.08** |
| UTF-16, 100 units | 10.36 | 11.09 | 10.81 | **11.73** |
| mixed byte/char, 8 units | 11.25 | 10.83 | 11.07 | **10.89** |
| byte slice at a non-zero offset, 8 units | 5.71 | 6.09 | 9.60 | **6.24** |
| Empty against non-empty | 3.31 | 3.23 | 4.86 | **3.38** |

With every case in one JVM (a polluted profile), (d) is the best or within 0.5 ns of the best on every short
case. It is 0.3-0.8 ns behind on the 100-unit cases, 1.5-4% of their time.

A/B on the final `bench.jar`: medians of three alternating runs, each at steady 20:15, with the variant's
`EStrs` put first on the classpath.

| workload | (c) re-gate | (a) | **(d)** |
|---|---:|---:|---:|
| dc-sortby-string | 147 | 120 | **119** |
| dict-string | 111 | 121 | **109** |
| word-freq | 92 | 101 | **93** |
| string-compare-prefix | 170 | 169 | **171** |

**Gates (privately built jar first).**
- `jvm-selftest` programs: **62/62** exit 0. 61 print a summary with 0 failures (680,743 checks in all),
  including `StructuralAgreementTest`, `EStrOracleTest` and `CompareTest`.
- E2E tier `--strings-check`: **1,913 pass, 6 skip, 0 fail**. 1,684 runs checked, 0 string records.
- Stress: **115/115**, 0 string records.
- `check-jvm-shape-access.sh` and `check-jvm-array-access.sh`: **OK**.

The jar was then installed by `cmake --build build --target jvm-runtime`. It is **`2b1449bfe2f552278468b3daf6f8eedf`**
(2,674,379 bytes), identical to the gated private build.

**Bootstrap.** `jvm-bootstrap` reached a fixed point:
- M1 == M2: 14,617,144 bytes, `cf120cb4…`, the same M1 as the re-gate;
- jar1 == jar2 == jar3: `9c107864ce29989d2f2f60c11da1578c`, 33,832,287 bytes;
- the JVM-hosted `make --output=.jar` equals jar1;
- J1a 9:53, J2 1:16.19, J2j 1:18.67.

**Self-compile.** The J2 command, cold, with the new jar1. Both outputs are byte-identical to M2.

| | re-gate | **now** |
|---|---:|---:|
| cold wall | 74.2 s median (73.1–76.6) | **73.84 s** (one run) |
| JFR run wall | 74.0 s | 75.92 s |
| `Rt.stringCompare` inclusive share | 8.44% (first run 7.39%) | **7.72%** (≈ 5.4 s) |
| `EStrs.compare` as leaf | 7.76% (top leaf) | **6.82%** (third, behind `Array_getHelp` 7.45% and `JsArrays.length` 6.98%) |

The wall is within the re-gate's range.

**Benchmarks** (`run.mjs --jvm --jvm-steady 20:15`, `bench.jar` rebuilt with the new runtime jar,
`a38b1057…`): ms, native / JVM default / JVM steady.

| workload | final tree (§5) | **now** |
|---|---|---|
| dc-sortby-string | 91 / 150 / 150 (1.65x steady) | **95 / 133 / 121 (1.27x)** |
| string-compare-prefix | 120 / 195 / 176 | 125 / 174 / 171 |
| dict-string | 122 / 109 / 111 | 124 / 113 / 111 |
| word-freq | 120 / 100 / 90 | 117 / 106 / 92 |

`dc-sortby-string` is back to its earlier steady figure (120 ms). The other three are unchanged within
spread.
