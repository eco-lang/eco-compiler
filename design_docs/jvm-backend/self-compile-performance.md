# Why the JVM-hosted self-compile is slower than native (measured 2026-12-13)

Measurement only, nothing in the tree was changed. All raw outputs are under `/tmp/jvm4/why/`
(`runs/<name>/`: `time.txt`, `threads.txt`, `gc.log`, `rec.jfr`, JFR text dumps, `pmp.txt`).

## Headline

The JVM-hosted cold self-compile spends about 70% of its wall time copying strings in the lexer.
`Compiler.Lexer.Primitives.unsafeIndex str i = String.uncons (String.dropLeft i str)` is O(1) on
native and O(n) on the JVM. Native shares String slices longer than 128 units (a UTF-8 view,
`StringOps.cpp:430-470`, `string_tiny_slice_limit`), and `EcoUnconsFusion` reads the character
inline. On the JVM, `eco.kernel.elm.String.slice` and `uncons` call `java.lang.String.substring`,
which copies the rest of the source file twice for every character the lexer reads.

- That makes 2.6 TB of the JVM's 2.76 TB allocation (the rest is about 154 GB).
- It takes about 198 s of the 284 s wall.

Without it, the JVM run would be about 86 s against native's 63 s, a factor of about 1.4. A warm
compile, which does no parsing, shows the same factor: 52.6 s against 40.8 s, 1.29x.

Two causes are not large:
- GC: pauses take 5.3 s on the JVM against 4.0 s natively, and switching to ParallelGC saved 8 s.
- JIT: compilation uses about 54 s of CPU, but on other cores, off the critical path. Only 1.25% of
  samples are in the interpreter.

## 1. Like-for-like baseline

Both runs use the same inputs:
- a fresh project made the same way as `jvm-bootstrap.sh fresh_project`, with `compiler/src`
  symlinked;
- a fresh `ECO_HOME` seeded from `~/.eco/0.2.0`, with every package's `artifacts.dat` and
  `typed-artifacts.dat` deleted, so packages are compiled from source too;
- the same `make --optimize --kernel-package eco/compiler --local-package …` line as Stage 7a.

Both are front end only: Elm source to an MLIR bytecode file, with no LLVM lowering and no link
(Stage 7a stops at `eco-compiler-boot.mlir`, and J2 stops at `eco-compiler-jvm-2.mlir`). The JVM
output was byte-identical to the tree's M2 (`cmp`).

