# JVM phase 3: report

Status: complete (2026-12-13). Sub-plan 08 opened it with the shape-lowering measurements (sections
1–8); the close-out (sub-plans 09 and 10) checked them against the raw logs (section 9), added the
bridge identity and size comparison (10), the out-of-scope items with their numbers (11), the
close-out run (12) and the known gaps (13). Plans: `plans/jvm-phase3-00-master.md` and its sub-plans 01–10.
Contract: `design_docs/jvm-backend/shapes.md`. Method and baselines:
`research3/RA-method/` (`run-bench.sh`, `run-compiler-profile.sh`) and `research3/RA-shapes.md`.

All numbers below come from one machine (12 hardware threads), each a single run. "Before" means
sub-plan 06's toolchain: `eco-jvmc` after 06, with the runtime as sub-plan 07 left it
(TRANSITIONAL fields, generic records, constructors, tuples and cells). For the compiler, "before"
is the 06 bootstrap's `eco-compiler.jar`, which bundles that runtime. "After" means sub-plan 08:
typed per-layout classes and the fixed families, with the runtime flipped. "08 + T" adds the typed
list templates of the follow-up ruling: an `eco.list.*` template with a named `callee` is expanded
inline with direct, typed calls, and `eco.runtime.ListBuilder` holds the typed elements (plan 08,
as-built). RA-shapes' baseline (before phase 3's lowering work) is quoted where it exists.

## 1. Pipeline and gates (sub-plans 05, 06, 08)

The lowering is a pipeline of MLIR passes, with each class streamed through a thread pool
(`runtime/src/codegen/jvm/README.md`, "Pipeline"):

```
convert-eco-to-jvm (SSA) → per class: jvm-peephole → jvm-stackify → verify → emit → jar
```

Gates on the final binary and runtime (08 + T):

| Gate | Result |
|---|---|
| jvm-selftest | 43/43 (ShapeClassesTest: 371 checks) |
| check-jvm-shape-access.sh | OK (695 classes) |
| gen_shapes.py --check | OK |
| jvm-dialect-test | 20/20 |
| jvm-lowering-test | 18/18 |
| run-jvm-fixtures.js | 243/243 run rows |
| E2E tier e2e | 1,913 pass, 6 skip |
| E2E tier stress | 115/115 |
| run-jar-output-tests | 9/9 |
| Kernel ABI check | 77/77 |
| Determinism | M1 jar byte-identical on 1, 4 and 12 threads |
| jvm-bootstrap | fixed point: M1 == M2 (14,603,523 bytes), jar1 == jar2 == jar3 (08: 19,456,083 bytes; 08 + T: 20,135,196 bytes) |
| fixtures self-test | 4055/4055 checks |

New dialect fixtures:

- `test/jvm/lowering/shapes.mlir` and `shapes-wide.mlir` run on the JVM.
- `test/jvm/dialect/shapes.mlir` checks the SSA form. It finds no `Rt.box*`/`Rt.unbox*` at typed sites, and checks the generated class members, the registration order and the wide/accessor path.

## 2. Bootstrap stages

| Stage | 06 | 08 | 08 + T |
|---|---|---|---|
| J1a (JS-hosted compiler → M1) | 9:28, 11.9 GB | not rerun (M1 unchanged) | not rerun |
| J2 (jar1 on the JVM compiles the compiler) | 5:24, 11.6 GB | 5:08, 8.0 GB | **5:05, 10.1 GB** |
| J2j (jar1 runs `make --output=.jar`) | 5:28, 12.5 GB | 5:11, 10.4 GB | **5:09, 8.8 GB** |

Peak RSS of these stages moves by about 2 GB between runs of the same jar: it follows the
collector's heap sizing, not the live data.

## 3. The compiler jar

| | 06 | 08 | 08 + T |
|---|---|---|---|
| `eco-compiler.jar` (runtime bundled) | 19,635,201 bytes | 19,456,083 bytes | 20,135,196 bytes |
| Program classes | 152 | 274 (152 + 122 shape classes) | 274 |
| All classes in the jar | 761 | 880 | 881 (+ `ListBuilder`) |
| Bytecode in the program's methods (M1, no runtime) | 7,093,838 bytes | 6,432,125 bytes (−9.3%; shape classes 50,169) | 6,799,190 bytes (+5.7% over 08, −4.2% under 06) |
| Largest method in the compiler | 23,482 bytes (`Mlir_Bytecode_AttrType_encodeEntry`) | 22,920 bytes (the same method) | 22,920 bytes |

