# JVM phase 4 report: typed closures and no primitive boxes

The measurements of phase 4 (`plans/jvm-phase4-00-master.md`). Section 1 is the baseline the phase
is judged against (acceptance items 2–4, G14); later sub-plans add their sections and the after
numbers (sub-plan 09 the final comparison).

## 1. Baseline: the box census before phase 4 (sub-plan 01, 2026-12-13)

Tree: the phase-3 close-out (runtime jar of 2026-12-12 22:34, `eco-jvmc` of 22:34, the corpus
compiled under `test/jvm/eco-jvm-profile.json`), JDK 27.0.1.1. Tools (`plans/jvm-phase4-01-box-census.md`):

| What | Tool |
|---|---|
| run-time census | the agent `build/jvm/eco-box-census.jar` (target `jvm-box-census`; `jvm/tools/boxcensus/README.md`) |
| E2E and stress tiers | `node test/scripts/run-jvm-e2e.js --tier e2e --box-census` (and `--tier stress`) → `build/test-jvm/box-census{,-stress}.tsv`, `.causes.tsv`, `.sites.tsv` |
| `-- BOXES:` tests | every run of the runner: summary "BOXES tests", `<report>.boxes.tsv`; `--enforce-boxes` fails them |
| compiler and micro-benchmarks | `test/scripts/jvm-box-census-programs.sh compiler\|bench` |
| static, generated code | `python3 test/scripts/jvm-box-census-static.py [--m1-eco M1.ecoc.mlir]` → `build/test-jvm/box-census-static.{tsv,patterns.tsv,summary.txt}` |
| static, runtime and kernels | `test/scripts/check-jvm-kernel-boxing.sh` → `build/test-jvm/kernel-boxing.tsv` |
| the allow-list | `design_docs/jvm-backend/box-allowlist.md` |

A box is a box operation (`Long.valueOf`, `Double.valueOf`, `ElmChar.of`, `Rt.box*`, cache hits
included), the analogue of native's count; "allocating" excludes `Long`'s and `ElmChar`'s caches,
16 bytes each. Causes: `jvm/tools/boxcensus/README.md` (run time), the static script's header.

### 1.1 Static census of generated code