| | native (`eco`, default profile) | JVM (jar1, J2 command, G1) |
|---|---|---|
| wall | **63.1 s** | **284.5 s** (4:44; 4:40 in the tree's timing-j2) |
| user / sys | 97.9 s / 4.4 s | 369.1 s / 6.7 s |
| CPU utilisation (user+sys)/wall | 1.61 | 1.32 |
| peak RSS | 7.3 GB | 11.3 GB (ParallelGC run: 7.7 GB) |
| mutator thread CPU | 61.6 s (thread `eco`) | 276.9 s (thread `eco-main`) |
| GC threads CPU | 40.2 s (mark 20.8, tenure 8.8, cmark 7.4, minor 3.2) | 37.1 s (G1 workers 33.0, concurrent 4.1) |
| JIT threads CPU | none | 53.9 s (C2 about 48, C1 about 6) |
| GC pause (stopped mutator) | 4.0 s (minor 3.85 s ×1,755, major 0.19 s ×8) | 5.3 s (1,866 young, 4 remark/cleanup); safepoints 5.4 s in total |
| allocation | about 157 GB in the nursery (149 GB reclaimed + 8.4 GB promoted; the "Bytes allocated 35.8 GB / 290 M objects" counter covers runtime-path allocations only) | **2,756 GB** (GC log heap deltas; JFR sample weights agree at 2,731 GB) |
| output | 15.4 MB MLIR | 14.6 MB MLIR (JVM profile) |

- **Threads.** Both run one mutator thread. Native does not compile modules in parallel: the `eco`
  thread's 61.6 s takes up 98% of the wall. Native's extra cores go to its parallel/concurrent GC
  (8 minor-GC workers, 11 markers). The JVM's extra cores go to C1/C2 and G1 workers. Neither host
  runs Elm code on scheduler worker threads.
- **Native binary.** The only native compiler present was `/tmp/jvm2/driver/bk/bin/eco` (unified,
  built 2026-12-12 17:23 from the JS-emitted MLIR, `build` preset with GC stats, md5 f00e487c1f4b…).
  `build/compiler/build-kernel/bin` is empty. It compiled today's `compiler/src`. Its 63 s matches the
  remembered 1:06-1:11, which used warm packages and an older binary.
- **Runs used.** The JVM figures come from run `jvm1` (no JFR). Run `jvm3` (JFR, 5:08, mutator
  300.6 s) was used only for proportions.

## 2. Where the JVM time goes

### Phase timeline (JFR, 30 s buckets, share of `eco-main` samples)

| wall | lexer (`unsafeIndex` on stack) | type checker | mono |
|---|---|---|---|
| 0-30 s | 85% | 5% | 0 |
| 30-210 s | 96-98% | 0 | 0 |
| 210-240 s | 47% | 38% | 0 |
| 240-270 s | 0 | 52% | 40% |
| 270-308 s | 0 | 21% | 79% |

Weighted by wall time, the lexer takes about 215 of the 308 s in that JFR run, about 198 s at
jvm1's 284 s.

### Phase split of the mutator, both hosts

| phase | native (gdb samples, 57 over the run) | JVM (JFR) |
|---|---|---|
| parse/lex | about 1 s (1 sample) | about 203 s (198 in `unsafeIndex`, 5 elsewhere) |
| type check | about 22 s | about 32 s |
| monomorphize (solver, IR.Mono interning) | about 20 s | about 32 s |
| MLIR generation and bytecode writer | about 8 s | about 8 s |
| other (canonicalise, typed opt, PreMono…) | about 11 s | about 9 s |

The native column comes from 57 gdb samples, so each figure is roughly ±3 s. The JVM non-lexer
figures use about 10.5 ms per sample: 8,201 samples in about 86 s.

### Top hot methods in the whole cold run (JFR leaf frame, 22,278 samples)

| share | method |
|---|---|
| 28.4% | `java.lang.String.substring` (under `String.uncons` and `String.slice`, from `unsafeIndex`) |
| 18.9% | `eco.runtime.shape.Families.custom` (all under `String.uncons` ← `unsafeIndex`, the `Just (c, rest)`; the time probably belongs to the huge substring allocations just before it) |
| 13.2% | `java.lang.StringUTF16.compress`: compiler sources with non-Latin-1 characters are UTF-16 Strings, so each substring also scans to try to compress |
| 3.2% | `Arrays.copyOfRange(byte[])` |
| 2.4% | `Array_getHelp` (persistent Array: type checker) |
| 2.1% | `JsArrays.length` (pattern `switch` on the array class: probably the first touch of a cold array) |
| 2.1% | `ValueHash.stringRaw` |
| 1.6% | `Structural.equal` |
| 1.5% | `ValueHash$Hasher.boxed` |
| 1.1% | `Rt.getTag` |
| … | `Hasher.slot` 1.0, `Structural.shallowEqual` 1.0, `readPointCellS` 0.9, `Structural.pushSlot` 0.8, `Pap.call1` 0.7, `Array_setHelp` 0.5 |

Callers of `unsafeIndex`, by CPU:

| share | caller |
|---|---|
| 29% | `Parse.Space.eat` |
| 20% | `Identifier.getInnerWidth` |
| 17% | `Space.eatMultiCommentHelp` |
| 34% | the rest of the lexer: `getLowerWidth`, `getUpperWidth`, `Parse.String`, `Parse.Kernel.chompChunks`, keyword lambdas |

### Outside the lexer (8,201 samples, about 86 s)

Leaf frames by area:

| share | area |
|---|---|
| 51% | generated program code |
| 13.6% | `eco.kernel.eco.ValueHash` |
| 9.7% | `eco.runtime.Structural` |
| 6.8% | `eco.runtime.JsArrays` |
| 3.4% | `eco.runtime.Rt` |
| 3.3% | runtime shapes |
| 3.2% | JDK `java.lang` |
| 2.0% | `Pap` |
| 1.7% | `eco.program.fn.*` closure classes |
| 0.8% | `ListOps` |
| 0.5% | Bytes |

By innermost program function:

| share | functions |
|---|---|
| 14.3% | `Compiler.IR.Mono` (`hashChild` → ValueHash) |
| 13.8% | `Array.getHelp` |
| 8.8% | `Kv.getHelp` |
| 6.2% | lambdas |
| 5.4% | `Monomorphize.Solver` |
| 4.2% | `Type.State` |
| 3.2% | `Interned.intern` |
| 3.2% | `Array.setHelp` |
| 2.9% | `Dict.balance` |

### GC

GC is not where the time goes:
- G1 paused 5.33 s for young collections, 20 ms for remark and 0.3 ms for cleanup; concurrent mark
  took 1.4 s over 4 cycles. That is 1.9% of wall.
- The allocation rate is about 10 GB/s, almost all short-lived `byte[]` from the lexer.
- About 2.4 GB is old at the end.
- `-XX:+UseParallelGC` (run `jvm4`): 4:36 wall against 4:44, 4.4 s of pauses (765 young, 4 full),
  peak RSS 7.7 GB. That is about 3%, within run-to-run noise.

No bigger-young-generation run was made, because pause time is only about 2%.

### JIT

From `-XX:+CITime` (jvm1):
- 26,483 compilations took 58.7 s of compiler-thread time: C1 5.8 s, C2 52.6 s.
- By tier: Tier 3 (C1 with profiling) 17,058 methods; Tier 2 2,656; Tier 1 271; Tier 4 (C2) only
  6,404 methods plus 37 OSR.
- 69 ms went to bailed-out compilations. Nothing was invalidated.
- nmethods take 108 MB of the 240 MB code cache.

Leaf frame type in JFR:
- 67.8% inlined, 30.9% compiled, **1.25% interpreted** (about 3.5 s, at the start and in the last
  minute, when new mono/MLIR code runs).

Of the 59,303 generated program methods (bytecode size):

| methods | size |
|---|---|
| 17 | at least 8,000 bytes (compiled only because of `-XX:-DontCompileHugeMethods`; the largest is `Mlir_Bytecode_AttrType_encodeEntry`, about 22.9 KB) |
| 4,951 | 325-7,999 bytes, beyond C2's hot-inline limit |
| 23,618 | 35-324 bytes |
| 30,717 | under 35 bytes |

Runtime methods over 325 bytes that are hot:
- `Structural.shallowEqual` (938 bytes)
- `Structural.cmp` (592)
- `Rt` `hashCode` (551)

### Class loading

- 11,312 classes are loaded in the self-compile (1,236 from CDS): 8,434 within the first 10 s,
  2,523 after 60 s.
- Switching verification off (`-XX:-BytecodeVerificationRemote`, short workload, which loads 10,042
  classes): 14.12 s against 14.21 s and 14.33 s with verification on. So verification is at most
  about 0.2 s.
- Class loading as a whole could not be timed (see "Not measured").

## 3. Native against JVM on the same axes

| axis | native | JVM | ratio |
|---|---|---|---|
| mutator CPU | 61.6 s | 276.9 s | 4.5x |
| mutator CPU without the lexer's string copying | about 60 s | about 79-86 s | about 1.4x |
| allocated bytes | about 157 GB | 2,756 GB, of which about 154 GB is not lexer copies | 17.5x, or about 1.0x without the lexer |
| GC pause time | 4.0 s (6.3% of wall) | 5.3 s (1.9%) | |
| GC CPU on other threads | 40 s | 37 s | |
| mutator threads | 1 | 1 | |
| warm compile (artifacts present: deserialisation, mono, MLIR) | 40.8 s wall, 39.7 s mutator CPU, 11.6/80 GB | 52.6 s wall, 50.0 s mutator CPU, 45.6 s JIT CPU | 1.29x |

Object counts are not comparable: native's counter covers the runtime path only, and JFR samples
weigh bytes. Compact object headers are on by default in JDK 27, so the header overhead is 8 bytes.
Excluding the lexer, the two hosts allocate the same volume.

## 4. Attribution of the JVM's extra 221 s

| cause | size | kind |
|---|---|---|
| Lexer `unsafeIndex` = `uncons (dropLeft i s)` copies the remaining source twice per character (`substring` in `String.slice` and `String.uncons`, plus the UTF-16 compress scan) | **about 198 s of wall**; 63% of samples (wall-weighted 70%); 2.6 TB of allocation | **fixable in our runtime/lowering**. Native avoids it through String slice views (kernel and span ops) and `EcoUnconsFusion`. Neither exists on the JVM. Turning on `spanIntrinsics` alone would not fix it on the JVM. |
| Type checker slower | about 10 s (about 32 against 22) | mostly inherent: persistent-Array trie walks (`Array_getHelp`/`setHelp`, `JsArrays.length`), likely memory-bound; partly `arrayTemplates`/span JsArray ops off |
| Mono slower | about 12 s (about 32 against 20) | **JVM profile**: `hashIntrinsic`/`hashedSpine` off, so `IR.Mono.hashChild` → generic `ValueHash` walker (5.6% of cold samples ≈ 13 s; 19% of warm samples) |
| Structural equality/compare not inlined (`shallowEqual` 938 B, `cmp` 592 B > `FreqInlineSize` 325) | 4.1% of samples ≈ 10 s, spread over type and mono (not additive with the rows above) | fixable in the runtime: split the fast paths |
| GC pauses | +1.3 s (5.3 s against 4.0 s) | inherent; not worth tuning (ParallelGC saved ≤3%) |
| Interpreter / JIT warm-up | interpreter about 3.5 s; Tier-3 time not measurable; 54 s of compile CPU on spare cores | inherent, and larger in short runs (warm compile: 45.6 s of JIT CPU in 52.6 s) |
| Class verification | ≤0.2 s | inherent, negligible |

### Most valuable fixes (none implemented)

1. **Make `String.uncons (String.dropLeft i s)` and long `String.slice` O(1) on the JVM.** This saves
   about 195 s, taking the cold self-compile from about 4:44 to about 1:30, and cuts allocation from
   2.76 TB to about 0.15 TB. Three possible routes:
   - JVM String slice views for slices over 128 units, as native does (HEAP_025/D4; this touches the
     JVM String representation, D4);
   - port `EcoUnconsFusion` into eco-jvmc, together with an index read that does not materialise the
     rest String;
   - give the lexer a char-at kernel instead of `uncons ∘ dropLeft`. This changes compiler source, so
     it changes every backend.
2. **Enable `hashIntrinsic`/`hashedSpine` in the JVM profile** (typed `eco.hash.mix` chain), or make
   `ValueHash` cheaper. This saves up to about 13 s cold and about 10 s warm.
3. **Split `Structural.equal`/`shallowEqual`/`cmp` into an inlinable fast path** (identity, same
   class, Long/String) plus a cold slow path. These are 4.1% of samples (about 10 s); about half of
   that is a realistic gain.
4. **JIT warm-up for short compiles**, for example a JDK AOT cache with a training run. This is
   untested. In the cold run it is worth only a few seconds; for warm or small builds JIT CPU is
   comparable to mutator CPU.

## Disabled front-end optimisations: upper bounds

Static counts, from the compiler's own MLIR (`ecoc --emit=mlir`, text in
`/tmp/jvm4/why/mlir/{native,jvmprof}.txt`; native default config against the tree's JVM-profile
M2):