Methods of M1 by code size:

| Code size | 06 | 08 | 08 + T |
|---|---:|---:|---:|
| ≥ 64 bytes | 19,377 | 19,016 | 22,645 |
| ≥ 256 bytes | 6,483 | 5,996 | 6,003 |
| ≥ 1,024 bytes | 878 | 635 | 640 |
| ≥ 4,096 bytes | 53 | 42 | 42 |
| ≥ 16,384 bytes | 2 | 3 | 3 |
| ≥ 32,768 bytes | 0 | 0 | 0 |

The method counts are 86,203 for 06 and 86,916 for both 08 columns. The inline template loops add about 60–120 bytes each to the methods that use a template. No method came near 60 KB, so none needed outlining.

Census of the generated classes:

- **Count:** 122 shape classes, of which 76 are records and 46 constructors.
- **Typed slots:** 102 classes have at least one.
- **Record fields:** 435 Int, 451 boxed.
- **Constructor fields:** 61 Int, 4 Float, 4 Char, 101 boxed.
- **Widest:** 33 slots, `R:` + 33 letters.
- **Arity:** 1 slot: 6 classes; 2: 11; 3: 13; 4: 16; 5: 16; 6: 8; 7: 7; 8: 5; 9: 4; 10 or more: 36.

Boxing calls generated in the compiler's code, counted in the `--emit=jvm-mlir` output of M1:

| Call | 06 | 08 | 08 + T |
|---|---:|---:|---:|
| `Rt.boxInt` | 45,318 | 7,702 | 7,681 |
| `Rt.unboxInt` | 34,119 | 5,903 | 5,897 |
| `Rt.custom` | 61,067 | 0 (no wide constructors in the compiler) | 0 |
| `Rt.record` | 3,894 | 0 | 0 |
| `Rt.cons` | 23,415 | 0 | 0 |
| `Rt.tuple2` | 15,020 | 0 | 0 |
| `Rt.tuple3` | 2,561 | 0 | 0 |
| `eco.runtime.ListOps.*` | | 6,957 | 1,025 (sort_with, length, reverse, take, drop, concat, append, and the templates without a callee) |
| Templates expanded inline (`new ListBuilder`) | | 0 | 3,272 |

The remaining boxes feed:

- `Closure.apply*`: 7,203 (the boxed closure ABI, F10).
- Joins and returns of `!eco.value`: 3,873.
- Object arrays (closure slots): 1,029.
- Boxed Bool slots of constructors: 967 (Bool is always boxed, JVM_REP_004).
- Calls to program functions and kernels.

## 4. eco-jvmc on M1 (lowering time and memory)

| | Wall | Peak RSS |
|---|---|---|
| 06 (12 threads) | 3.9–4.0 s | ~410 MB |
| 08 (12 threads) | 3.6–3.7 s | ~404 MB |
| 08 (4 threads) | 3.7 s | 404 MB |
| 08 (1 CPU) | 8.0 s | 573 MB |
| 08 + T (12 threads) | 3.8 s | ~406 MB |

The 08 + T jar is byte-identical on 1, 4 and 12 threads.

The conversion takes 2.8–2.9 s on the main thread. The per-class work, summed over threads, is: peephole+stackify 2.6–2.7 s, verify 0.55 s, emit 1.2 s. The per-class work is hidden behind the conversion.

## 5. The compiler compiling HashTypedTest (RA-method `run-compiler-profile.sh`)