`jvm-box-census-static.py` over the SSA-form `jvm` dialect of every `ok` program of the corpus
(1,859) and of M1 (`build/compiler/build-jvm/bin/eco-compiler-jvm.mlir`, the last jvm-bootstrap's),
with M1's eco text (`ecoc --emit=mlir`, 97 MB) to split its applications: 42,208 of 42,236 apply
sites matched (RB: 53%).

| Code | Cause | M1 box | M1 unbox | corpus box | corpus unbox |
|---|---|---:|---:|---:|---:|
| A1/A2 | closure application (argument / result) | 6,936 | 374 | 15,959 | 1,236 |
| E1/E2 | closure entry stub (result / argument) | 563 | 5,668 | 2,528 | 12,188 |
| P1/T2 | capture (creation / template read) | 940 | 74 | 2,256 | 536 |
| K1/K2 | kernel `Object` parameter / result | 106 | 28 | 384 | 344 |
| L1/L2 | closure-path list template | 3 | 3 | 14 | 14 |
| D1 | `Rt.dbg` (Debug.log of a primitive) | 0 | | 1,385 | |
| W1/W2 | wide layouts and functions | 0 | 0 | 4,560 | 2,249 |
| S1/S2 | generated shape `get(i)` / `create(Object[])` (per slot) | 504 | 500 | 5,370 | 5,249 |
| R/J/C/F/G | returns, joins, direct calls, fields, globals | **0** | **0** | **0** | **2** (F2) |
| | **total** | **9,052** | **6,647** | **32,456** | **21,818** |

M1's applications by `_call_kind`: `segmentation_unknown` 4,452, `singleton_fast` 2,147,
`direct_known_segmentation` 296, `no_call_kind` 33, `generic_apply` 8; the corpus's:
`singleton_fast` 11,678, `segmentation_unknown` 3,221, `direct_known_segmentation` 764,
`no_call_kind` 288, `generic_apply` 8. Kernel arguments: `String.foldl` 136, `FNV.hash` 128 (M1 82),
`JsArray.foldl` 91 (M1 24), `JsArray.foldr` 25, `String.foldr` 4.

Against RB (RB-boxing.md §2.2): M1 identical (9,052 / 6,647: the same M1); corpus 32,456 / 21,818
against 32,267 / 21,615, 1,859 programs against 1,850 (nine tests added since). The static gate
passes with the allow-list's static block, which today lists every present cause with the sub-plan
that removes it.

Runtime and kernels (`check-jvm-kernel-boxing.sh`, the phase-3 runtime jar): **565 box sites**, 0
on the runtime allow-list: 171 `S1` (accessors of the runtime shape families), 177 `KI`
(Java-internal tables, queues, formatting), 216 `KJ` kernel sites (largest: `io.ws.WsTables` 12,
`elm.JsArray` 11, `elm.Parser` 11, `elm.Bytes`, `elm.Json`, `elm.String` 10 each,
`elm.bytes.Reads` 9), 1 `RJ`.

### 1.2 Run-time census

**E2E tier** (`--tier e2e --box-census`, 1,913 pass, 6 skip; the 1,684 programs that run, the
229 COMPILE-ERROR tests aside): **155,632,559 boxes** (Int 114.1 M, Float 0.10 M, Char 41.4 M),
114.7 M allocating (1.84 GB). **237 programs make no box**; median 6, 90th percentile 258, max
48.0 M (`eco-mlir/BytesLoopFusionGcStressTest`).

| Cause | Boxes | Share | Programs | Top sites |
|---|---:|---:|---:|---|
| `A1 apply-arg` | 35,934,074 | 23.1% | 518 | `BytesLoopFusionGcStressTest_lambda_30$cap` 16.0 M, `Bytes_Decode_loopHelp` 8.0 M |
| `KJ elm.String` | 33,336,233 | 21.4% | 377 | `String.foldr:556` 18.0 M, `String.foldl:542` 12.1 M (Chars to the callback) |
| `KJ elm.bytes.Reads` | 17,764,090 | 11.4% | 190 | `Reads.result:65` 17.8 M (`Shapes.tuple2(long, long)`) |
| `E1 entry-result` | 17,699,115 | 11.4% | 394 | `CharCaseFullRangeTest_lambda_18~entry` 9.3 M |
| `P1 pap-capture` | 15,594,231 | 10.0% | 255 | `BytesLoopFusionGcStressTest_lambda_4` 8.0 M, `CharCaseFullRangeTest_mixCodePoint` 5.6 M |
| `KJ elm.json.JsonValue` | 10,020,340 | 6.4% | 57 | `JsonValue.makeInt:175` 10.0 M |
| `K1 kernel-arg` | 10,259,012 | 6.6% | 23 + 17 + … | `String.foldl` accumulator 7.1 M, `FNV.hash` 3.2 M, `JsArray.foldl/foldr` 10 K |
| `S1 shape-get` | 6,904,111 | 4.4% | 622 | `CustomJ.get` (Json numbers), `ConsJ.head`, `Tuple2JO.get` |
| `KJ elm.json.Decoders` | 4,699,220 | 3.0% | 42 | `runDecoder` |
| `KI …` (Java-internal) | 1,887,334 | 1.2% | 289 | `io.stream.StreamTable` 1.78 M (`find`, `schedule`) |
| other `KJ` (Parser 0.78 M, JsArray 0.35 M, Regex 0.24 M, Json 0.12 M, …) | 1,525,139 | 1.0% | | |
| `W1` wide, `RJ ListOps`, `D1 dbg`, `L1` | 9,660 | 0.0% | | `D1` 1,548 in 697 programs |

By owner: closure application (A1, E1, P1) **44.5%**; kernels holding a primitive (KJ) **43.3%**;
kernel arguments the profile's disabled templates leave boxed (K1) 6.6%; generic shape access 4.4%;
Java-internal 1.2%.

**Stress tier** (`--tier stress --box-census`, the runner's default flags `{"maxSize":50,
"numLoops":10,"seed":1}`, 115 pass): **238,232,645 boxes**, 236.3 M allocating (3.78 GB); no
program boxes nothing; median 331, 90th percentile 16,986. Two programs make 236.5 M of them
(`EcoSystemWebSocket` 118.4 M, `EcoSystemSocket` 118.1 M: Bytes decoding of socket data). By
cause: `A1` 100.8 M (42.3%), `P1` 67.2 M (28.2%), `KJ elm.bytes.Reads` 67.1 M (28.2%), `KI
io.stream.StreamTable` 1.49 M, `S1` 0.57 M, `KJ elm.String` 0.47 M.

**The JVM-hosted compiler** compiling `eco-system/HashTypedTest`
(`jvm-box-census-programs.sh compiler`; `eco-compiler.jar` of the last jvm-bootstrap): **15,339,116
boxes** (Int 15.12 M, Float 0.11 M, Char 0.11 M), 6.82 M allocating (109 MB); output identical with
and without the agent; wall time 10.0 s plain (first, cold caches), 8.4 s under the agent.

| Cause | Boxes | Share | Top sites |
|---|---:|---:|---|
| `A1 apply-arg` | 8,105,066 | 52.8% | `Compiler.IR.Mono.normRankList` 1.80 M, `Dict.foldl` 0.55 M, the cache reader's Bytes-decoder lambdas (`Terminal_Main_lambda_48073$cap` 0.86 M …) |
| `E1 entry-result` | 3,023,476 | 19.7% | `_tail_mono_inline_52433~entry` 1.80 M, `lambda_26423~entry` 0.55 M, `InlineSimplify.countUsages~entry` 0.24 M |
| `KJ elm.bytes.Reads` | 2,485,253 | 16.2% | `Reads.result:65` 2.19 M |
| `P1 pap-capture` | 858,187 | 5.6% | `Utils.Bytes.Decode.uintVMore` 0.25 M, `lambda_20773` 0.21 M |
| `KJ elm.JsArray` | 485,740 | 3.2% | `JsArray.initializeImpl:80` 0.40 M |
| `KJ elm.String` | 272,445 | 1.8% | `String.indexes:339` 0.17 M |
| `K1 kernel-arg[FNV.hash]` | 84,145 | 0.5% | |
| rest (`KJ eco.FileSystem` 18.6 K, `S1` 4.8 K, `KI` 761, `KJ elm.Scheduler` 378, …) | 24,804 | 0.2% | |

**Micro-benchmarks** (`jvm-box-census-programs.sh bench`, research3's `RA-method/bench`):

| Benchmark | Boxes | Allocating | Causes |
|---|---:|---:|---|
| BenchRecordFold | 62 | 2 | 60 `A1` (`BenchRecordFold_loop`), 2 `S1` `Tuple2JJ.get` |
| BenchListInt | 121 | 1 | 120 `P1` (`BenchListInt_oneRound`), 1 `D1` |
| BenchDictInt | 1 | 1 | 1 `D1` |

### 1.3 The `-- BOXES:` tests

33 tests carry `-- BOXES: 0` (none carries `-- XFAIL-BOXES:`). Run under the agent, **2 would pass
if enforced** (`eco-elm/BoxesDirectiveZeroTest`, `eco-elm-bytes/AllocGroupNoInlineSpanCastTest`);
31 make 2 to 40,017 boxes (`<report>.boxes.tsv`; the runner prints the table on every run):

| Boxes | Tests (top cause) |
|---|---|
| 2–13 | ErasedWrapperTaskTest 2, TaskSucceedAsArgTest 2 (`Scheduler.succeed_Int`, `D1`); PortLeafRawFloatCharTest 3, CrashPrimitiveBranchTest 4, IfPrimitiveJoinTest 4 (`A1`/`E1`), EraseWrapperModelTest 5, MVarNewPutTakeRoundtripTest 5, BoxesDirectiveSortByTest 6 (`E1`, `ConsJ.head`), MsgCharCmdMapTest 7, MsgErasedWrapperTaskTest 9, PortLeafRawIntTest 9, DebugRawPrimitiveTest 9, ProgramIntMsgTest 11, MsgIntSubMapTest 11, WorkerIntModelTest 11, MsgIntPortSubTest 13 (`Tuple2JO.get`, `Scheduler.succeed_X`, `D1`) |
| 17–109 | KernelValueCanonicalTest 17, SystemEmptyLoopIntMsgTest 20, TaskOnErrorCascadeTest 20, KernelCallOverAppliedTest 24, MsgFloatTimeSubMapTest 29, DomLayoutTest 33, DynamicRawPrimitiveTest 39, MVarIntRoundTripTest 42, LazyThunkTest 58, SortByPrimitiveKeysTest 74, HashedRawPrimitiveTest 99, HtmlLazyTest 109 (`KI StreamTable`, `Dynamic.make`, `MVar` ids, `ConsJ.head`, `String.foldr`) |
| 822–40,017 | DomGoldenTest 822 (`String.any/map`), StreamIntNoBoxTest 19,282 (`KI StreamTable.find`), JsonEncodeIntListNoBoxTest 40,017 (`Json.addEntry_Int`, `JsonValue.makeInt`, `CustomJ.get`) |

### 1.4 Against RB's baseline

| Measure | RB (2026-12-12/13) | Now | Why they differ |
|---|---:|---:|---|
| compiler run | 15,340,106 | 15,339,116 | the same compiler and tree; 0.006%: timing-dependent work (file-system and process kernels) |
| E2E programs | 436,425,925 over 1,804 | 155.6 M over 1,684 (tier e2e) + 238.2 M over 115 (stress) | different sets: RB ran 17 suites incl. `elm-bugs` (tier out) and the stress tests at `maxSize 100, numLoops 100`, without `elm-http`/`elm-html`/`elm-time` and without port hosts. On the **1,640 programs both ran** (stress excluded): RB 152,491,654, now 155,498,189; **1,538 identical**; +3.0 M from three `eco-divergence` port tests (`PortDirectBuildTest` 0 → 1.20 M, `PortBytesEchoSizesTest` 7 → 1.05 M, `PortBytesEmitTest` 11,714 → 0.76 M) that RB ran with no port host, so they stopped before their work; the other 99 differ by a few hundred at most (sockets, HTTP streaming, timers) |
| micro-benchmarks | 62, 121, 1 | 62, 121, 1 | identical |
| BOXES tests passing | 2 of 31 run | 2 of 33 | RB did not run the two `elm-html` tests; with port hosts and flags, MsgIntPortSubTest (2 → 13), MsgIntSubMapTest (2 → 11), PortLeafRawIntTest (1 → 9), PortLeafRawFloatCharTest (2 → 3) and WorkerIntModelTest (no flags: exit 134 → 11) now run to the end; all other counts are equal |
| static | M1 9,052 / 6,647, corpus 32,267 / 21,615 | M1 9,052 / 6,647, corpus 32,456 / 21,818 | nine more corpus programs |

Classification differences from RB's agent: a runtime family's `get`/`head` is `S1` (RB: `RJ`);
a kernel box going into a `java.util` map, set, deque or queue, or into formatting, is `KI`
(RB counted id tables by file); causes of Java code are by class (`KJ elm.bytes.Reads`), the
method and line are in the site.

### 1.5 The per-area "done" measures for sub-plans 02–08

Each sub-plan proves its area by the census, with the same commands, against the numbers above:

| Sub-plan | Measure: goes to zero (or the named residue) |
|---|---|
| 02/03 closures | run time `A1`, `E1`, `P1` (E2E 69.2 M, compiler 12.0 M, BenchRecordFold 60, BenchListInt 120) and `RC`; static `A1/A2`, `E1/E2`, `P1/T2` in M1 and the corpus; delete their lines from the static allow-list block |
| 04 kernel callbacks | `KJ elm.String` (33.3 M), `RJ ListOps`, `L1/L2`, and the `E1`/`A1` of kernel callbacks (CharCaseFullRangeTest, DomGoldenTest) |
| 05 kernel shapes | `KJ elm.bytes.Reads` (17.8 M E2E, 67.1 M stress, 2.49 M compiler), `KJ elm.json.*` (14.8 M), `S1` (6.9 M), `KI` (1.9 M), `D1` (1,548; static 1,385), other `KJ` (Parser, Regex, Bytes, FileSystem, System, io tables) |
| 06 JsArray | `KJ elm.JsArray` (0.35 M E2E, 0.49 M compiler) |
| 07 kernel twins | static `K1/K2` (corpus 384/344, M1 106/28); run time `K1` (10.3 M) |
| 08 state holders | `KJ elm.Scheduler`, `eco.MVar`, `elm.Platform`, `eco.Dynamic`, `eco.FNV`, `elm.time.TimeManager` (~3 K E2E) |
| 09 gates | the `-- BOXES:` tests pass with `--enforce-boxes` (then the default); `--box-forbid` over the E2E and stress tiers passes with the runtime allow-list; acceptance item 3's ≥ 95% on each of compiler, benchmarks and E2E |

## 2. Kernel-built values (sub-plan 05, 2026-12-13)

What changed (`plans/jvm-phase4-05-kernel-shapes.md`; contract in `shapes.md`, phase 4 amendment):

- **Fixed small families (G9).** `gen_shapes.py` now also generates `eco.runtime.shape.Record<RLE>` /
  `Custom<RLE>` for every record and constructor layout of 1 to 3 slots (84 + 84), with exactly the
  generated-class contract (javap of `eco.runtime.shape.CustomJO` is member-for-member
  `eco.program.shapes.CustomJO`), plus three kernel-built wider layouts (`RecordJ2O2` Regex `Match`,
  `RecordJO3` Http `Metadata`, `CustomJ2O2` elm/core `Array`) used only when the program has no class
  of its own. `Shapes.record/custom` pick the fixed class by a static switch unless a program registered
  the small key, which then wins (also in the typed factories, through the registered class's typed
  constructor found with `MethodHandles.revealDirect`), so old and new programs both run. The lowering
  (sub-plan 03's owner, EcoToJvmShapes.cpp: `shapeClass` → `eco/runtime/shape/` for ≤ 3 slots;
  `collectLayoutKeys` keeps only 4–125) emits no class and no registration for them.
- **Typed factories**, named by layout letters: `tuple2JJ/JD/JO/OJ/OD/CO`, `tuple3JJJ/JOO/JOJ/JJO/OOJ`,
  `customJ/D/C/JO/DO/OJ/OD/JJJ/JJOO`, `recordJJ/JO/JJOO/JOOO`, `customOfSlot`, `customOfSlotAnd`.
- **Sites migrated** (no box now): `bytes/Reads` (every read's `(offset, value)`), `Bytes` encoder nodes
  and `decode`'s `Just`, `JsonValue.makeInt/makeFloat`, `Json` decoder nodes (`succeed_X`, `null_X`,
  `index`), `Decoders` (`Ok n`/`Ok x`, list cells and `keyValuePairs` pairs copied by kind, `Index`
  errors), `ElmArrays`, `html/JsonRead.number`, `String.uncons/toInt/toFloat/indexes`, `Parser`
  (`isSubString`, `findSubString`, `consumeBase(16)`), `Regex` (value, `Match`), Http `Metadata` and
  progress records, `Time.here/getZoneName/setInterval`, `TimeManager` (`Posix`, `subMap`), `List.concat`
  and `take` (cells copied with `withTail`), `SeqDictTrie`, `JsonMapping.makeView`, `JsonAuto.decoder`,
  and the eco/system io results (Ws, sockets, UDP, child processes, Errno, Terminal, System,
  FileSystem, HttpServer, HttpStream).
- **Id tables (KI)**: `eco.runtime.LongMap` (insertion-order iteration, as `LinkedHashMap`), `LongSet`,
  `LongDeque`, `LongLongMap` replace `Map/Set/Deque<Long>` in StreamTable, StreamPipes, HttpTables,
  Http2Protocol, Ws*, Socket*/Udp tables, HttpKernel, HttpServer, HttpStream, HttpTransfer, ChildJobs,
  OpenHandles, WatchService, MVar, HandleTable, regex `Engine`, `TimeManager` (keys: the interval's
  `doubleToLongBits`); TreeMap walks became sorted key arrays.
- **Walkers (S1)**: the printer reads typed record, constructor and tuple slots raw (`typedShapeField`,
  `unboxableShapeSlot`), `ValueHash` hashes SeqDict entries by slot, SeqDict equality compares slots
  in their kinds (`Structural.equalSlots`).
- **D1**: `Rt.dbg2J/dbg2D/dbg2C` (raw value; the lowering calls them for an `i64`/`f64`/`i32` value);
  output identical to `dbg2` for every (label word, value word) pair of PrinterTest's table (checked
  exhaustively in `jvm/test/kernel/KernelShapesTest`).

Tests: `ShapeClassesTest` (all 168 small layouts: member contract by reflection, factory, accessors,
exceptions, print, hash, getTag, equality and order against the generic class; the state where a
program registers a small key, direct and non-direct handle; the kernel-layout classes; typed tuple
factories; 9,876 checks), `kernel/KernelShapesTest` (every migrated site against its boxed build, the
dbg equivalence, the four primitive collections against `java.util` references; 156 checks).

### 2.1 Census, by cause

E2E tier, `--box-census`: before = §1.2; "state 1" = runtime of this sub-plan with the old lowering
(programs still generate and register their small classes), "state 2" = with eco-jvmc md5
`78038d7c…` (small layouts in the runtime, `dbg2J`, and sub-plan 03's closure lowering). The totals
mix in 03's closure causes, so the table attributes by cause code.

| Cause | Before | State 1 | State 2 (final) |
|---|---:|---:|---:|
| `KJ elm.bytes.Reads` | 17,764,090 | 0 | 0 |
| `KJ elm.json.JsonValue` | 10,020,340 | 0 | 0 |
| `KJ elm.json.Decoders` | 4,699,220 | 0 | 0 |
| `KJ elm.Json` (`addEntry_Int`: the callback's argument, 04) | 116,281 | 116,191 | 116,191 |
| `S1 shape-get` | 6,904,111 | 857,188 | 597,785 |
| `KI …` (all) | 1,887,334 | 55 | 55 |
| `D1 dbg` | 1,548 | 1,548 | 0 |
| `KJ elm.Regex` | 240,384 | 0 | 0 |
| `KJ elm.Parser` (`isSubChar`: Char to the predicate, 04) | 780,176 | 602,870 | 602,870 |
| `KJ` io, System, FileSystem, HttpServer, Time, JsonMapping, … | 9,708 | 109 | 109 |
| **all causes** (incl. 03's closure causes) | 155,632,559 | 114,383,093 | 56,776,630 |

Programs with no box: 237 → 366 (state 1) → 891 (final). Stress tier (final, 115 pass): 238.2 M →
0.96 M; `KJ elm.bytes.Reads` 67.1 M → 0, `KI` 1.76 M → 0; remaining `S1` 0.56 M (`ConsJ.head`).
Micro-benchmarks (final runtime, state 2): BenchRecordFold 62 → 0, BenchListInt 121 → 0, BenchDictInt
1 → 0. The JVM-hosted compiler (its jar is the last jvm-bootstrap's, i.e. state 1): 15.34 M → 12.64 M;
`KJ elm.bytes.Reads` 2.49 M → 0, `KI` 761 → 0, `KJ elm.String` 272 K → 74 K (`indexes`), `S1` 4,848
unchanged (generic list walks); the rest is closures (03) and `JsArray.initializeImpl` (06).

**Fixed families, effect.** Run time: in state 1 the kernels already build allocation-free through
the registered classes' typed constructors, so the flip changes no box count by itself; it removes
generated classes: 30 of the compiler's 122 shape classes, 515 of the 2,511 shape classes in the
corpus jars (24 of 89 distinct layouts), and their registrations from every `Main.<clinit>`.
Static: the per-slot `S1`/`S2` counts of those classes leave generated code.

### 2.2 What remains of 05's causes, and why

- `S1` 0.60 M: `ConsJ/ConsC.head` read by `ListOps.map` and other callback paths (04: the callback
  takes an `Object`), by `JsArray.initializeFromList` and `Json.decodeArray`'s `payload` (06: a `JsArray`
  is `Object[]`); a few thousand in generic list printing and wide shapes.
- `KJ elm.Parser` 0.60 M, `KJ elm.Bytes` 16 K, `KJ elm.Json` 0.12 M: a primitive passed to a closure
  (04).
- `KI` 55: `Map<String, Long>` intern tables (regex patterns, Http trackers): one box per pattern or
  request.
- Not 05's (allow-list §3): `eco.Stream`, `Dynamic`, `FNV`, `Scheduler`, `MVar` payloads (08); `JsArray`
  (06); `AutoDecode`/`PortJson`/`Flags` primitive decoding (33 + a handful; they fill `Object` slot
  arrays from a type table).

### 2.3 JVM_SHAPE_003, proposed wording (for the close-out)

> ONE GENERATED CLASS PER NARROW LAYOUT OF 4 TO 125 SLOTS, A FIXED RUNTIME CLASS FOR 1 TO 3 SLOTS,
> REGISTERED BEFORE ANY ELM CODE (F5, F9, phase 4 G9, shapes.md SS5, SS7). A layout key is R: (record)
> or C: (constructor) followed by one letter per slot, O boxed, J Int, D Float, C Char, slot order. A
> layout of 1 to 3 slots (SmallFixedSlots, Shapes.SMALL_SLOTS) has the runtime's fixed class
> eco/runtime/shape/Record<RLE> or Custom<RLE> (generated by gen_shapes.py, the same members as a
> generated class); shapeClass names it and the program neither emits nor registers a class for it.
> collectLayoutKeys gathers, before any function is converted, every key of the module with 4 to 125
> slots: construct sites by operand types and projections by their layout attribute. Each such key gets
> exactly one class eco/program/shapes/Record<RLE> or Custom<RLE>, emitted after the program classes in
> key order (shapes.md SS5.2). Main's <clinit> registers every such class in key order with
> Shapes.register(key, MethodHandle of create) before anything else. The factory returns the registered
> class of a key; else, for 1 to 3 slots, the fixed class (a registered small key, from a program
> compiled before the fixed classes, wins over it, also in the typed factories); else
> GenericRecord/GenericCustom, which no typed site casts because the program has no typed site of that
> layout (F9). A wider layout gets no class, is built through Rt.record/Rt.custom and read through the
> base accessors.

## 3. Arrays by kind (sub-plan 06, 2026-12-13)

A JsArray is a `long[]` (Int), `double[]` (Float), `int[]` (Char code points) or `Object[]`
(everything else), canonical as natively (HEAP_046), with one shared empty `Object[]`; the helper
`eco.runtime.JsArrays` owns the representation, and every walker (printer, equality, ValueHash, Json
`decodeArray`/`ElmArrays`, PortJson, Dynamic `Walker`, SeqDictTrie, `List.fromArray`) reads through it.
Decisions, the raw-vs-wrapper measurement and the guard (`test/scripts/check-jvm-array-access.sh`):
[arrays.md](arrays.md). Printer output, ValueHash and equality are unchanged (JsArrayTest compares
every kind against the boxed `Object[]` it replaces).

### 3.1 Census

E2E tier, `--box-census`, eco-jvmc `78038d7c…` for both runs: before = §2.1's final column, after =
the typed arrays.

| Cause | Before | After | What it is now |
|---|---:|---:|---|
| `KJ elm.JsArray` | 345,824 | 476,836 | callback arguments only: index to `initialize` (`callIndex` 228 K), index to `indexedMap` (`callIndexed*` 106 K), raw elements to `foldl/foldr` (`foldStepJ/D/C` 134 K) and `map` (`callElem*` 7.9 K). Storage boxes (`push_Int` 14,124, `unsafeSet_Int/Char` 260) are 0 |
| `RJ JsArrays` | – | 32,570 | `JsArrays.get` under `unsafeGet`: the declared `Object` result boxes an element of a primitive array (K2) |
| `S1 shape-get` | 597,785 | 379,542 | the `ConsJ.head` of `initializeFromList` and `CustomJ.get` of `decodeArray` are gone (−218 K); the rest is `ListOps` callbacks and generic list walks |
| `K1 kernel-arg[JsArray.foldl/foldr]` | 10,265 | 10,265 | generated code boxing the accumulator (07) |
| **all causes** | 56,776,630 | 56,722,037 | |

`KJ elm.JsArray` rises because elements are now stored raw: a callback that takes an element boxes it
per call where it was boxed once at storage before. Both residues are typed-entry work by design:
sub-plan 04 switches the per-kind call methods (`callIndex`, `callElemJ/D/C/O`, `callIndexedJ/D/C/O`,
`foldStepJ/D/C/O` in `JsArray.java`) to `call_J_X`, `call_JO_O`, … and sub-plan 07's twins read with
`JsArrays.getLong/getDouble/getChar`. Micro-benchmarks: 0, 0, 0 (unchanged). The JVM-hosted compiler
(jar of 01:39, 03's lowering): 773,718 boxes in all; JsArray's are `callIndex` 401 K and
`callIndexedO` 45 K (04) and `JsArrays.get` 151 K (07); no storage box.

### 3.2 Gates

`jvm-selftest` 45/45 (JsArrayTest rewritten: 434 checks, every kernel × kind, canonicity, the empty
array, 2^20-element arrays, elm/core trees to 32,773 elements; JsonTest's Array test reads the typed
leaves); kernel ABI G1 77/77, G2 83/83, compiler profile 134/134; shape-access and array-access
guards OK; E2E tier 1,913 pass / 6 skip (one run had `LiveHttpUpgradeGoneTest` miss a timing pattern
under load; it passes alone and in the second full run); the E2E tier again with
`-Deco.arrays.check=true`: 1,913 pass / 6 skip, no canonicity violation; stress 115/115; fixtures
243/243. Bootstrap smoke (the JVM-hosted compiler of 01:39 on the typed-array runtime against the
JS-hosted compiler, configurations default and the JVM profile): 76 same, 0 different. The full
`jvm-bootstrap` fixed point is left to the C++ track's run.

## 3. Closure lowering (sub-plan 03, 2026-12-13)

`eco-jvmc` md5 `78038d7c35e20e9ec576090d5cbe9935` (build of 01:08:15), runtime without `HandleClosure`
(§12 of closures.md deleted), JDK 27.0.1.1. The design is `design_docs/jvm-backend/closures.md` as
revised by 03: one class per closure key in `eco/program/fn/`, extending its **capture-layout class**
`eco/program/fn/caps/Caps<RLE>` (§4.2), typed PAP classes `<K>~p<k>`, the program's typed entries on
`eco/program/Fn`; sites lowered by form (§6): traced saturating sites are direct calls (the creation
not emitted), stamped sites read captures by position from the layout class, typed partial
applications build typed PAPs, everything else takes the entry choice.

### 3.1 The stamp finding (for the close-out)

The first E2E run with `checkcast K` at stamped sites failed 5 eco-system tests with
`ClassCastException`: `WebSocketUrlTest_lambda_533$cap` has a site stamped `_fast_evaluator =
lambda_611$cap` reached by an instance of `lambda_594$cap`. AbiCloning stamps a **layout group's
representative** (AbiCloning.elm, "layout groups"; LSS_017/018/036): every instance of the group has
the representative's capture types and fingerprint, so natively the site reads the captures by position
and calls the representative. **A stamp names an evaluator valid for the closure's capture layout, not
the closure's class.** Fix (master's ruling): the capture-layout base classes; with them the unguarded
`checkcast Caps<layout>` held on the whole E2E tier, the stress tier and the bootstrap smoke (a layout
mismatch would be a `ClassCastException` naming the site). Fixture:
`test/jvm/lowering/closure-layout-stamp.mlir` (two lambdas of one layout, a site stamped with one
reached by the other, a template's `eco.project.closure`, a self-capturing pair); proposed invariant
row for sub-plan 10: "JVM_CLOSURE_00x: a stamp (`_fast_evaluator` + `_capture_abi`, a template's
`callee`) names an evaluator valid for the closure's capture layout, not the closure's class; stamped
sites read captures by position from the layout class" (test: that fixture).

### 3.2 Static census (`jvm-box-census-static.py --m1-eco`, same M1 and corpus as §1.1)

| Code | M1 before | M1 after | corpus before | corpus after |
|---|---:|---:|---:|---:|
| A1 box (apply argument) | 6,936 | 22 | 15,959 | 1,579 |
| A2 unbox (apply result) | 374 | 2 | 1,236 | 26 |
| E1 box (entry result) | 563 | 709 | 2,528 | 3,121 |
| E2 unbox (entry argument) | 5,668 | 5,149 | 12,188 | 10,630 |
| P1 box (capture) | 940 | **0** | 2,256 | **0** |
| T2 unbox (template capture) | 74 | 12 | 536 | 57 |
| D1 box (`Rt.dbg`, sub-plan 05's dbg2J/D/C lowering, landed with 03) | 0 | 0 | 1,385 | **0** |
| total box / unbox | 9,052 / 6,647 | 1,310 / 5,663 | 32,456 / 21,818 | 12,507 / 16,096 |

There is no box at a typed closure site. What remains: E1/E2 are the boxed entries `call<N>`/`sat` of
the closure classes (one per class with a primitive in its stage; the generic path, reached only through
`Closure.apply`, the base entries and kernels; static counts per class, not per call); corpus A1 is 1,456
of 1,579 in the five `WideClosureArity*` tests (sites of more than four arguments: `Closure.apply`), the
rest signatures outside R ∪ P; M1 A1 is 16 default bodies of `Fn` (7 program entries), 4 typed sites
with a signature outside R ∪ P and 2 unmatched; T2 is `heldValue` of a generic `Pap` (§8's slow path).
Script changes: the closure rules name the new ABI (`Closure.resultJ/D/C` count as unboxes; boxes in
`Fn` are `A1 apply-arg[Fn]`; a closure class's methods are the entries); and a method parameter's unbox
is now `E2`/`M2`, not `J2` (entry-block arguments were taken for join arguments before: the J2 counts of
§1.1 included parameters).

### 3.3 Run-time census

| | before (§1.2) | after | closure causes before → after |
|---|---:|---:|---|
| E2E tier (1,684 programs) | 155.6 M | 56.7 M | A1 35.93 M → 1,561; E1 17.70 M → 12.00 M; P1 15.59 M → **0**; RC 0 → 16,546 |
| stress tier (115) | 238.2 M | 0.96 M | A1 100.8 M → 0; P1 67.2 M → 0; E1 33,289 → 9,420 |
| compiler compiling HashTypedTest | 15.34 M | 0.77 M | A1 8.11 M → 785; E1 3.02 M → 16,184; P1 0.86 M → 0; RC → 671 |
| BenchRecordFold / ListInt / DictInt | 62 / 121 / 1 | **0 / 0 / 0** | 60 A1, 120 P1 → 0 |

(The after totals include sub-plan 05's kernel work, which landed in the same window; the closure
columns are 03's.) Closure causes A1+E1+P1+RC: E2E 69.2 M → 12.02 M (−83%), compiler 12.0 M → 17.6 K
(−99.85%), stress 168.1 M → 9.4 K. What remains, by cause and source:

- **E1 12.00 M (E2E)**: kernels applying Elm callbacks through the boxed entries (`call1`/`call2`), which
  box the callback's primitive result: `CharCaseFullRangeTest_lambda_18.call2` 9.33 M (a `String.foldl`
  step), `Html_Dom_lowerChar.call1` 0.83 M (`String.map`), `StringRopeLeavesTest` 0.65 M,
  `SliceFormsTest` 0.30 M, `StringTemplateGcTest`/`ArrayBoxedGcTest` 0.2 M each: **sub-plan 04** (kernels
  call the typed entries). Compiler: 16,184 (`Terminal_Main_lambda_98$cap.call1` 4,963: `Dict.foldl` and
  `JsArray` callbacks), also 04.
- **RC 16,546**: the base typed entries boxing for a closure that does not override them: `call_J_O`
  16,308 in 24 programs (a typed site reaching a `Pap` or a kernel closure), the rest under 100.
- **A1 1,561**: `Closure.apply` at sites of more than four arguments (the `WideClosureArity*` tests,
  1,467) and signatures outside R ∪ P (`Gopt003CaseStagingTest` 18 …). Compiler 785.
- The rest of the E2E remainder is not closures: `KJ elm.String` 32.8 M and `K1 String.foldl` 7.1 M
  (04, 07), `K1 FNV.hash` 3.2 M (07).

### 3.4 Budgets (G7; measured before the transitional path was deleted)

The old path is the phase-3 `eco-jvmc` (md5 `506cf105…`, saved before the work) with the runtime jar
that still had `HandleClosure` (`/tmp/jvm4/p03/eco-runtime-transitional.jar`), instead of a developer
flag; the new is the lowering above. Compiler jars are M1 lowered with `--bundle-runtime`. Timings
alternate old/new under `flock /tmp/jvm2/heavy.lock`, 15 rounds, median (min).

| Measure | Phase 3 (old) | 03 (new) | Budget |
|---|---:|---:|---|
| compiler jar size | 20.42 MB | 32.99 MB (+12.6 MB) | G7 estimate +7–9 MB (class bytes +9.1 MB, zip headers of 19,170 entries the rest) |
| compiler jar entries / classes | 1,072 | 20,241: 18,754 target classes, 72 capture layouts, 377 typed PAPs, `Fn` (7 entries, 2,181 bytes), 146 program, 92 shape | JarWriter limit 65,535 entries (an error naming ZIP64, now tested in `jvm-classfile-test`); the largest program is the compiler |
| compiler `--version`, cold JVM | 219 ms (205) | 222 ms (206) | ≤ +10%: **+1.4%** |
| compiler hello-world compile, warm package cache | 1,115 ms (1,082) | 1,058 ms (992) | **−5%** |
| hello-world program start-up | 54 ms (51) | 52 ms (49) | unchanged: **holds** |
| `eco-jvmc` on M1, wall / peak RSS (3 runs) | 4.20–4.36 s / 403–409 MB | 4.45–4.63 s / 464 MB | +6% / +14% |
| per-class cost | | 19,170 more classes for +0.25 s wall; after making the per-class verification sequential (below), verify 0.7 → 1.7 s summed over 12 threads, emit 1.5 → 1.65 s | |
| `jvm-bootstrap` J2 / J2-jar wall, peak RSS | 5:05–5:32 | 4:39.88 / 4:43.43, 8.65 / 7.92 GB | fixed point: **M1 == M2, jar1 == jar2 == jar3**; smoke 114 same, 0 different |

Per-class verification: the driver verified each class with `mlir::verify(cls)`, which hands the
class's isolated methods to the context's thread pool; with 19,000 small classes that cost 40 s summed
(lock waits; wall 9.5 s on a loaded machine). It now verifies the class op, then each member on the
worker's thread (`EcoJvmDriver.cpp`).

### 3.5 Benchmarks

RA's patterns as Elm programs on real generated code
(`research4/RA-method/elm/`: `src/P*.elm`, `run-elm-bench.sh`, `AllocWrap.java`; each program at N and 2N
iterations, the difference over the extra calls, 5 runs median, all threads' allocation; results in
`results-{old,new}.tsv`; every checksum equal):

| Pattern (real code) | Phase 3 lowering ns / B per call | 03 ns / B per call | Sub-plan 02 hand-written (R) |
|---|---:|---:|---|
| P1 user `map` with `Int -> Int` capturing an Int (list cell 24 B in every row) | 20.59 / 78 | 8.67 / 24.0 | 3.44 / 24 |
| P2 the same, 8 lambdas | 19.65 / 78 | 10.38 / 24.0 | 3.95 / 24 (POLL 8) |
| P3 `((f a) b) c`, `(f a b) c`, `f a b c`, `adder k x` through a record field (mean of the four) | 21.82 / 104 | 5.18 / 26.2 | 24.6 / 1.30 / 1.21 / 1.20 |
| P4 `Array.foldl` (kernel callback, poly) | 10.39 / 42 | 6.04 / 17.4 | 1.64 / 16 |
| P5 handlers in records, 8 lambdas | 13.13 / 46 | 3.55 / 0 | 2.24 / 0 |
| P6 self-capturing `go` + a mutual pair | 10.04 / 21.1 | 0.61 / 0.2 | 1.91 / 0.85 |
| P7 `(adder i) j` | 24.14 / 112 | 1.90 / 0.4 | 1.19 / 0 |
| P8 `List.sortWith` comparator | 12.80 / 30.2 | 4.80 / 7.5 | 5.46 / 3 |
| P9 user `filter`, Bool predicate | 13.73 / 46 | 4.79 / 8.0 | 2.55 / 6 |

The real programs carry their own loop, list traversal and recursion around each call, so they are not
the harness's isolated cost (P1/P2 build a 1,000-cell list and recurse per element); against the
phase-3 lowering every pattern is 1.7–16× faster and allocates 2.4–280× less (P5: nothing). P4's
remaining boxes are the kernel's boxed callback (sub-plan 04: `JsArray.foldl` on `call_JJ_J`).

Phase-3 micro-benchmarks (research3/RA-method/bench, `-jar`, 5 alternating rounds, median wall):
BenchRecordFold 5.75 → **5.09 s**, BenchListInt 1.83 → **1.74 s**, BenchDictInt 3.36 → 3.31 s (phase 3:
5.71, 1.65, 3.22 s); outputs identical. The JVM-hosted compiler compiling eco-system/HashTypedTest
(`jvm-box-census-programs.sh compiler`, plain run): **5.76 s** (phase 3 ~6.3 s).

## 4. Kernel callbacks and kernel twins, Java side (sub-plans 04 and 07, 2026-12-13)

**Callbacks (04, G8).** Every higher-order kernel calls the typed entry of the kinds it holds
(closures.md §3.1; all signatures used are in the runtime set R, none had to be added):
`String.map` `call_C_C`; `String.filter/any/all`, `Parser.isSubChar` `call_C_O`; `String.foldl/foldr`
and `JsArray.foldl/foldr`, `ListOps.foldl/foldr` by the accumulator's runtime class (a `Long`
accumulator is an Int, D4, so it is carried raw through `call_<elem>J_J` and boxed once at the end;
likewise Float and Char; otherwise `call_<elem>O_O`); `JsArray.initialize/map/indexedMap` by array
kind × the variant's result kind (`call_J_J` for `initialize_Int_Int`, `call_JD_O` for an unsuffixed
`indexedMap` over a `double[]`, ...) into `JsArrays.Builder.addLong/addDouble/addChar`;
`ListOps.map/indexedMap` and `List.sortBy` (result kind unknown) ask the first call for a boxed
result and the rest for that result's kind (one base-entry call per list); `ListOps.filter/any/all`
by head kind; `ListOps.mapN`/`List.map2..5` and both `sortWith`s through the two-argument entries of
R that fit the head kinds (`call_JJ_O` for Ints, else boxed); `List.sortBy` keeps Int/Float/Char keys
in a `long[]`/`double[]`/`int[]` and compares them as `Structural.cmp` does; `Json.addEntry_X`
`call_X_O`; `Bytes.decode` `call_OJ_O`; `Time.now` `call_J_O`. Cells are kept, not re-made
(`withTail`), so result lists have the same cell classes as before. Platform taggers, `Regex.replace`,
decoders and managers pass boxed values (messages, records) and were left as they are: the census
shows no box there.

**Twins (07, G11).** Contract, naming (`m$<P>_<R>`), the table (`META-INF/eco/kernel-twins.tsv` in
the runtime jar, made by `jvm/kernel/tools/KernelTwins.java`) and the selection rule:
[kernel-twins.md](kernel-twins.md). 21 twins: `String.foldl/foldr` and `JsArray.foldl/foldr`
`$OJO_J/$ODO_D/$OCO_C`, `FNV.hash$J_J/$D_J/$C_J` (`ValueHash.hashInt/Float/Char`, bit-identical:
tested over 2,000 random values of each kind and every code point below U+10000), `FNV.value$O_J/D/C`,
`JsArray.unsafeGet_Int$JO_J/D/C` (`JsArrays.getLong/getDouble/getChar`). Every K1/K2 site of the
static census (corpus and M1) has a twin; none was skipped as "not worth it".

Tests: `jvm/test/kernel/CallbackKindsTest.java` (280 checks: each kernel with a callback of the kinds
it holds, whose typed entry must take every call, with one of other kinds and with a boxed-only one;
same result), `jvm/test/kernel/KernelTwinsTest.java` (8,432 checks: every twin against its original;
fails if a twin of those classes is left untested), helper `jvm/test/kernel/support/TypedFn.java` (a
closure per R signature counting typed and boxed calls). `jvm-selftest` 47/47.

### 4.1 Census

E2E tier (`--box-census`, eco-jvmc md5 `cb35fe57…` with 07's peephole, runtime jar `09f00235…`):
before = the closure-lowering run of 01:48 (56.7 M, same tier).

| Cause | Before | After |
|---|---:|---:|
| `KJ elm.String` | 32,792,444 | 7 |
| `E1 entry-result` (closure classes' boxed entries, mostly reached from kernels) | 12,004,175 | 239 |
| `K1 kernel-arg[String.foldl/foldr]` | 7,090,992 | 7 |
| `K1 kernel-arg[FNV.hash]` | 3,157,755 | 0 |
| `KJ elm.Parser` | 602,870 | 0 |
| `KJ elm.JsArray` | 476,834 | 134 |
| `S1 shape-get` | 379,541 | 29,907 (printer and Dynamic walkers only) |
| `KJ elm.Json` | 116,191 | 0 |
| `RJ JsArrays` | 32,570 | 43 |
| `RC Closure` | 16,546 | 16,654 (16,369 `call_J_O` from generated code, one program) |
| `KJ elm.Bytes` | 15,938 | 0 |
| `K1 kernel-arg[JsArray.foldl/foldr]` | 10,265 | 106 |
| `RJ ListOps` | 1,858 | 14 |
| **all causes** | **56,721,862** | **70,966** |

Programs with no box: 891 → 1,088 of 1,684; median 0, 90th percentile 13. Stress tier (115 pass):
0.96 M → **69,301** (`ConsJ.head` 502 K and `KJ elm.String` 335 K → 0; what is left is `S1` tuple
`get` in printing 37.7 K, `StreamTable`/`Stream` payloads 29.6 K: 08). Micro-benchmarks: 0, 0, 0.
JVM-hosted compiler (jar of 01:39, its generated code pre-twins, run with this runtime jar first on
the classpath): 773,718 → **239,441**; `KJ elm.JsArray` (`callIndex` 401 K, `callIndexedO` 45 K) → 0;
left: `RJ JsArrays.get` 151 K and `K1 FNV.hash` 84 K, exactly the twin sites, which go with a
compiler re-lowered by the current eco-jvmc (bootstrap).

What remains of 04/07's causes and why: one box per fold call that returns a boxed accumulator it
folded raw (`KJ elm.JsArray` 134, `KJ elm.String` 7, `RJ ListOps` 14: the original's boxed result);
`K1 JsArray.foldl/foldr` 106 (the `Array.foldl` chain: an inner fold's boxed result is the outer
fold's accumulator, so neither call qualifies under kernel-twins.md §4); `KJ elm.Debug` 57
(`toString_typed_X`, the printer's boxed slot path). Not 04's: `RC Closure call_J_O` (a generated `J_O`
call site, `ParserRopeSourceTest`), `S1` in the printer and `dynamic.Walker`, 08's state causes.

### 4.2 Gates

`jvm-selftest` 47/47 (45 + 2); shape-access guard OK (979 classes); array-access guard OK (it notes
that its allow-list entry `eco.kernel.elm.List.mapN` has no array cast left: `List.mapN` now
delegates to `ListOps.mapN`); kernel ABI G1 77/77, G2 83/83, compiler profile 134/134, 21 twin rows
with no missing method; E2E tier 1,913 pass / 6 skip, 0 fail; stress 115/115; fixtures 243/243
(eco-jvmc `cb35fe57…`, runtime jar `09f00235…`).

## 4. Kernel twins (sub-plan 07) and the census after sub-plans 02–07 (2026-12-13)

Final tools: `eco-jvmc` md5 `0fd028adc90b149b0cfadaa59adef91d` (twin peephole with chains), runtime
jar md5 `09f002359ce2d92cdd6eedde089e2a39` (sub-plans 04/05's kernels, 21 twins, the table inside as
`META-INF/eco/kernel-twins.tsv`), compiler jar of the bootstrap below md5 `5e3d62f7…`.

### 4.1 Kernel twins

The contract is `kernel-twins.md`; the lowering side (§4, §6 there): a `jvm-peephole` rule retargets a
kernel `invokestatic` to the twin whose changed positions are all cancellable (an `Rt.box*` used only
by the call; a result used only by `Rt.unbox*` / `Closure.result*`; and, for `Array.foldl`'s chained
`JsArray` folds, another kernel call's result that a twin returns raw). The table travels in the
runtime jar; `eco-jvmc` reads it from `--bundle-runtime` or `--kernel-twins`. In the compiler jar:
`FNV.hash$J_J` ×24, `JsArray.foldl$OJO_J` ×12, `unsafeGet_Int$JO_J`, `$JO_C`.

Static K1/K2 (box into a kernel argument / unbox of a kernel result): corpus 384/344 → **7/0**, M1
106/28 → **0/0** (the 7: String fold accumulators whose box has a second use or whose result is not
unboxed). Run time: `K1 String.foldl` 7.09 M, `K1 FNV.hash` 3.16 M, `K1 JsArray.foldl/foldr` 10 K and
`RJ JsArrays.get` (compiler 151 K) → **0**; 7 String-fold boxes remain (6 + 1).

### 4.2 Static census, final (corpus and M1, `--m1-eco`; allow-list: every count allowed)

| Code | M1 §1 | M1 final | corpus §1 | corpus final | Reason it remains (box-allowlist.md) |
|---|---:|---:|---:|---:|---|
| A1 / A2 | 6,936 / 374 | 22 / 2 | 15,959 / 1,236 | 1,579 / 26 | `Closure.apply` above four arguments (wide-closure tests), signatures outside R ∪ P, `Fn` defaults |
| E1 / E2 | 563 / 5,668 | 709 / 5,149 | 2,528 / 12,188 | 3,121 / 10,630 | the boxed entries of closure classes: one per class, the generic path |
| P1 / T2 | 940 / 74 | 0 / 12 | 2,256 / 536 | 0 / 57 | T2: `heldValue` of a generic Pap |
| K1 / K2 | 106 / 28 | 0 / 0 | 384 / 344 | 7 / 0 | String fold accumulators without a twin site |
| L1 / L2 | 3 / 3 | 3 / 3 | 14 / 14 | 14 / 14 | `ListOps.foldl` without a callee |
| D1 | 0 | 0 | 1,385 | 0 | |
| S1 / S2 | 504 / 500 | 470 / 469 | 5,370 / 5,249 | 2,849 / 2,774 | generated shapes' `get(i)` / `create(Object[])` (per slot; static only) |
| W1 / W2 | 0 / 0 | 0 / 0 | 4,560 / 2,249 | 4,560 / 2,249 | layouts over 125 slots, functions over 255 parameter slots |
| F2 | 0 | 0 | 2 | 2 | the compiler's `eco.unbox` of a `Just` payload in a dead branch (`case Nothing of Just n`) |
| total box / unbox | 9,052 / 6,647 | 1,204 / 5,635 | 32,456 / 21,818 | 12,130 / 15,752 | |

### 4.3 Run-time census, final

| | Baseline (§1) | Final | Reduction |
|---|---:|---:|---:|
| E2E tier (1,684 programs) | 155,632,559 | **70,726** | 99.95% |
| stress tier (115) | 238,232,645 | **69,271** | 99.97% |
| compiler compiling HashTypedTest (bootstrapped jar) | 15,339,116 | **4,350** | 99.97% |
| BenchRecordFold / ListInt / DictInt | 62 / 121 / 1 | **0 / 0 / 0** | 100% |

E2E remainder by cause: `S1` 29,907 (generic walkers reading typed shapes: `ConsJ.head` 13,519 in 214
programs, `CustomOJ2O2.get` 3,204, `ConsD.head` 2,503), `RC Closure` 16,654 (`call_J_O` 16,369 in 35
programs: a typed site — `f <| x` with an Int, `Basics.apL` — applied to a closure that does not
override the entry, a generic `Pap` or a kernel closure, whose base boxes; see below), `KJ eco.Stream`
11,042 + `KJ io.stream.StreamTable` 2,018, `W1` 6,240 (wide layouts, allowed), `A1` 1,561 (wide
closures), `KJ eco.Dynamic` 1,412, `KJ eco.FNV` 968 (`hashed_Int`), `KJ elm.Scheduler` 253, `E1` 239,
then under 100 each (Http 92, Debug 57, Platform ports 37, MVar 32, FileSystem 32, …, `K1 String.fold`
7). Stress: `S1` 37,652 (`Tuple2OJ.get` 7,409, `Tuple3JJJ.get` 12,018), `StreamTable` 19,631, `Stream`
10,010, `Scheduler` 1,092, `Flags$Decoder` 570. Compiler: `E1` 2,124 (`Terminal_Main_lambda_32054.call1`
861, `accessor_tag.call1` 576: kernels' boxed callbacks), `RC` 958, `A1` 785 (`Fn.call_JOOO_O`'s
default: a P entry reaching a non-overriding closure), `Scheduler` 378, `MVar` 96.

The RC remainder (generated typed site, runtime closure): a generic `Pap` answers typed entries through
the base (box, `call<N>`), and its `fn` then unboxes; a `Pap` override of the one-argument R entries
that forwards to `fn.call_<held letters><sig>` when that is an R entry would remove most of it, at the
cost of a per-held-count dispatch in `Pap` (16.4 K boxes on E2E: recorded, not done).

**The `-- BOXES:` tests** (`--enforce-boxes`): 6 of 33 pass (BoxesDirectiveZeroTest,
AllocGroupNoInlineSpanCastTest, JsonEncodeIntListNoBoxTest, CrashPrimitiveBranchTest,
IfPrimitiveJoinTest, DomLayoutTest; §1: 2). The 27 failures, by top cause: Task payloads
(`Scheduler.succeed_Int/Float/Char`: ProgramIntMsgTest 8, ErasedWrapperTaskTest 2, TaskSucceedAsArgTest
1, TaskOnErrorCascadeTest 11, EraseWrapperModelTest 2, MsgCharCmdMapTest 5); message and model tuples
read generically (`S1 Tuple2JO/DO.get`: MsgIntPortSubTest 13, MsgIntSubMapTest 11, WorkerIntModelTest
11, MsgErasedWrapperTaskTest 6, MsgFloatTimeSubMapTest 4, SystemEmptyLoopIntMsgTest 2); list heads read
generically (`ConsJ/C/D.head`: SortByPrimitiveKeysTest 28, HtmlLazyTest 62, LazyThunkTest 16,
KernelValueCanonicalTest 6); ports (`Platform.leaf_Int/Float`: PortLeafRawIntTest 8,
PortLeafRawFloatCharTest 4); MVar (MVarIntRoundTripTest 13, MVarNewPutTakeRoundtripTest 2); Dynamic
(DynamicRawPrimitiveTest 20); Hashed (HashedRawPrimitiveTest 5); Stream (StreamIntNoBoxTest 1,019);
Debug.toString (DebugRawPrimitiveTest 3); `RC call_J_O` (BoxesDirectiveSortByTest 2); `E1` of a kernel
over-application (KernelCallOverAppliedTest 5); `S1 CustomD.get` (DomGoldenTest 1).

**Forbid mode** (`--box-forbid`, the runtime allow-list = `W1` only): 1,325 pass, 588 fail at their
first forbidden box: `S1` 380, `RC` 46, `KJ elm.Scheduler` 28, `KJ io.stream.StreamTable` 27, `KI
elm.regex.Engine` 13, `L1 ListOps.foldl` 11, `KJ eco.MVar` 10, `KJ elm.Debug` 9, `KJ eco.Dynamic` 9,
`A1` 9, `KJ elm.Platform` 8, `KJ eco.FileSystem` 8, `KI elm.http.HttpKernel` 8, `E1` 6, `KJ eco.FNV` 5,
`K1 String.foldl` 4, `KJ platform.Flags$Decoder` 3, `KJ eco.Stream` 3, `KJ platform.PortJson` 1.

### 4.4 State holders (input for sub-plan 08's ruling)

Boxes attributed to runtime state, by site (E2E tier / stress tier; programs in parentheses):

| Holder | E2E | stress | Sites |
|---|---:|---:|---|
| Task payloads (`Scheduler.succeed_*`, `fail_*`) | 253 | 1,092 | `succeed_Int` 221 (41), `succeed_Float` 13 (5), `succeed_Char` 8 (4), `fail_Int` 8 (3); stress `succeed_Int` 1,092 (11); compiler 378 |
| MVar contents | 32 | 46 | `new_` 17 (11), `put_Int` 13 (8); compiler 96 |
| Ports and flags | 47 | 570 | `Platform.leaf_Int` 25 (7), `leaf_Float` 8, `leaf_Char` 4, `Flags$Decoder.primitive` 7 (3); stress Flags 570 (114: one per program) |
| Hashed (`FNV.hashed_*`) | 968 | 0 | `hashed_Int` 958 (9) |
| Dynamic | 1,412 | 0 | `make` 1,106 (9), `from_typed_Int` 227 (9), `witnessFor_typed` 55 |
| Stream payloads | 13,060 | 29,641 | `Stream.write_Int` 10,013 (5), `StreamTable.wireTuple` 1,364 (21), `enqueue_Int` 1,025 (7), `failSErr` 379 (96); stress `write_Int` 10,000 (1), `StreamTable.identity` 7,462 (8), `wireTuple` 7,026 (1), `failSErr` 5,093 (6) |
| Model and messages read generically | (in S1) | (in S1) | `Tuple2JO/DO/OJ.get` from the platform's model/message walkers: the 6 message/model BOXES tests above; stress `Tuple2OJ.get` 7,409 |
| Debug.toString of a primitive | 57 | 0 | `toString_typed_Float` 27 (8), `_Int` 25 (10), `_Char` 5 |
| FileSystem / Http / WebSocket results | 32 / 92 / 16 | 170 / 0 / 0 | `FileSystem.complete` (handles), `HttpUpgrade` tunnel queue 66 (4) |

### 4.5 Timings, final

RA's patterns on real code (`research4/RA-method/elm/results-final.tsv`; ns / B per call): P1 9.92 / 24,
P2 10.48 / 24, P3 4.89 / 25.9, **P4 3.11 / 0** (was 6.04 / 17.4 after 03; the typed kernel fold), P5 4.11
/ 0, P6 0.78 / 0.2, P7 2.11 / 0.1, P8 4.07 / 5.9, P9 4.96 / 8.0 (phase 3: 20.6, 19.7, 21.8, 10.4, 13.1,
10.0, 24.1, 12.8, 13.7 ns). Micro-benchmarks (5 runs, median): BenchRecordFold 5.43 s, BenchListInt
1.76 s, BenchDictInt 3.33 s (phase 3: 5.71, 1.65, 3.22; after 03: 5.09, 1.74, 3.31: within the run-to-run
spread of 4.8–5.8 s for RecordFold). Compiler compiling HashTypedTest: 5.83 s (phase 3 ~6.3 s). Bootstrap
(`cmake --build build --target jvm-bootstrap`, under the heavy lock): J2 **4:42.06**, peak RSS 11.1 GB;
J2-jar 4:42.49, 7.5 GB (03: 4:39.88 / 8.65 GB; phase 3: 5:05–5:32); **fixed point: M1 == M2, jar1 ==
jar2 == jar3** (33,032,105 bytes; the three hosts select the same twins from the one runtime jar);
bootstrap smoke 114 same, 0 different.

## 5. Runtime state holders and generic readers (sub-plan 08, 2026-12-13)

Tools: runtime jar md5 `d79014fecd443085b9115879157cff8f` (the tree at 04:05, built by `jvm-runtime`, 21 twin
rows), `eco-jvmc` md5 `3c1189f1a0a8805945cb97412eb4bab6` (the closure owner's build with `Closure.resultKind`,
the 78-entry R, U1/W3/K3 and the dbg-twin rule), JDK 27.0.1.1. Representations, one line each with the
native counterpart: [state-holders.md](state-holders.md). Kinds are learnt from values (G8) and, for a
callback's result, from `Closure.resultKind`; nothing reflects on a closure.

What changed (by cause; E2E boxes before = §4.3/§4.4, after = this run):

| Cause | Before | After | Representation |
|---|---:|---:|---|
| Task payloads `KJ elm.Scheduler` (and the stress tier's 1,092) | 253 | 0 | `Task.kind` + `bits`/`ref`; `succeed_X`/`fail_X` raw; the scheduler applies a callback by the result's kind (`Task.applyResult`) |
| Model and messages (S1 `Tuple2JO/DO.get` in `Effects`, taggers' `E1`) | in S1/E1 | 0 | `KSlot` model, `update` by `call_<msg><model>_O`, taggers by `call_<arg>_<resultKind>`, tagger chains `KSlot.compose`/`TaggerChain` (`SlotFn`) |
| Ports (`KJ elm.Platform`, `CustomOJ.get` in `gatherEffects`, `PortJson`) | 37 + 25 + 1 | 0 | leaves `CustomOJ/OD/OC`; `KSlot` to the port manager; `PortListener.onInt/onFloat/onChar`; `Ports.sendInt/Float/Char`; `PortJson` parses `JNum`, builds through `SlotRow` |
| Flags `KJ platform.Flags$Decoder` (stress: one per program) | 9 (stress 570) | 0 (+ 4 `RJ SlotRow`, below) | `Flags.makeSlot`; composites through `SlotRow` |
| MVar `KJ eco.MVar` | 32 | 0 | `KSlot` contents and pending puts; `Task` of the value's kind |
| Stream `KJ eco.Stream` + `KJ io.stream.StreamTable` (stress 29.6 K) | 13,060 | 0 | `KSlot` queue entries and custom state |
| Dynamic `KJ eco.Dynamic` + `AutoDecode` | 1,445 | 0 | payload slot in its own kind (HEAP_092), `Walker.Slot` (kind, bits, ref) |
| Hashed `KJ eco.FNV` | 968 | 0 | `Hashed` kind + bits (HEAP_089); `FNV.value` + dbg through the twins (closure owner's peephole) |
| `KJ elm.Debug` | 57 | 0 | `Printer.toStringTypedSlotRaw` |
| S1 generic readers (Printer, Walker, ValueHash, io kernels' argument tuples, `Decoders.payload`, `Effects`) | 29,907 (380 forbid programs) | 0 | typed getters by `kind(i)`/`headKind()`; `eco.kernel.io.Args` |
| `KI elm.regex.Engine`, `KI/KJ elm.http.HttpKernel`, `KJ` FileSystem/HttpUpgrade/Ws | 179 | 0 | `eco.kernel.io.StringLongMap`; `Task.succeedJ` |
| `List.sortBy` keys, `JsArray.initialize/map/indexedMap` first call | (RC/E1) | 0 | the callback's `resultKind` |
| Json `mapN` n ≥ 3 (`Decoders.runDecoder`) | S1 | K3 13 E2E / 150 stress (allow-listed) | `eco.runtime.ApplyArgs.boxJ/D/C`, the only boxing helper for a 3+-argument callback's `Object[]` |

New runtime API: `eco.runtime.SlotRow` and `Shapes.record/custom/tuple(SlotRow)` (a layout's typed
constructor adapted once to `(tag, Object[], long[])`), `Shapes.customOC/JJ/JD/JC`, `ApplyArgs`; in the
platform `KSlot`, `Task.succeedJ/D/C`, `failJ/D/C`, `succeedSlot`, `value()`, `Router.sendToApp(KSlot)`,
`Effects.deliverToApp(KSlot)`. Self-tests added: `runtime/SlotRowTest` (497 checks),
`runtime/PrinterRawSlotsTest`, `kernel/WalkHoldersTest` (185); `PlatformTest`, `PlatformServicesTest`,
`HttpTest`, `TimeTest`, `BytesTest` read a Task's result with `value()` (the field is now `ref`); the port
host `jvm/test/hosts/TestHosts.java` echoes Int/Float/Char payloads raw.

### 5.1 Gates (runtime jar `d79014fe…`, eco-jvmc `3c1189f1…`)

`jvm-selftest` 50/50; shape-access guard OK (1,075 classes), array-access guard OK; kernel ABI G1 77/77,
G2 83/83, workers 88/88, 21 twin rows, 0 missing; E2E tier 1,913 pass / 6 skip; stress 115/115; fixtures
243/243. **`--enforce-boxes`: 33 of 33 BOXES tests within the limit** (32 at 0 boxes; KernelCallOverAppliedTest
1 box, U1, allow-listed). Census: E2E **8,284** boxes (§4.3: 70,726), all W1 6,240, W3 1,481, U1 489, K3 29
except E1 24, RC 9, RJ ListOps 6, A1 2 (closure owner) and RJ SlotRow 4 (below); 1,644 of 1,684 programs make
none. Stress **150** (§4.3: 69,271), all K3 (Json `map3+` in JsonRoundtripIndex/Object). Benchmarks 0 / 0 / 0.
Forbid mode: stress 115/115; E2E 1,896 pass, 17 fail: LiveHttpUpgradeGoneTest (the known timing flake, not a
box), FlagsNativeTypesTest (`RJ SlotRow`, below) and 15 closure-owner catches (RC `call_OJ_J/OJ_O` through a
`Pap`, E1 `call3`/`sat` of combinator and wide closures, `RJ ListOps.mapN`, A1 `Fn.call_JOOJ_J`).

### 5.2 Open

- `RJ SlotRow` (4 boxes, eco-divergence/FlagsNativeTypesTest): `Dict String Int` flags build the `RBNode`
  layout `C:OOJOO`, which the program never constructs or projects typed (it prints `d` with
  `Debug.toString`), so it has no class and `Shapes.custom(tag, SlotRow)` falls back to `GenericCustom`
  (F9). With the master: a class for every type-table layout (C++ owner), else an allow-list cause. **Closed in §6**:
  `eco-jvmc` now emits and registers a shape class for every layout the module's `eco.type_table` names;
  FlagsNativeTypesTest makes no box.

## 6. Final run (sub-plan 09, 2026-12-13): frozen tree, all gates, census, timings

Tools, built once from the frozen tree and verified by behaviour (every gate below ran on them):
`eco-jvmc` md5 `36fc713681020ecfd473eecd199b6c23`, runtime jar `e1fd272c6875f03138b6b150b05d0279`
(21 twin rows), census agent `e14a37c8a8699c7a4957efc98ae1d8f1`, JDK 27.0.1.1. Compiler jar of the
bootstrap `32f271e4d20a21834039bc74a9b589bb`. Defaults flipped (sub-plan 09): `run-jvm-e2e.js` enforces
`-- BOXES:` (`--no-enforce-boxes` turns it off) against the boxes outside the run-time allow-list
(`--box-allow`, `--help`); `jvm-e2e-forbid` (tiers e2e and stress, forbid mode) is always defined,
not in `full`.

What landed in this last round (closure owner): `Closure.resultKind` (a field: the stage's result kind,
set by every constructor); R completed to 78 typed entries (every one- and two-argument signature but the
all-boxed); the typed tails `sat_<x>_<y>` / `sat_<x1><x2>_<y>` and a generic `Pap` that forwards every
saturating typed entry to them or to the two-argument entries, passing a held or O-typed `Long`/`Double`/
`ElmChar` as J/D/C (MONO_028, D4); traced over-application (`DirectOver`: the target directly, the rest on
its result); `ListOps` typed folds, `map`/`indexedMap`/`mapN` by `resultKind`, `mapN` applying a curried
callback stage by stage; the dbg rule (a boxed value with a Primitive type id is unboxed for
`Rt.dbg2J/D/C`, so a kernel result takes its twin: `FNV.value`, the String folds); shape classes for every
layout of the module's `eco.type_table` (F9: the flags' `Dict String Int` node `C:OOJOO`); census causes
U1, W3, K3 with their allow-list entries.

### 6.1 Gates

| Gate | Result |
|---|---|
| `jvm-selftest` | passes (every self-test 0 failures; ClosureClassesTest 120, CallbackKindsTest 311, ListOpsTest 27) |
| `jvm-classfile-test` / `jvm-dialect-test` / `jvm-lowering-test` | 82 / 23 / 22 passed, 0 failed (new: `wide-stages.mlir`, `type-table-layouts.mlir`, the `unsafeGet_dbg` and `DirectOver` cases) |
| `run-jvm-fixtures.js` (target `jvm-fixtures`) / `--self-test` | 243/243 / 4,090/4,090 checks |
| `run-jvm-e2e.js --self-test` | passes (the BOXES verdict cases updated to the allow-list semantics and the enforcing default) |
| guards | shape access OK (1,076 classes); array access OK (811 classes); kernel boxing sites written |
| kernel ABI | G1 77/77, G2 83/83, workers 88/88, compiler 134/134 (census regenerated from this M1), 21 twin rows, 0 missing |
| E2E tier (enforcing BOXES, under the census agent) | **1,913 pass, 6 skip, 0 fail**; BOXES **33/33** (KernelCallOverAppliedTest within only by U1: 1 box) |
| E2E `--no-kernel-twins` | 1,912 pass: all outputs correct; HashedRawPrimitiveTest fails only its BOXES check (5 boxes: `FNV.value` without its twin), as expected |
| stress tier | **115/115** |
| forbid mode, tiers e2e + stress | **2,028 pass, 6 skip, 0 fail**: no box outside the allow-list anywhere |
| `run-jar-output-tests` | 9/9 |
| determinism | M1 lowered on 1, 4 and 12 CPUs (`taskset`): three byte-identical jars, identical to the bootstrap's jar1 (`32f271e4…`); 9.3 s / 675 MB on one CPU, 4.4 s / 469 MB on four, 4.6 s / 473 MB on twelve |
| `jvm-bootstrap` | **fixed point: M1 == M2 (14,603,523 bytes), jar1 == jar2 == jar3 (33,244,787 bytes)**; the JVM-hosted `make --output=.jar` == jar1. J2 4:46.40 / 11,267 MiB, J2-jar 4:48.48 / 11,033 MiB (J1a not rerun: M1 unchanged) |

### 6.2 Census, final

Run time (agent `e14a37c8…`; causes outside the allow-list: **none** on any run):

| Run | Baseline (§1.2) | Final | Reduction | Causes (all allow-listed) |
|---|---:|---:|---:|---|
| E2E tier, 1,684 programs | 155,632,559 | **8,232** | 99.995% | W1 6,240 (4 programs), W3 1,484 (4), U1 485 (24), K3 23 (3); 1,654 programs make none |
| stress tier, 115 programs | 238,232,645 | **150** | 99.99994% | K3 150 (JsonRoundtripIndex, JsonRoundtripObject: Json `map3+`); 113 make none |
| compiler compiling HashTypedTest | 15,339,116 | **418** | 99.997% | U1 418 (`Closure.holdJ`: an Int given to a curried closure through `call_J_O`); output identical with and without the agent |
| BenchRecordFold / BenchListInt / BenchDictInt | 62 / 121 / 1 | **0 / 0 / 0** | 100% | |

Static (`jvm-box-census-static.py --m1 … --m1-eco …`, allow-list `#static`: every count allowed):

| | Baseline box / unbox | Final box / unbox | By code (final) |
|---|---:|---:|---|
| M1 (the compiler) | 9,052 / 6,647 | **1,201 / 5,958** | box E1 709, S1 470, A1 20, W3 2; unbox E2 5,477, S2 469, T2 12 |
| corpus (1,859 programs) | 32,456 / 21,818 | **12,150 / 17,650** | box W1 4,560, E1 3,121, S1 2,855, W3 1,566, A1 48; unbox E2 12,559, S2 2,780, W2 2,249, T2 57, A2 3, F2 2 |

What remains statically is the generic path every closure class and shape keeps and the run never takes
on typed code: E1/E2 (each class's boxed `call<N>`/`sat`), S1/S2 (each shape's `get(i)`/`create`), T2
(`heldValue` of a generic Pap), A1/A2 (`Fn`'s defaults, signatures outside R and P); W1/W2/W3 are the
wide tests. K1/K2 and L1/L2 are 0 and their allow-list lines are gone. `box-allowlist.md` now lists
exactly W1, W3, U1, K3 at run time, each with its evidence and removal route.

### 6.3 Budgets (G7) and timings

| Measure | Phase 3 | After 03 | Final |
|---|---:|---:|---:|
| compiler jar size / entries | 20.42 MB / 1,072 | 32.99 MB / 20,241 | 33.24 MB / 20,256 (19,203 closure classes) |
| compiler `--version`, cold JVM (15 runs, median) | 219 ms | 222 ms | **210 ms** |
| hello-world program start-up (15 runs, median) | 54 ms | 52 ms | **50 ms** |
| compiler compiling HashTypedTest (plain) | ~6.3 s | 5.76 s | 5.92 s |
| `eco-jvmc` on M1, 12 CPUs | 4.2–4.4 s / ~405 MB | 4.45–4.63 s / 464 MB | 4.57 s / 473 MB |
| bootstrap J2 / J2-jar | 5:05–5:32 | 4:39.88 / 4:43.43 | 4:46.40 / 4:48.48 |
| BenchRecordFold / BenchListInt / BenchDictInt (5 runs, median) | 5.71 / 1.65 / 3.22 s | 5.09 / 1.74 / 3.31 s | **5.73 / 1.73 / 3.25 s** (RecordFold spread 5.29–5.91) |

RA's nine patterns on real code (`research4/RA-method/elm/run-elm-bench.sh`, N and 2N, 5 runs median; ns
/ B per call; every checksum equal to the earlier runs): P1 8.85 / 24, P2 10.88 / 24, **P3 2.77 / 14.0**
(after 03: 5.18 / 26.2), P4 3.36 / 0, P5 4.25 / 0, P6 0.81 / 0.3, **P7 1.20 / 0** (2.11 / 0.1), P8 7.15 / 5.9,
P9 4.88 / 8.0; phase 3: 20.6, 19.7, 21.8, 10.4, 13.1, 10.0, 24.1, 12.8, 13.7 ns (78, 78, 104, 42, 46, 21, 112,
30, 46 B). P3 and P7 gain from `DirectOver` and the Pap's typed forwarding. P8 (`List.sortWith`) measured 7.15 ns
against 4.07 in §4.5 with the same allocation (5.9 B); not explained by this round's changes (the
comparator path is `apply2O`, now a full switch), so it is reported as measured and flagged for a repeat.