| construct | native default | JVM profile |
|---|---|---|
| functions | 57,607 | 59,436 |
| multi-result (`-> (a, b)`) functions | 1,036 (1,053 `$sret` names, 630 distinct base names) | 0 |
| `eco.make.tuple2` / `tuple3` / `custom` (SSA aggregates, aggPromote) | 3,542 / 928 / 305 | 1 / 1 / 1 |
| `eco.construct.custom` / `tuple2` / `tuple3` | 45,157 / 13,031 / 2,147 | 61,071 / 15,021 / 2,562 |
| `eco.span.*` ops / `eco.string.shape` | 44,750 / 8,987 | 171 / 3 |
| `eco.untag` / `tag_word` / `is_word` (repr switches) | 4,534 / 3,847 / 3,755 | 1 / 2 / 1 |

Dynamic upper bounds (cold self-compile, JFR):

### 1. sret, multi-result returns and aggPromote

Outside the lexer the JVM allocates 154 GB. Of that:

| GB | objects |
|---|---|
| 11.7 | Tuple2 |
| 1.5 | Tuple3 |
| 16.7 | Custom with 1-3 slots |
| 19.7 | Custom with 4 or more slots |
| 6.0 | Record with 4 or more fields |
| 34.1 | `Object[]` |
| 39.4 | `byte[]`/String |
| 7.2 | Cons |
| 5.9 | closures |
| 5.7 | Pap |