| | RA-shapes baseline | 06 | 08 | 08 + T |
|---|---|---|---|---|
| Wall (the script's timed run) | 8.04 s | 7.37 s | 6.41 s | 6.45 s |
| Wall, three/two plain repeats | | | 6.60, 6.61 s | **6.20, 6.39, 6.44 s** |
| User CPU | 26.4 s | 27.2 s | 23.5 s | 22.8 s |
| Peak RSS (the script's run) | 1.94 GiB | 1.23 GiB | 1.05 GiB | 1.89 GiB |
| Peak RSS (the plain repeats) | | | 1.93–1.94 GiB | 1.94–1.96 GiB |
| Sampled allocation (JFR) | | 5,826 MB | 5,161 MB (−11%) | **4,904 MB (−16% from 06)** |
| Shape objects + Long/Double/ElmChar, share of bytes | ≈ 23.6% | 25.7% (1,497 MB) | 23.5% (1,214 MB) | 35.9% (1,759 MB; JFR sampling noise is about ±20% per class) |
| `Object[]` | | 3,589 MB | 2,501 MB (the generic shapes' backing arrays are gone) | 2,200 MB (closure argument arrays of the templates gone) |
| Boxes (Long, Double, ElmChar) | | 181 MB | 28 MB | 30 MB |

The peak RSS of this compile is the collector's heap sizing under `-Xmx3g`. The same jar measured 1.05 GiB in one run and 1.93 GiB in the next, so RSS cannot rank these builds.

The output is identical before and after (`HashTypedTest.mlir`).

The top allocators by class (JFR samples of the same compile; `prof-*/alloc.txt` under
`/tmp/jvm3/p08/meas/`), 06 → 08 → 08 + T:

| Class | 06 | 08 | 08 + T |
|---|---:|---:|---:|
| `Object[]` | 61.6% (3,589 MB) | 48.5% (2,501 MB) | 44.9% (2,201 MB) |
| `[B` | 5.1% | 13.4% | 6.4% |
| generic shapes (`GenericCustom`, `GenericCons`, `GenericTuple2`, `GenericRecord`, `GenericTuple3`) | 22.6% (1,315 MB) | 0 | 0 |
| `Tuple2OO` | | 2.6% | 5.7% |
| `ConsO` | | 2.0% | 5.7% |
| `CustomO` | | 1.9% | 5.5% |
| `Tuple2JO` | | 0.4% | 4.1% |
| `CustomO3` | | 5.6% | 3.5% |
| `CustomO2` | | 0.4% | 3.4% |
| `ValueHash$Hasher` | 1.0% | 0.6% | 3.1% |
| `CustomO5` | | 1.4% | 3.0% |
| `Closure` | 2.7% | 2.7% | 2.8% |
| `ArrayDeque` | 0.6% | 3.2% | 0.7% |
| `CustomJO` | | 3.2% | 0.8% |
| `ElmProcess$Frame` | | 2.5% | below 0.3% |
| `Long` | 3.1% (181 MB) | 0.6% | 0.6% (30 MB) |

`Object[]` by first non-JDK frame, 08 + T: `Closure.apply` 12.3%, `JsArray.push` 8.3%, `Closure.apply3`
6.0%, `Closure.apply2` 5.6%, `JsArray.setImpl` 2.6%, `Structural.equal` 2.5%, `ListBuilder.addO` 2.1%,
`Closure.apply1` 1.3% (of all sampled bytes). With 2,000 events per profile, a class's share moves by
about ±20% between runs of the same jar, and single classes swing further (`ValueHash$Hasher`,
`ElmProcess$Frame`, `[B`, `ArrayDeque` and the `apply*` split between 08 and 08 + T); an empty cell is a
class the profile does not list; the totals and the disappearance of the generic shapes and of most
`Long`s are not.

Generic records and constructors built while the compiler's 122 classes were registered (`-Deco.shapes.stats=true`, the same compile):

```
eco.shapes.stats: registered=76+46 fallbacks=0 registeredFallbacks=0 {}
```

## 6. Micro-benchmarks (RA-method `run-bench.sh`, the same options)

| Benchmark | RA-shapes baseline | 06 | 08 | 08 + T | Allocated (JFR sample), 06 → 08 → 08 + T |
|---|---|---|---|---|---|
| BenchRecordFold | 6.96 s | 6.71 s, 6.4 GB RSS | 6.34 s, 4.8 GB | **5.71 s**, 4.6 GB | 20.8 → 12.1 → 6.3 GB (now `RecordD2J2` 79%, `ConsO` 17%, `Object[]` 3.6%) |
| BenchListInt | 6.49 s | 6.15 s, 5.5 GB | 7.31 s, 5.6 GB | **1.65 s** (−73% from 06), 0.7 GB | 19.2 → 26.7 → 7.4 GB (now `ConsJ` 46% and the builder's `long[]` 54%; no Long, no `Object[]`) |
| BenchDictInt | 6.50 s | 6.52 s, 1.9 GB | 3.26 s, 1.2 GB | **3.22 s**, 1.2 GB | 11.2 → 6.0 → 6.0 GB (only `CustomOJ2O2` and `CustomJ`) |

All three meet the follow-up's acceptance: BenchListInt is under 06's 6.15 s, and the other two are no worse than their 08 figures.

The native JIT reference is unchanged: 0.23 s, 0.18 s and 3.9 s.

**BenchListInt at 08 regressed.** The cause: `ListOps.map/filter/foldl` hand each head to the closure boxed, so `ConsJ.head()` allocated a new `Long` per element per pass (24% of the bytes).

**08 + T fixes it.** It expands each template that names its callee inline, as the native lowering does. The head is read at its kind, the callee is called with `invokestatic` (no closure, no argument array), and typed results are collected in a `ListBuilder`. No `ConsJ.head`/`Long` frame remains among the allocation sites of the three benchmarks or the compiler compile.

The one remaining avoidable cost in BenchListInt is the builder's `long[]` growth: doubling copies account for 54% of its bytes. Pre-sizing would need the input length, which is a second walk.

The kernel-side walkers that hand primitive heads to closures (`ListOps` without a callee, `String.foldl` and the like) keep the closure ABI (F10). No runtime hot loop calls `head()` and then immediately unboxes, so the follow-up's item (b) changed nothing.

## 7. Start-up (hello world, `java -jar`, bundled runtime, median of 10 after one warm-up)

| | 06 | 08 | 08 + T |
|---|---|---|---|
| `HelloTest` wall | 0.030 s | 0.030 s | 0.030 s |
| Peak RSS | 45.5 MB | 45.5 MB | 45.5 MB |

Registering the classes costs nothing measurable: HelloTest registers 0 classes, and the compiler registers 122 in `<clinit>`.

## 8. Strictness and the factory over the E2E tier (acceptance item 3)

`run-jvm-e2e.js --tier e2e --java-opt -Deco.shapes.stats=true` passed 1,913, with 6 skipped, the same as without the flag.

- **Stats lines:** 1,682 programs printed one; the others never initialised `Shapes`.
- **Fallbacks for registered layouts:** `registeredFallbacks=0` in every program. No generic record or constructor was built for a layout that a program registered.
- **Registered classes per program:** at most 27, median 1.
- **Generic objects for unregistered layouts:** 8,930,832, over 20 keys. Almost all are `C:OO` (4.49M) and `C:OOO` (4.37M), which are kernel-internal values (decoders, Cmd/Sub bags, Json values; shapes-f7 "OK-internal"). The next is `R:JJOO` (70K: Regex `Match` records the programs print but never project). These are correct by design (F9): no typed site exists for them.

No `ClassCastException` occurred in any gate, and no value needed two layouts.

`test/scripts/jvm-check-projection-layouts.sh build/test-jvm/corpus/jvm` covered 1,859 inputs and 121,214 projections (record 28,272, custom 65,719, tuple2 19,271, tuple3 7,952). None lacks a `layout`, so compiler output never takes the accessor path that projections without a layout use.

Generated-class census of the largest E2E programs:

| Program | Classes | Records | Constructors | Fields | `Rt.boxInt` / `unboxInt` left |
|---|---:|---:|---:|---|---|
| HashTypedTest | 17 | 11 | 6 | J 10, D 3, C 1, O 29 | 66 / 107 |
| SeqDictReprKeysTest | 14 | 6 | 8 | J 14, D 2, O 25 | 159 / 100 |
| HttpServerWebSocketTest | 25 | 16 | 9 | J 23, D 1, O 80 | 99 / 62 |
| CompilerIssue2281LongLineListTest | 0 | | | | 2 / 1 |

## 9. The numbers above, checked against the raw logs (close-out, 2026-12-13)

The close-out traced each headline number of sections 1–8 to the run that produced it (logs under
`/tmp/jvm3/p08/`, `/tmp/jvm3/p06/`, `/tmp/jvm3/p05/`, `/tmp/jvm3/p03/`, scratch of this machine, not kept in
the repository).

| Claim | Log | Result |
|---|---|---|
| jvm-selftest 43/43 | `p08/st3.txt` (43 `jvm-selftest:` runs, each `0 failures`) | holds |
| jvm-dialect-test 20/20, jvm-lowering-test 18/18 | `p08/d3.txt`, `p08/l3.txt` | holds |
| fixtures 243/243, self-test 4055/4055 | `p08/fx3.txt`, `p08/selft.txt` | holds |
| E2E 1,913 pass / 6 skip, stress 115/115, jar-output 9/9 | `p08/e2e3.txt`, `p08/stress3.buckets.txt`, `p08/jo3.txt` | holds |
| projections: 1,859 inputs, 121,214 with `layout` | `p08/projlayouts.txt` | holds |
| jvm-bootstrap 08 + T: J2 5:05 / 10.1 GB, J2j 5:09 / 8.8 GB, M1 == M2 (14,603,523), jars 20,135,196 | `p08/bootstrap2.txt` (10,121 and 8,794 MiB) | holds |
| jvm-bootstrap 06: J1a 9:28, J2 5:24, J2j 5:28, jar 19,635,201 | `p06/bootstrap.txt` | holds |
| M1 lowering 3.8 s, 406 MB, 274 classes, 86,916 methods, largest 22,920 bytes | `p08/m1t-1.txt` | holds |
| benchmarks 06 → 08 → 08 + T | `meas/bench-before.out`, `bench-after.out`, `bench-final.out` | holds; the final run's JIT column reads 0.24, 0.20, 3.94 s (the table quotes the earlier runs' 0.23, 0.18, 3.9 s) |
| benchmark allocation 6.3 / 7.4 / 6.0 GB, `long[]` 54% | `meas/bench-final/results/*.alloc.txt` | holds |
| compiler profile 5,826 → 5,161 → 4,904 MB; shapes + boxes 1,497 / 1,214 / 1,759 MB | `meas/prof-{before,after,final}/alloc.txt` (sums of the generic or generated shape classes and `Long`) | holds |
| "top allocators after the change" (`Object[]` 48.5%, `[B` 13.4%, `CustomO3` 5.6% …) | `meas/prof-after/alloc.txt` | **was 08's profile, not 08 + T's**: section 5's table now shows all three |
| 122 classes registered (76 + 46), 0 fallbacks | `meas/stats-compiler.out` | holds |
| hello start-up 0.03 s, 45.5 MB | `meas/hello-*.times` | holds |
| kernel ABI 77/77, `check-jvm-shape-access.sh` OK (695 classes), `gen_shapes.py --check` OK for 08 + T | none kept (06's ABI run is `p06/abi.txt`) | not traceable; re-run in section 12 |
| E2E factory census (1,682 programs, 8,930,832 generic objects over 20 keys) | `p08/stats-e2e.txt` | not re-derived |

## 10. The bridge's byte identity and the conversion's size (sub-plans 04–06)

**Byte identity (sub-plan 04, acceptance item 2).** `test/scripts/jvm-bridge-identity.sh` (deleted with
the bridge in 06) lowered every input twice, through the bridge (the old lowering recording stack-form
ops, then the emitter) and through `--direct` (the old lowering writing class files itself), and
compared the jars with `cmp`:

| Inputs | Identical | Rejected by both | Different |
|---|---:|---:|---:|
| 2,390: 1,859 corpus programs (E2E and stress), 530 `.mlir` fixtures, M1 | 2,096 | 294 | 0 |

The same counts held with the bridge's ops printed and reparsed in between (`--via-mlir`) and against
the pre-bridge binary (`p03/id-ref.txt`, `p03/id-via.txt`); M2 was identical too. The 294 rejections are
173 `test/codegen` and 116 `test/span-codegen` fixtures that are native by construction (fixtures
manifest: llvm-dialect, native-repr, span …), the two error fixtures of `test/jvm/lowering`, the two MAX
graphs and one program, `CompilerIssue2281LongLineListTest` (a method of 198,020 bytes, section 13).

**The conversion against the bridge (sub-plans 05, 06; F4's gate).** The conversion cannot be
byte-identical; its gate was every functional gate, equal symbol maps and member lists, code within 102%
and no method over 60 KB (`test/scripts/jvm-compare-pipelines.sh`, `p05/cmpall.txt`, `p06/f-cmp.txt`):

| | 05 (conversion) | 06 (+ jvm-peephole, final pipeline) |
|---|---|---|
| Inputs built by both, symbol maps and member lists equal | 2,096 of 2,390 (294 rejected by both, 0 different) | 2,096 (the same) |
| Total code, against the bridge's 20,065,706 bytes | 18,013,657 (89.77%) | 17,985,154 (89.63%) |
| The compiler (M1) | 7,105,242 against 7,863,570 bytes (90.4%) | 7,093,838 bytes (section 3) |
| Largest method | 52,455 bytes (`WideClosureArity2047Test_step7`) | 52,455 bytes |
| Methods growing by more than 10% (and 8 bytes) | 25 | 25 (closure entries of 49–100 bytes growing by 9–14 bytes) |

Shapes (08) then changed the code itself; section 3 has the compiler's sizes after it.

**Lowering time and memory on M1, across the phase** (12 threads unless noted; phase 2's
direct lowering took about 4 s for the whole `eco-jvmc` run):

| Step | Wall | Peak RSS |
|---|---|---|
| 04 direct lowering (`--direct`) | 1.56 s (lowering only) | |
| 04 bridge | 4.9–5.2 s (record ~2.9, verify 0.77, emit 1.19) | 381 MB |
| 05 conversion, whole SSA module kept | 6.7 s (conversion 2.9 + stackify 1.0) | 1.16 GB |
| 06 streamed per class | 3.9–4.0 s | 410 MB |
| 08 + T (final) | 3.8 s; 8.0 s on one CPU | 406 MB; 573 MB on one CPU |

## 11. Out of scope, with numbers

What phase 3 deliberately left, measured on the final toolchain (08 + T; compiler profile
`meas/prof-final/alloc.txt`, the compiler's `--emit=jvm-mlir` output `p08/m1t.mlir`):

| Item | Where it stands | Numbers |
|---|---|---|
| **Closure calling convention** (F10) | Every closure call is `Closure.apply*` with boxed arguments in an `Object[]`; closure slots are an `Object[]` (JVM_CLOSURE_001) | The argument and slot arrays of closure application are **25.2%** of the compiler's sampled allocation (1,235 of 4,904 MB: `Closure.apply` 12.3%, `apply3` 6.0%, `apply2` 5.6%, `apply1` 1.3%), against 27.5% at the start of the phase (RA-shapes) and about 37% at 08 (27.1 + 6.9 + 3.0 + 0.6). M1 has 42,236 `Closure.apply*` call sites (apply1 14,784, apply2 25,369, apply3 1,661, apply4 254, apply 168); 7,203 of its remaining `Rt.boxInt` calls feed them. The largest single allocation item; it needs a phase of its own |
| **JsArray as `Object[]`** (JVM_REP_005) | Unchanged: elements boxed, every update copies | `JsArray.push` 8.3% and `JsArray.setImpl` 2.6% of the compiler's sampled bytes (10.9%) |
| **Bool boxed** (JVM_REP_003, JVM_REP_004) | A Bool slot is `O`, holding `Boolean.TRUE/FALSE`, as natively a Bool field is boxed | 5,116 `Rt.boxBool` calls in M1 (section 3 counts 967 boxes filling Bool slots of constructors); they allocate nothing (two constants) |
| **Layouts wider than 125 slots** (JVM_SHAPE_003) | `GenericRecord`/`GenericCustom` with boxed slots, read through the base accessors | None in the compiler (widest 33 slots). Four E2E programs (RA-shapes census): `WideRecord1100Test`, `WideRecord600Test`, `WideRecordDecoder300Test`, `WideCtor1100Test` |
| **`sort_with` and closure-valued list callbacks** (JVM_LIST_001) | One `ListOps` call that applies the closure, boxed heads | M1: 11 `ListOps.sortWith` and 155 templates without a direct callee (`foldl` 70, `foldr` 37, `map` 20, `any` 20, `indexedMap` 3, `all` 3, `filter` 2), against 3,272 expanded inline; `ListBuilder.addO` is 2.1% of the compiler's bytes |
| **`Rt.getTag` not specialised** (plan 08) | `eco.get_tag` stays a static call that tests the class (a `!eco.value` may be a `NullCons`, Bool or `Empty`) | 32,277 call sites in M1; it allocates nothing and does not show in the profile |
| **The list builder's array doubling** | `ListBuilder` grows its typed array by doubling | 54% of BenchListInt's sampled bytes (3,966 MB of `long[]`); pre-sizing needs the input's length, a second walk |

## 12. The close-out run (2026-12-13, final tree)

Every gate once, on the final sources, after the native `full` (which cleaned and rebuilt the build tree, so
every JVM tool, the runtime jar, the E2E corpus and M1 were rebuilt from scratch). Logs:
`/tmp/jvm3/closeout/<name>.txt`.

| Gate | Result |
|---|---|
| `elm-tests` | passed: 918 (eco/system) + 22,566 (compiler) tests, 0 failed |
| native `full` (`ECO_HOME` unset) | passed first time (no stale `typed-artifacts.dat`, no cache file renamed): the test binary 3,448/3,448, among them the 394 `test/codegen` fixtures (the eight `project_layout_*` included) and the 119 `test/span-codegen` fixtures, all OK; JS-target E2E 351 passed, 16 skipped; JS kernel overrides 33/33; compiler IO 15/15; the Node addon, eco-boot-native and MAX smoke checks passed |
| `jvm-selftest` | 43/43 programs (4,757 checks; `ShapeClassesTest` 371) |
| `jvm-classfile-test` | 81/81 |
| `jvm-dialect-test` | 20/20 |
| `jvm-lowering-test` | 18/18 |
| `check-jvm-shape-access.sh` | OK (695 classes) |
| `gen_shapes.py --check`, `gen_case_tables.py --check` | OK, OK |
| E2E tier `e2e` | 1,913 passed, 0 failed, 6 skipped (corpus recompiled: 1,913 compiles); kernel census 373 declarations, 0 unresolved |
| E2E tier `stress` | 115/115; kernel census 179, 0 unresolved |
| `jvm-check-projection-layouts.sh` | 1,859 inputs, 121,214 projections (record 28,272, custom 65,719, tuple2 19,271, tuple3 7,952), none without `layout` |
| `run-jvm-fixtures.js` | 243/243 run rows (199 A, 44 B) |
| `run-jvm-fixtures.js --self-test` | 4055/4055 checks (553 rows, 553 files) |
| `run-jar-output-tests` | 9/9 |
| Kernel ABI | G1 77/77, G2 83/83, compiler census 134/134 |
| Determinism | M1 lowered on 1, 4 and 12 CPUs (`taskset`): three byte-identical jars of 17,972,401 bytes, byte-identical to sub-plan 08 + T's M1 jar (`p08/m1t.jar`), so sections 1–8 measured exactly the final code generator. 3.8 s / 406 MB on 12 CPUs, 11.1 s / 616 MB on one (while J2 ran) |
| Largest method | over every program in the corpus: 52,455 bytes (`WideClosureArity2047Test_step7`); only `CompilerIssue2281LongLineListTest` is rejected (220,020 bytes; section 13) |
| `jvm-bootstrap` (under `flock /tmp/jvm2/heavy.lock`) | fixed point: M1 == M2 (14,603,523 bytes), jar1 == jar2 == jar3 (20,135,196 bytes, the same size as 08 + T's); 25:35 in all. J1a 14:14 / 11,847 MiB (cold: `full` had cleaned the tree, and a corpus sweep of `eco-jvmc` ran beside its first minutes), J2 5:32 / 11,530 MiB, J2j 5:37 / 10,503 MiB, against phase 2's J2 5:20 / 12.1 GiB and 08 + T's 5:05 / 10.1 GB (section 2) |

No test failed, so the runner's cached compile-fail wrinkle (section 13) did not come up.

## 13. Known gaps

Open from phase 2 (re-checked at the close-out; none was closed):

- **The jar driver is unverified on a full-bootstrap `eco`.** `run-eco-jar-output-tests` (the native host
  linked like `eco-quick` from the stage-1 MLIR) passed in phase 2; a full-bootstrap `eco` has not been
  checked.
- **No install or CPack rule for the runtime jar.** Nothing installs `eco-runtime.jar` at
  `lib/eco-runtime/jvm/` in a bundle, so an installed `eco make --output=x.jar` finds no runtime unless
  `ECO_JVM_RUNTIME_JAR` points at one.
- **`ECO_FULL_JVM` is off** (`build/CMakeCache.txt`): `full` does not run `run-jar-output-tests` or
  `jvm-e2e-full`, and no JVM gate is part of `check`, `full` or CI.
- **PortJson payload kinds.** `PortJson.fromJson` refuses Dict, Set, Array and Dynamic, `toJson` writes `null`
  for Bytes and Dynamic, and flags of type Array, `Json.Value`, Bytes and Dynamic are refused.
- **The runner's cached compile failure.** `run-jvm-e2e.js` still treats a `compile-fail` `.status` as fresh
  (`staleness()`), so a compile that failed for a cause outside its key stays failed until its `.status` is
  deleted (phase-2 report, "Known gaps").
- **The pre-existing MONO_001 compiler crash.** `design_docs/jvm-backend/repro/Ev3-minimal.elm`
  (`Browser.Events.onVisibilityChange` in a worker's subscriptions) still crashes the compiler under the
  default configuration with `Expr.getRecordFields: MONO_001 record expression whose type is not an MRecord`
  (re-run at the close-out with the rebuilt `guida.js`). Not a JVM bug.

From phase 3:

- **The closure calling convention.** Every closure call is `Closure.apply*` with an `Object[]` of boxed
  arguments: 25.2% of the compiler's sampled allocation, the largest item (section 11). It needs a phase of its
  own (arity-specific entries, typed captures).
- **JsArray is `Object[]`** with boxed elements, copied on every update: 10.9% of the compiler's allocation.
- **Wide layouts are generic.** Records and constructors over 125 slots are `GenericRecord`/`GenericCustom`
  with boxed slots (four E2E programs; none in the compiler).
- **`sort_with` and closure-valued list callbacks** stay on `ListOps` with boxed heads (11 and 155 sites in
  M1); **`Rt.getTag` is not specialised** (32,277 call sites; it allocates nothing).
- **`CompilerIssue2281LongLineListTest` exceeds the JVM's method limit.** Its `list` function, a
  22,000-element list literal on one line, needs 220,020 bytes of code (198,020 under the direct lowering;
  each cell is now `new ConsJ; dup; …; invokespecial`, one byte more than the old `Rt.cons` call), and
  `eco-jvmc` rejects it: "code is 220020 bytes; the JVM limit is 65535 (split the method)". It is in suite
  `test/elm-bug-fixes`, tier `out` in `test/jvm/manifest.tsv` ("registered in no native runner"), so neither
  E2E tier runs it, natively or on the JVM; only `run-jvm-e2e.js --tier out` would, and it would fail at
  lowering. It was one of the 294 inputs "rejected by both" in the bridge's identity gate. Methods are not
  split (JVM_CGEN_005); splitting large list literals is the fix if a real program needs it.
- **The list builder's array doubling.** `ListBuilder` doubles its typed array: 54% of BenchListInt's sampled
  bytes. Pre-sizing needs the input's length (a second walk) or a chunked builder.
- **Stale comment in a test fixture.** `test/jvm/dialect/lowering-patterns.mlir`'s header still names the
  deleted `JvmLowering.cpp` and `JvmFunction.cpp` as the source of its patterns; left unedited (a fixture).