### 6.4 Acceptance (master plan)

1. **Closures**: every closure is an instance of a generated class (target, typed PAP, `Fn`) or a
   runtime/kernel `Closure` subclass (`Pap`, `Of1..4`, `Compose`); no `MethodHandle`, no `~entry` stub;
   typed sites call typed entries (R 78, P up to 32 of arity 2–8) and an `Object[]` appears only in the
   array convention (W3) and kernels' 3+-argument callbacks (K3). Holds.
2. **Static**: no box or unbox in generated code outside the allow-list, over M1 and the corpus (6.2).
   Holds.
3. **Run time**: before and after for the compiler (−99.997%), benchmarks (−100%), E2E (−99.995%) and
   stress (−99.99994%), by cause; every remaining cause named and justified in `box-allowlist.md`. Holds
   (target ≥ 95%).
4. **BOXES tests**: 33/33 pass with enforcement on; one (KernelCallOverAppliedTest) by the U1 allow-list
   entry, which the runner reports. Holds.
5. **Gates, bootstrap, budgets**: every gate in 6.1 passes; fixed point reached; `--version` and hello-world
   start-up are below phase 3; jar size +12.8 MB over phase 3 (03 measured +12.6 MB; the G7 estimate was
   +7–9 MB), entries far under the 65,535 limit. Holds, with the jar size above the early estimate.