Tuple, Custom and Record objects allocated in a function that native compiles with a `$sret` twin
(matched by name, innermost program frame): **12.3 GB**, that is 8% of non-lexer allocation, at
about 16-24 bytes each:

| GB | kind |
|---|---|
| 7.2 | Tuple2 |
| 0.6 | Tuple3 |
| 2.6 | Custom |
| 1.8 | Record |

The top sites are `Type.UnionFind.getS` 1.2 GB, `IORef.newPointCellS` 0.9 GB, `TypeIntern.internRow`
and `internType` 0.55 GB each, and `PreMono.rewriteCanType` 0.54 GB.

That figure is an upper bound: it includes everything those functions allocate, not only the
returned tuple. JFR stacks cannot show whether the caller destructures the object at once.

The time bound is small: bump allocation of those objects plus their share of young-GC work, a few
seconds at most.

Does C2 already remove them? Unresolved. On the short workload (HashTypedTest, cold), with and
without `-XX:-DoEscapeAnalysis`:
- Wall: 15.24 s against 15.31 s.
- GC-log allocation: 99.0 GB against 99.4 GB, dominated by lexer copies.
- Non-lexer JFR family bytes moved both ways by more than the plausible effect (Tuple2 0.27 GB
  against 0.51 GB, Record4+ 0.94 GB against 0.23 GB), so JFR sampling noise is too large to tell at
  that volume.