6. **Timings** against phase 3: 6.3. Holds (patterns 1.8–20× faster; micro-benchmarks within spread).
7. **`elm-tests` and native `full`**: left to the close-out agent, alone on the machine (not run here). **Met at the close-out (§7.1)**: both passed, and default MLIR is unchanged because the compiler is.
8. **Docs and plan front matter** (completed at the close-out: invariants, theory, docs, READMEs and every sub-plan's front matter, §7): `closures.md` (R 78, `resultKind`, typed tails, Pap forwarding,
   `DirectOver`), `kernel-twins.md` §4 (dbg rule), `box-allowlist.md`, the census README, the runner's
   `--help`; sub-plans 03, 07, 08, 09 `done`. The close-out reviews invariants and theory.

## 7. Close-out (sub-plan 10, 2026-12-13)

Alone on the machine; each command once, output in `/tmp/jvm4/closeout/` (`gates/<name>.txt`). Tools: the
tree's build reproduced the frozen tools exactly: `eco-jvmc` md5 `36fc713681020ecfd473eecd199b6c23`, runtime jar
`e1fd272c6875f03138b6b150b05d0279` (both deleted by the native `full` run's rebuild and rebuilt from the
unchanged tree with `cmake --build build --target eco-jvmc jvm-runtime jvm-box-census`, same md5s); census agent
`177c09cd3fbe10ed5c4cf78ccebbdc0d` (§6's `e14a37c8…`: the agent jar is rebuilt from the same sources but is not
byte-reproducible; it is not part of any program jar). JDK 27.0.1.1.