### 2. spanIntrinsics and arrayTemplates

Shares of all samples:
- **String kernel and JDK String code: 45.3%**. All but 1.1% of it is the lexer issue above, which
  native avoids through views and uncons fusion, not through the profile flag.
- JsArray kernel 0.15%, `eco.runtime.JsArrays` 2.5%, `ListOps`/`ListBuilder` 0.6%.
- Program `Array_*` (persistent Array helpers whose JsArray calls are span ops natively) 4.2%.
- Inside a callback called from a ListOps/JsArrays/JsArray/List/String kernel loop: 5.5% inclusive.
  This is the callee bodies; a template with a named callee would save only the call overhead.

Inlining at closure call sites (`-XX:+PrintInlining`, short workload; there were only a few C2
compiles of kernel loops):
- Of 316 closure-call sites in C2 compiles, 37 were inlined.
- The rest: "no static binding" 138, "callee is too large" 61, "callee uses too much stack" 32,
  "virtual call" 21, "too big" 13.
- At sites whose caller is a kernel or runtime loop (`JsArray.push`/`unsafeSet`/`indexedElemO`/
  `foldl`, `ListBuilder`, `JsArrays.Builder.bind`), 1 of 32 was inlined; 2 were reported as
  "virtual call".

JDK 27 no longer prints "megamorphic"; "virtual call" in C2 is the polymorphic-profile case.

Upper bound for `arrayTemplates` plus `spanIntrinsics` outside the lexer: about 8% of samples
(JsArrays + `Array_*` leaf + ListOps), about 7 s. The realistic gain is a fraction of that.

### 3. bytesFusion

- Cold: `eco.kernel.elm.bytes`/`Bytes` 0.28% of samples, `Bytes_encode`/`decode` program code
  0.22%, and 0.01% of allocation.
- Warm (`.ecot`/`.dat` reads): 1.2% of samples (1.4% with program `Bytes_*` code) and 0.9% of
  allocation.

So the upper bound is about 0.5 s cold and 0.7 s warm.

### Not in the brief, but the largest disabled one

`hashIntrinsic`/`hashedSpine` off sends hash-consing through the `ValueHash` walker:
- 5.6% of cold samples, about 13 s;
- 19.3% of warm samples, about 10 s.

## Not measured

- **C1 Tier-3 against C2 time on the mutator.** JFR's frame type does not separate them. 17,058
  methods ran at Tier 3 and only 6,404 reached C2, but the cost of running profiled C1 code was not
  sized.
- **Class-loading and linking time.** `-Xlog:init` printed nothing; `jcmd PerfCounter.print` could
  not attach to the `env -i` process; JFR has no ClassLoad events under `profile`. Only verification
  was sized (≤0.2 s).
- **Escape analysis.** Its effect on the full self-compile was not measured, and the short-workload
  test was inconclusive (see above). Whether returned tuples are destructured at once by their
  caller also could not be read from JFR stacks.