### 7.1 Native regression and default identity (acceptance 7)

| Gate | Result |
|---|---|
| `elm-tests` | **passed**: eco/system 918/918, compiler front end 22,566/22,566 (2:51 wall) |
| `full`, `ECO_HOME` unset | **passed** the first time (17:01 wall): the native test binary 3,448/3,448, the JS-target E2E 351 passed / 16 skipped, the JS kernel override, compiler IO, Node addon, driver-cli and MAX smoke checks all passed; no stale `~/.eco/*/typed-artifacts.dat` failure, nothing renamed |
| default MLIR byte-identity | **holds by construction (G13)**: no file under `compiler/src` changed during phase 4. The newest is `Compiler/GenerateMlir/{Types,TailRec,Functions,CompareSpan}.elm` of 2026-12-12 19:15, before the phase-3 report (23:12) and the phase-4 master plan (23:42); no file outside `jvm/`, `runtime/src/codegen/jvm/`, `test/jvm/`, `test/scripts/` (JVM scripts), `test/CMakeLists.txt` (JVM targets), plans and design docs changed after the phase-3 report. `Compiler/Config.elm` gained no switch, so the compiler, and with it every default-configuration MLIR, is the phase-3 compiler's, whose default identity phase 3 proved (phase3-report.md) |

### 7.2 JVM gates on the final tree (after `full`)