- **Native per-function profile.** perf is unavailable; there are only 57 gdb samples, so the native
  phase split is accurate to about ±3 s. Native's runtime-path allocation counter undercounts inline
  allocation, so native totals come from nursery reclaimed + promoted bytes.
- **Cache misses and memory bandwidth.** The hot `JsArrays.length`/`Array_getHelp` frames are
  probably cache misses, but this could not be confirmed without perf.
- **JFR sample density.** JFR samples only Java-state frames. In the lexer phase it drew about 55-75
  samples/s against about 90 later, consistent with time in VM allocation paths. Sample-to-seconds
  conversions therefore use wall-time buckets for the lexer and the non-lexer calibration (about
  10.5 ms per sample) for the rest.
- **Run-to-run noise.** Each configuration ran once, except for the short-workload controls.

## Method and commands

Scripts are in `/tmp/jvm4/why/bin/`. Each self-compile ran under `flock /tmp/jvm2/heavy.lock`, one
at a time.

| script | what it does |
|---|---|
| `fresh.sh` | `fresh_project` equivalent; `registry.dat` touched |
| `run.sh` | `env -i` + `/usr/bin/time -v` + `tsample.py`, a per-thread `/proc` CPU sampler (summed by `group.py`) |
| `jrun.sh` | the J2 java line (`--enable-native-access=ALL-UNNAMED` was dropped on 2026-12-15, plans/jvm-pure-java-kernels.md): `-Xmx14g -Xss16m -XX:-DontCompileHugeMethods -cp eco-compiler.jar eco.program.Main make --optimize --kernel-package eco/compiler --local-package eco/kernel=/work/eco-kernel-cpp --local-package eco/system=/work/system-kernel-cpp --config=test/jvm/eco-jvm-profile.json --output=… src/Terminal/Main.elm`; the jar is a copy of `build/compiler/build-jvm/bin/eco-compiler.jar` (md5 11dbb36b…) |

Runs:

| run | wall | what it was |
|---|---|---|
| `nat1` | 1:03 | native: `/tmp/jvm2/driver/bk/bin/eco make --optimize --kernel-package eco/compiler --local-package eco/kernel=… --local-package eco/system=… --output=… src/Terminal/Main.elm`; GC stats print at exit (`build` preset) |
| `nat2` | | native under `pmp.sh`: gdb `thread apply all bt 25` about every 2 s, 57 samples |
| `jvm1` | 4:44 | `-Xlog:gc*:file=… -Xlog:safepoint:file=… -XX:+CITime` |
| `jvm2` | 5:06 | JFR attempt, lost: the program ends with `Runtime.halt`, so JFR never dumps. Gave the class+load count. |
| `jvm3` | 5:08 | JFR `settings=profile`, with a scratch `eco/runtime/EcoMain.class` (`halt` → `System.exit`) first on the classpath, so the recording is written. Analysed with `jfr view hot-methods`, `jfr print --events jdk.ExecutionSample/jdk.ObjectAllocationSample --stack-depth 64` and `jfr print --json` (frame types), parsed by `es.py`, `incl.py`, `cat.py`, `allocfam.py` |
| `jvm4` | 4:36 | `-XX:+UseParallelGC` |
| `jvm5warm` | 0:52.6 | warm rerun in jvm3's project, with JFR |
| `nat3warm` | 0:40.8 | warm native rerun in nat1's project |

Short workload: the JVM compiler compiles `test/eco-system/src/HashTypedTest.elm` cold (`short.sh`):
- default
- `-XX:-DoEscapeAnalysis`
- `-XX:+UnlockDiagnosticVMOptions -XX:+PrintCompilation -XX:+PrintInlining`
- `-XX:-BytecodeVerificationRemote`, with verification-on controls

Static MLIR counts: `ecoc --emit=mlir` on nat1's output and on the tree's M2.

## After phase 5 (measured 2026-12-13)

The same method, scripts and command lines, rerun on the phase-5 tree twice. Unless a number is
labelled "first run", it is from the **final run**.
- **First run** (`/tmp/jvm5/p10/why/`): compiler jar `a68a6809…`, runtime `7bcd05d9…`, `eco-jvmc`
  `14779f0d…`. The JVM profile had `hashIntrinsic`, `hashedSpine`, `arrayTemplates` and
  `stringTemplates` on.
- **Final run** (`/tmp/jvm5/regate/why/`; runs `jvm1a`-`jvm1c`, `jvm3`, `jvm5warm`, `nat1`, `nat3warm`):
  the final `jvm-bootstrap`'s jar `ee1dd36a…` (33,832,256 bytes), runtime `8bb2582d…` and `eco-jvmc`
  `00347f9b…`. Since the first run, `valueEqTypes` is on (generated `Eq.eq$<id>` methods), and the
  String library has a vectorisable `indexOf`, composed rope hashes, hash-based inequality, native's
  append hash policy and a short compare fast path.

The Elm Strings are `EStr`/`ERope`, and `eco-jvmc` fuses uncons. The full report is
`phase5-report.md` §3.

| | phase 4 JVM | first run | **final run** (median of 3) | native, same day |
|---|---:|---:|---:|---:|
| wall, cold | 284.5 s | 76.8 s | **74.2 s** (73.1–76.6) | 63.5 s |
| mutator CPU | 276.9 s | 73.2 s | 70.3 s | 62.2 s |
| allocation | 2,756 GB | ≈ 107 GB | ≈ 106 GB | ≈ 157 GB |
| GC pauses | 5.3 s | 2.35 s | 2.31 s | 4.0 s (first run) |
| JIT CPU | 53.9 s | 64.5 s | 68.8 s | none |
| peak RSS | 11.3 GB | 12.4 GB | 10.3 GB (10.0–12.1) | 7.4 GB |
| warm compile | 52.6 s | 45.2 s | 43.7 s | 40.8 s |

The JVM is now **1.17x native cold and 1.07x warm**, down from 4.5x and 1.29x in phase 4.

The lexer's `unsafeIndex` is one `String.charFrom` call and allocates nothing. Parsing takes about
1.6 s, against 203 s before.

Phase split (JFR, 10.69 ms per sample):

| phase | phase 4 JVM | first run | final run | native |
|---|---:|---:|---:|---:|
| parse/lex | 203 s | ≈ 1.6 s | ≈ 1.6 s | ≈ 1 s |
| type check | 32 s | ≈ 26 s | ≈ 24 s | ≈ 22 s |
| mono | 32 s | ≈ 28 s | ≈ 28 s | ≈ 20 s |
| MLIR | 8 s | ≈ 9.5 s | ≈ 10 s | ≈ 8 s |

What remains, as inclusive shares of samples (final run; first run in brackets):
- **The persistent `Array`** (`Array_getHelp`/`setHelp`): 20.8%, about 14.6 s [20.0%].
  `JsArrays.length` alone is 7% of leaf samples.
- **Closure calls under kernel/runtime loops**, including the callee bodies: 14.3% [15.0% by the same
  rule].
- **Strings**: 13.0%, about 9.1 s [9.9%, 7.1 s].
  - `Rt.stringCompare` in String-keyed `Dict`s: 8.4%, about 5.9 s [7.4%, 5.3 s]. It grew, because the
    short compare fast path (a per-unit loop for keys of up to 12 units) is slower than the
    vectorised compare it replaced (`phase5-report.md` §4.6, §9.2).
  - `Rt.stringEq`: 2.2%, 1.6 s [1.2%]. Typed equality now calls it directly.
  - `append`/`concat`/`join`: 2.1%, 1.45 s [1.0%].
- **Structural equality**: 7.1%, about 5.0 s [9.3%, 6.7 s]. `Structural` is 5.4% and the generated
  `Eq.eq$` methods 2.2%. The largest remaining caller, one `Data.HashMap` `Kv_getHelp` specialisation
  (about 1.8 s), still goes through `Structural`.
- **Hashing**: 7.9%, about 5.6 s [7.8%]; phase 4 spent 13 s.
- **Interpreter**: 4.3%, about 3 s.

**The append hash policy** (native's: when `++` meets a long part with no cached hash, hash that part)
costs the self-compile about 0.8 s, about 1% of mutator time. CRC samples reached from
`append`/`concat`/`join` add up to 0.77 s; the compose helpers, inclusive, to 0.84 s. CRC from hashing
proper is 0.15 s. In the first run, all CRC came from hashing (0.19 s) and none from append. The cold wall
did not rise.

GC is no longer a factor: about 47 young collections, against 1,866 in phase 4. JIT compilation (68.8 s of
CPU, on other cores) exceeds the mutator on the warm compile (47.0 against 41.2 s).