| Gate | Result |
|---|---|
| `jvm-selftest` | 50/50 programs, every one 0 failures |
| `jvm-classfile-test` / `jvm-dialect-test` / `jvm-lowering-test` | 82 / 23 / 22 passed, 0 failed |
| `jvm-fixtures` / `run-jvm-fixtures.js --self-test` | 243/243 run rows / 4,090/4,090 checks (560 manifest rows: 7 new JVM lowering and dialect fixtures since phase 3, all run by their own runners) |
| `run-jvm-e2e.js --self-test` | passes (203/203 unit cases; parser identical to `CheckPatterns.hpp` on 2,176 sources) |
| guards | shape access OK (1,076 classes); array access OK (811 classes, 118 array casts in 48 methods); `gen_shapes.py --check` OK; kernel boxing report written (a report, not a gate: 818 static box sites in the runtime jar, 9 of them the allow-listed helpers `ApplyArgs.boxJ/D/C` K3, `Closure.holdJ/D/C` U1, `Closure.wideJ/D/C` W3; the rest are generic paths, S1 shape `get(i)` 518 and RC base entries 216 among them, which the run-time census shows the tiers do not take outside the allow-list) |
| kernel ABI | G1 77/77, G2 83/83, workers 88/88, compiler 134/134 (the checked-in phase-2 census), 21 twin rows, 0 missing |
| E2E tier (`--tier e2e`, BOXES enforced by default) | **1,913 pass, 6 skip, 0 fail** (8:48 wall, the whole tier recompiled because `full` rebuilt the compiler); BOXES **33/33** within their bound, 32 at 0 boxes, `elm/KernelCallOverAppliedTest` 1 box (U1, `Closure.holdC`), within only because of the allow-list; `LiveHttpUpgradeGoneTest` passed |
| stress tier | **115/115** |
| `run-jar-output-tests` | 9/9 |
| `jvm-e2e-forbid` (tiers e2e + stress) | **2,028 pass, 6 skip, 0 fail** |
| `jvm-bootstrap` | **fixed point: M1 == M2 (14,603,523 bytes, md5 `b337c7b7…`), jar1 == jar2 == jar3 (33,244,787 bytes, md5 `32f271e4…`, the same jar as §6.1's)**; the JVM-hosted `make --output=.jar` == jar1. 20:11 wall: J1a 10:23 / 11,855 MiB (rerun: `full` rebuilt the JS-hosted compiler), J2 4:52 / 11,670 MiB, J2-jar 4:47 / 7,487 MiB. `jvm-bootstrap-smoke` is a separate target and was not rerun |

The six skips are the five `-- SKIP-JVM:` tests (three `eco-divergence` port tests, `HashIdentityTest`,
`HashIdentityGenericTest`) and the `-- JS-ONLY:` `PortProblemCharPayloadTest`, as at phases 2 and 3.

### 7.3 P8 (`List.sortWith`), repeated

`run-elm-bench.sh` with `PROGS=P8Sort`, three runs one after another on the idle machine (after the bootstrap,
under the heavy lock; 5 rounds each, N = 2,000 and 2N, 17.4 M comparator calls): **5.53, 5.64, 6.29 ns per call**,
5.9 B per call, checksum 340498615 every time. Against §4.5's 4.07 ns and §6.3's 7.15 ns: consistently slower than
§4.5, less than §6.3 measured.

A/B with each version's own runtime (the jars of §4.5's run, `/tmp/jvm4/p07/ra-final`, against §6.3's,
`/tmp/jvm4/final/ra`, each run with only its own jar on the class path so that its bundled `ListOps` is used;
alternating, 5 rounds; `/tmp/jvm4/closeout/p8/ab.txt`): §4.5's code 3.12–5.43 ns (median 3.86), the final code
5.15–7.05 ns (median 5.53). So the slowdown is real and in the code, about 1.7 ns per comparison.

Cause (read from `ListOps.sortWith` → `gt` → `apply2O`, confirmed with `-XX:+PrintInlining`): the sort stays on
`ListOps.sortWith`, whose comparator call is `apply2O`. In the final round `apply2O` became a full switch over both
heads' kinds (every `call_<x><y>_O` of R), and its bytecode grew from 215 to 373 bytes, past HotSpot's hot-method
inlining limit (`FreqInlineSize`, 325 bytes on x86-64). C2 now reports `apply2O (373 bytes) failed to inline: hot
method too big` at `gt`, where the old one was `inline (hot)`, so every comparison pays a real call and the
comparator's own body is no longer inlined into the sort loop. The fix is small (keep the hot path under the limit:
an Int/Int test first with the rest in a separate method, or one helper per first-head kind), but it changes the
runtime jar and with it every gate, so it is not done here; it belongs to the next change of `ListOps`. Other
callers of `apply2O` (`mapN`'s two-list stage) are affected the same way.

**Fixed (after the close-out, §7.5).** `apply2O` and its typed siblings `apply2J/D/C` now switch on the first head's
kind only and delegate to four private per-kind methods (`apply2O_J(f, long x, int kb, Cons b)`, `_D`, `_C`, `_O`)
that switch on the second head's kind; the comparator call sequence is unchanged (the same 64 `call_<x><y>_<r>`
calls in the same order, `kb` still read before the first head). Bytecode: `apply2O/J/D/C` 373 → 86 bytes each,
the per-kind helpers 74–78. `-XX:+PrintInlining` on P8 now shows C2's chain `gt` (23) → `apply2O` (86, inline
(hot)) → `apply2O_J` (78, inline (hot)) → the comparator's `call_JJ_O` (inline (hot)); no "hot method too big"
anywhere. P8, `run-elm-bench.sh` three runs: **4.63, 4.48, 4.89 ns per call** (5.9 B, checksum 340498615). A/B
with each build's own bundled runtime, alternating, 5 rounds (`/tmp/jvm4/p8fix/ab3.txt`): §4.5's code median
4.25 ns (2.79–4.77), the pre-fix final code 6.96 (4.65–8.07), the fixed code **3.95** (2.26–4.96): back to §4.5.
P1 9.14 ns / 24 B and P9 5.23 ns / 8.0 B (one run each, same checksums; neither goes through the changed code).

### 7.4 For the user

**Skips.** Five `-- SKIP-JVM:` tests (`eco-divergence/PortBytesLentTest`, `PortDirectBuildNamedTest`,
`PortDirectBuildNoCfiTest`: native heap behaviour; `eco-system/HashIdentityTest`, `HashIdentityGenericTest`:
hashes of the native default representation) and one `-- JS-ONLY:` test. Phase 4 added none.

**Documented differences from native** (design_docs/theory/backend/jvm-backend.md, "Documented differences"):
the phase-2/3 table, plus one from phase 4: a JVM program may still box an Int, Float or Char for four causes
with no typed form on the JVM (W1 wide layouts and functions, W3 closure stages over 8 parameters, U1
under-application through a typed entry, K3 kernel callbacks of 3+ arguments); natively the `-- BOXES:` bound is
absolute, on the JVM the runner does not count these, and KernelCallOverAppliedTest passes only through U1.

**Not done / open.**

- P8 timing: fixed after the close-out (§7.3, §7.5): `ListOps.apply2O` split under C2's inlining limit; P8 is back to §4.5's speed.
- The removal routes of U1, K3 and W3 (box-allowlist.md §1) are recorded, not built.
- `eco-system/LiveHttpUpgradeGoneTest`: a 200 ms margin a cold, loaded JVM sometimes misses (evidence in
  `/tmp/jvm4/flake/`); it passed in this run; awaiting the user's decision, the test is unchanged.
- Phase-2 leftovers: `eco make --output=x.jar` not verified on a full-bootstrap `eco`; no install/CPack rule puts
  `eco-runtime.jar` at `lib/eco-runtime/jvm/`.
- No CDS or AOT-cache archive is shipped (G7, noted for later).

### 7.5 Addendum: the P8 fix (2026-12-13, after the close-out)

Change (runtime only; `eco-jvmc` untouched, md5 still `36fc713681020ecfd473eecd199b6c23`; no generated-code
contract changed: eco-jvmc references only `ListOps.foldl/foldr/sortWith/td`, and the kernel's `List.sortWith`
calls the unchanged public `apply2O`). Every new method is private. Pure splits, each checked to make the same
calls in the same order as before:

| Method | Before | After |
|---|---:|---:|
| `ListOps.apply2O` / `apply2J` / `apply2D` / `apply2C` | 373 each | 86 each, plus 4 per-kind helpers each (`apply2<r>_<x>`, 74–78) |
| `ListOps.applyStaged` (per element of a 3+-list `mapN`) | 402 | 210, plus `lastStage1` 86, `lastStage2` 90 |
| `Pap.call_O_J` / `call_O_D` / `call_O_C` | 565 each | 208 each, plus `one<x>_O_<r>` 85–91 |
| `Pap.call_OO_J` / `call_OO_D` / `call_OO_C` | 509 each | 88 each, plus `sat<x>_OO_<r>` 101–107 |

Still over 325 bytes in `ListOps`/`JsArray`/`KSlot`/`Pap`/`Closure` and left alone: `ListOps.map` 470,
`indexedMap` 538, `mapN` 527, `sortWith` 437 (each the per-list driver loop, not a per-element callee; their
callees are inlined into them); `Closure.<clinit>` 552 (once); `KSlot.map2By` 1,363 (once per Json `map2`,
called from the 1,103-byte recursive `Decoders.runDecoder`) and `KSlot.applyTo2` 390 (once per `update`
message). `JsArray` has none. Other runtime/kernel methods over the limit (regex compiler, Json parser,
`Printer`, `Structural.cmp` 593, `Families.*`) are outside this change.

Runtime jar **`fbb0a0d2227c40a4fe51091f64e3818b`** (was `e1fd272c…`). Gates, each once
(`/tmp/jvm4/p8fix/gates/`):

| Gate | Result |
|---|---|
| `jvm-selftest` | 50/50 programs, every one 0 failures |
| guards | shape access OK (1,076 classes); array access OK (811 classes, 118 array casts in 48 methods) |
| kernel ABI | G1 77/77, 21 twin rows, 0 missing |
| `run-jvm-fixtures.js` | 243/243 |
| E2E tier (BOXES enforced) | **1,913 pass, 6 skip, 0 fail**; BOXES 33/33 (KernelCallOverAppliedTest within by U1); `LiveHttpUpgradeGoneTest` passed |
| stress tier | **115/115** |
| `run-jar-output-tests` | 9/9 |
| `jvm-e2e-forbid` | **2,028 pass, 6 skip, 0 fail** (no box outside the allow-list) |
| `jvm-bootstrap` | **fixed point: M1 == M2 (14,603,523 bytes, md5 `b337c7b7…`, unchanged), jar1 == jar2 == jar3 (33,248,485 bytes, md5 `11dbb36bb25e8a4648f2f544fe0d8be8`; +3,698 bytes: the bundled runtime)**; the JVM-hosted `make --output=.jar` == jar1. 9:32 wall: J2 4:40.13 / 7,685 MiB, J2-jar 4:41.79 / 7,443 MiB (J1a not rerun: M1 unchanged) |

