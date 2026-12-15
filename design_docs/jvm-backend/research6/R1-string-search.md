# R1: string search (`contains`, `indexes`) and `string-eq-prefix` on the JVM

Research agent R1, 2026-12-14. Research only: no product code, test, plan or invariant was changed.
Harnesses, the prototype patch and every raw timing quoted here are in `R1-method/` beside this file
(`harness/`, `data/`, `EStrs-view-search.diff`); scratch work was under `/tmp/jvm6/R1/`.

## Summary

On the final tree the six search workloads run 1.6 to 3.8 times slower on the JVM than natively, and
`string-eq-prefix` runs faster on the JVM (0.81x). Profiles show that 97 to 99% of the JVM time is in
the search kernel, `EStrs.indexOf`. The Elm loop, the result lists, allocation and JIT warm-up together
account for less than 3%.

The kernel is slower than native's for two reasons:

- **The scan rate.** Native tests 64 positions per step with AVX2 compares of the needle's first and
  last units, reaching 56 bytes/ns. The JVM's filter is a branch-free `min` over `b[k] ^ u` that C2
  vectorises in **int** lanes. Every byte is widened to 32 bits first, so it reaches only 24 bytes/ns
  on byte-form text.
- **Candidate handling.** When the JVM's filter fires on a block, it re-filters 16 sub-blocks, walks
  one of them scalar and resets the block size. That costs about 195 ns per firing block, against
  about 43 ns per candidate natively. Native jumps straight to each candidate with `ctz` on the
  compare mask.

The best route is the JDK's own `String.indexOf(int)` intrinsic, a memchr that reaches 59 bytes/ns.
It needs a cached `java.lang.String` copy ("view") of a haystack that is searched more than once,
the policy native already uses for ropes (M1). The kernel filters on the needle's rarest unit and
verifies with `regionEq`. I prototyped it as a patched `EStrs` on the classpath of the real benchmark
program (no other change).

| workload | native ms | JVM ms now (steady) | JVM ms with the view | ratio now → with the view |
|---|---:|---:|---:|---:|
| string-search-contains-flat | 76 | 181 | 45 | 2.38 → **0.59** |
| string-search-contains-utf8 | 73 | 289 | 75 | 3.96 → **1.03** |
| string-search-contains-rope | 124 | 271 | 70 | 2.19 → **0.56** |
| string-search-indexes-flat | 101 | 177 | 57 | 1.75 → **0.56** |
| string-search-indexes-utf8 | 110 | 278 | 99 | 2.53 → **0.90** |
| string-search-indexes-rope | 59 | 153 | 55 | 2.59 → **0.93** |
| string-search-split-flat / -utf8 / -rope | 67 / 131 / 82 | 129 / 329 / 206 | 50 / 147 / 95 | → 0.75 / 1.12 / 1.16 |
| string-search-rope-tiny-leaves | 53 | 207 | 70 | 3.91 → 1.32 |
| string-html-scan | 88 | 108 | 101 | 1.23 → 1.15 |

Every row passed its self-check, and the default warm-up (3/11) gave the same figures within 5%.
A randomized differential test (43,200 checks against a naive search, byte and char forms,
surrogates, the fallback path) passed.

The other routes the brief named do not help:

- The Vector API matches native only in isolation. It needs a launch flag that a jar manifest cannot
  carry, prints a warning on stderr at every start, costs 63 ms on its first cold call, and halves
  its speed when the JIT profile is mixed.
- JDK 27's `String.indexOf(String)` is slower than the current kernel (91 µs/MiB, and 765 µs/MiB for a
  needle with a frequent first unit).
- SWAR, the mask-plus-`Arrays.mismatch` trick, a pure-Java first+last filter and a one-pass `indexes`
  were all slower than today's kernel.

The current kernel also has a pathological case: a needle whose first and last units are both
frequent runs at 720-940 µs/MiB, 17-20x its normal rate. A pure-Java first+last pair filter (106
µs/MiB) is the fix, and also the fallback the view path needs.

## 1. Workloads and method

`examples/benchmarks/src/StringSearch.elm` builds one haystack of 256 chunks of 4,096 units
(1,048,576 units). Each chunk is 4,080 units of `abcdefgh` repeated, then `|`, six digits, `|`, then
`<b>x</b>` when `i mod 7 == 3` and `ooooooo.` otherwise. The haystack is built once per timed run,
then searched `size` times (rounds). Building it costs 0-4 ms per run on both backends (measured at
size 1), under 2% of each run.

| form | how it is built | native representation | JVM representation |
|---|---|---|---|
| flat | `String.map` over the text ++ `é` | one UTF-16 string, 2 bytes/unit | `EStr` char form (`char[]`) |
| utf8 | `Bytes.Encode` then `Bytes.Decode.string` | UTF-8 (ASCII) string, 1 byte/unit | `EStr` byte form (`byte[]`) |
| rope | 256 appends with `++` | a rope; leaves consistent with UTF-16 slices (rope `contains` costs the same as flat) | `ERope`; the first search flattens it to the byte form and caches it in `ERope.flat` |

- **`benchContains`** (`-contains-*`): per round, `String.contains` with four needles.
  - `|000001|` is found at unit 8,176.
  - `|000255|` is found at the end of the haystack.
  - `|999999|` is absent.
  - `abcdefghabcdefghZ` (17 units) is absent.

  Three full scans per round. Sizes are 620 (flat), 1,100 (utf8) and 970 (rope) rounds.
- **`benchIndexes`** (`-indexes-*`): per round, `String.indexes` of `|` (512 hits), `<b>` (37), `o.`
  (219) and `</b>abcd` (36). Then the four lists are compared with the expected ones. Four full scans
  per round. Sizes are 600 (flat), 1,100 (utf8) and 600 (rope).
- **`string-eq-prefix`** (`StringCompare.benchEqPrefix`, size 5,500): 2,000 keys of 4,000 units. Each
  key is a rope (`prefix ++ "#" ++ six digits`), and the keys differ only in their last six units.
  Each round compares 1,999 neighbouring pairs with `==`, all unequal: 11 M comparisons in all.

Machine and protocol are as in `benchmarks-native-vs-jvm.md`: Intel i5-12600H (AVX2, no AVX-512),
the final tree's `build/bench` (native, md5 `c4300dc6…`) and `build/bench.jar` (md5 `c2421cb1…`), and
JDK 27 with default G1. Every timed run held `flock /tmp/jvm2/heavy.lock`. "Native" is 3/11
(warm-up/runs) and "JVM steady" is 20/15, both as program-reported medians. Today's re-run of the
seven rows (`data/native.txt`, `data/jvm-*.txt`) is within ±7% of the final-tree table.

The figures come from five tools:

1. **Per-needle kernel timings, JVM.** `harness/R1Bench.java` and `R1Cmp.java` call the real kernels
   (`eco.kernel.elm.String.contains`/`indexes`, `EStrs.indexOf`) from the bench jar on the same
   haystacks, built by `R1Data.java`. Each figure is the median of 9 batches of about 40 ms after a
   warm-up of at least 0.8 s.
2. **Per-needle kernel timings, native.** `harness/search.cpp` is a line-for-line copy of native's
   `forEachUnitMatch` (`StringOps.hpp:906-990`) and of its AVX2 `scanBody`/`IsaAvx2`
   (`StringOps.cpp:1773-1860`), compiled with `g++ -O2`. Native `perf` is not available here
   (`perf_event_paranoid` = 3). The copy reproduces the program's per-round time: 78 µs against 73
   µs for contains-utf8, and 106 µs search-only against 100 µs with lists for indexes-utf8.
3. **JFR.** `jfr view hot-methods` over 12 s of a 400-run process (`harness/jfr.sh`).
4. **Raw scan rates** of filter formulations over the 1 MiB byte haystack: `harness/R1Scan.java`, one
   JVM per variant.
5. **End to end.** A patched `eco/runtime/EStrs.class` was put ahead of the bench jar on the
   classpath. B0 is the current tree's `EStrs.java` unchanged. B1 is the same file plus the view
   search (`EStrs-view-search.diff`).

## 2. What native does

**Representation.** A String is a UTF-16 `ElmString`, a UTF-8 (ASCII) string, a slice of either, or
a rope. All six workloads search one contiguous run of units, except `contains` on a rope.

**The search kernel.** `StringOps::forEachUnitMatch` (`StringOps.hpp:906-990`) is a template over
the pairings of haystack and needle forms:

- On x86 it calls a scan kernel chosen once at start-up: SSE2, AVX2 or AVX-512BW
  (`StringOps.cpp:1755-1900`; AVX2 on this machine).
- The kernel tests 64 haystack positions per step: `cmpeq` of the first needle unit at `h+i` and of
  the last unit at `h+i+off`, ANDed, then `movemask`. For a one-unit needle only the first unit is
  tested.
- It loops inside the out-of-line kernel until a block has a candidate. It then returns the block
  base and the 64-bit mask, and the caller visits each set bit with `ctz` and compares the middle
  units with `memcmp`.
- Nothing allocates.
- This is the "generic SIMD" strstr (first+last filter). memchr is used only on non-x86 builds
  without dispatch.

**`contains`** (`StringOps.cpp:1007-1035`) searches a flat or UTF-8 haystack in place. On a rope it
uses a flat copy only if one is already cached ("contains collects nothing"). Otherwise it searches
leaf by leaf (`forEachUnitMatchSegmented`). That is why native contains-rope (124 ms) costs as much
as contains-flat: the leaves are scanned in UTF-16.

**`indexes`** (`StringOps.cpp:1082-1131`) runs one `forEachUnitMatch` pass with a collecting callback
(16 indices on the stack, then a `std::vector`) and builds the list with `listFromInts`. A rope
searched twice in a row on one thread is flattened once and cached (M1, `searchHaystack`,
`StringOps.cpp:952-1004`). An all-ASCII rope flattens to the UTF-8 form (`eco_string_flat`,
`RuntimeExports.cpp:5023-5060`), so native indexes-rope costs the same per round as indexes-utf8
(about 100 µs).

**Equality** (`StringOps.hpp:2145-2170`). For Strings of at least `kStringHashSlotMinUnits` = 32
units (`Heap.hpp:1186`), two filled hash slots that differ answer `False` without reading a unit
(HEAP_088). The append policy hashes the long parts, so every key in `string-eq-prefix` carries a
hash.

**Per-needle kernel cost, native** (from `data/native-search.txt`, µs per call):

| needle | utf8 (1 byte/unit) | flat (2 bytes/unit) |
|---|---:|---:|
| contains `|000001|` (found early) | 0.18 | 0.35 |
| contains `|000255|` (1 candidate per chunk) | 29.9 | 57.2 |
| contains `|999999|` | 29.7 | 55.9 |
| contains `abcdefghabcdefghZ` (no candidate) | 18.7 | 49.1 |
| **contains round** | **78.5** | **162.6** |
| indexes `|` / `<b>` / `o.` / `</b>abcd` | 17.8 / 28.9 / 29.7 / 29.4 | 36.0 / 50.5 / 55.3 / 53.8 |
| **indexes round (search only)** | **105.7** | **195.5** |

A clean scan therefore runs at 56 bytes/ns (1 MiB in 18.7 µs). Each candidate block (the `|xxxxxx|`
of every chunk) costs about 43 ns.

## 3. What the JVM does now

`String.contains` and `String.indexes` are kernel calls. The program's bytecode calls
`eco/kernel/elm/String.indexes`/`contains` directly. Both go to `EStrs.indexOf`
(`jvm/runtime/src/eco/runtime/EStrs.java:1721-1925`):

- `flatOf` the haystack. A rope is flattened once, to the byte form when all ASCII, and cached in
  `ERope.flat`. So on the JVM, rope and utf8 run the identical search on a `byte[]`.
- Then `searchBytes` or `searchChars`:
  - a scalar walk of the first 32 positions;
  - then blocks of 128 to 1,024 positions, each first tested for the needle's first unit by
    `noUnit`, a branch-free `min(acc, b[k] ^ u)` that C2 vectorises;
  - a block where the unit occurs is re-tested as 64-position sub-blocks, and those are walked scalar
    (first and last unit, then `regionEq`);
  - after 4 firing blocks without a match the filter moves to the last unit.
- `indexes` calls `indexOf` once per match, collects an `int[]`, and builds `ConsJ` cells.

**Where the time goes (JFR, final tree, `data/*-hot.txt`):**

| workload | `noUnit` | `searchBytes`/`Chars` | `mismatch` (in `regionEq`) | `scanBytes`/`Chars` | everything else |
|---|---:|---:|---:|---:|---:|
| contains-utf8 | 79.6% | 10.3% | 8.1% | 1.5% | 0.5% |
| contains-rope | 78.7% | 11.6% | 5.1% | 3.8% | 0.8% |
| indexes-flat | 82.9% | 9.1% | — | 3.2% | 4.8% (`String.indexes` 1.0, `Eq.eq` 0.8, …) |

**Per-needle kernel cost, JVM now** (µs per call, from `data/r1cmp-4-perform.txt`, one form per
process):

| needle | utf8 | flat |
|---|---:|---:|
| contains `|000001|` | 0.58 | 0.73 |
| contains `|000255|` | 90.1 | 108.7 |
| contains `|999999|` | 90.4 | 109.2 |
| contains `abcdefghabcdefghZ` | 42.2 | 53.9 |
| **contains round** | **223** | **272** |
| indexes `|` / `<b>` / `o.` / `</b>abcd` | 77.7 / 52.9 / 72.9 / 52.9 | 87.8 / 58.8 / 82.4 / 60.1 |
| **indexes round** | **256** | **289** |

These harness rounds reproduce the program's per-round times: contains-utf8 273 µs (300 ms/1,100),
contains-flat 295 µs, indexes-flat 275 µs, indexes-utf8 257 µs. The residual is the search kernel.

**Raw scan rates over 1 MiB of bytes, absent unit** (`data/scan.txt`, `scan2.txt`, `jdk-indexof.txt`):

| filter | µs/MiB | bytes/ns |
|---|---:|---:|
| current `noUnit` (int-lane `min` of `b^u`) | 43.3 | 24.2 |
| `acc &= (b^u)+0x7F` (int lanes) | 53.7 | 19.5 |
| same with a `byte` accumulator | 78.3 | 13.4 |
| `count += b==u ? 1 : 0` (not vectorised) | 287 | 3.6 |
| first+last pair, int-lane `min` of `(b^f)\|(b'^l)` | 72.5 | 14.5 |
| Vector API, one unit, 64/step | 17-19 | 54-62 |
| Vector API, first+last pair | 22-30 | 35-48 |
| JDK `String.indexOf(int)`, Latin-1 String | 17.7 | 59 |
| JDK `String.indexOf(int)`, UTF-16 String (2 MiB) | 38.4 | 55 |
| JDK `String.indexOf(String)`, Latin-1, rare first unit | 91 | 11.5 |
| JDK `String.indexOf(String)`, first unit `a` (every 8 bytes) | 765 | 1.4 |
| native AVX2 pair (copy of `scanBody`) | 18.7 | 56 |

The char-form `noUnit` loses less (flat `abc…Z` costs 53.9 µs per 2 MiB, against native's 49.1),
because widening shorts to ints doubles the work instead of quadrupling it. That is why the flat rows
have the lowest ratios.

## 4. Per workload

### string-search-contains-utf8: earlier 33.5x, final 4.21x (today 3.96x)

- **Earlier run.** `EStrs.indexOf` was a scalar unit-at-a-time scan with a `regionEq` on every hit of
  the first unit. The 17-unit needle starts with `a`, which occurs every 8 bytes, so that needle
  alone did a `regionEq` every 8 bytes. That made contains the worst row.
- **Final tree.** Phase 5 made the filter vectorisable and added the switch to the last unit after
  4 missed blocks, a 9x speed-up. It is still 3-4x native, for two reasons:
  - **The scan rate.** On utf8 the haystack is bytes, the form where the int-lane filter loses most:
    42 µs against 18.7 µs per clean MiB.
  - **Candidate handling.** On the two `|…|` needles a block fires once per chunk, and each firing
    costs about 195 ns (sub-blocks, scalar walk, block-size reset) against native's 43. Those needles
    take 90 µs against native's 30.
- **Native uses** the AVX2 first+last pair filter, 64 positions per step, `ctz` over the mask, and
  `memcmp`.
- **Left to translate.** The scan rate and the cheap candidate visit. The JDK exposes both only
  through `String.indexOf(int)`. The view search does this one in 75 ms (1.03x native): rare unit
  `|`, `|`, `|` and `Z`, 17-24 µs per scan.

### string-search-contains-flat: earlier 17.9x, final 2.47x (today 2.38x)

- **Same kernel** as utf8, on a `char[]`. The char filter is relatively efficient (37 bytes/ns, near
  native's 43 on UTF-16), so the gap is almost all candidate handling: the `|…|` needles cost 109 µs
  against native's 56-57.
- **With the view.** The haystack compresses to a Latin-1 String (`é` is U+00E9). The JVM then scans
  1 byte per unit where native scans 2, which gives 45 ms (0.59x). Making the view from a
  compressible `char[]` costs 293 µs/Mi units, paid once on the second search.

### string-search-contains-rope: earlier 19.3x, final 2.15x (today 2.19x)

- **On the JVM** the rope is flattened on the first search to the byte form, and every later search
  is the utf8 search (266-276 µs/round).
- **Natively** `contains` never flattens. It searches the leaves in place in UTF-16 (124 ms against
  73 for utf8). So the ratio is lower than for utf8 because native is slower here, not because the
  JVM is faster.
- **Avoiding the flattening** on the JVM would be a loss on this workload: it keeps the byte form
  and the cache.
- **With the view:** 70 ms (0.56x).

### string-search-indexes-utf8: earlier 24.9x, final 2.54x (today 2.53x)

- **The same scan cost** applies per needle, four full scans per round: 256 µs against native's 106
  µs (search only).
- **The per-match restart** of `indexOf` (32-unit scalar head, block size back to 128) is not the
  cause. A one-pass pure-Java `indexes` I wrote was slower: 442 µs against 235 µs per round
  (`data/r1cmp-6-onepass.txt`). Its scalar walk with a moving `next` defeats C2's loop optimisation.
- **List building** (`int[]`, then `ConsJ` cells) and the list compare are about 2% of samples.
- **With the view:** 99 ms (0.90x). The view loop calls `indexOf(c, from)` once per candidate. That
  costs 24 µs for the 512 `|` hits, against native's 17.8 for its memchr-like one-unit kernel.

### string-search-indexes-rope: earlier 25.6x, final 2.54x (today 2.49x)

The rope is flattened to bytes and cached, so this is the indexes-utf8 search on both backends
(native's M1 also flattens it to UTF-8). The gap and the cure are those of indexes-utf8. With the
view: 55 ms (0.93x).

### string-search-indexes-flat: earlier 11.8x, final 1.69x (today 1.62x)

Native scans UTF-16 here (195 µs/round search only, its slowest form), and the JVM's char filter is
its best case (289 µs/round). With the view (a Latin-1 copy) the JVM takes 57 ms (0.56x).

### string-eq-prefix: earlier 25.4x, final 0.81x (today 0.81x)

- **Earlier run.** The JVM had no hash-based inequality. Every `==` flattened the rope keys and read
  4,000 units.
- **Final tree.** It has composed, cached rope hashes, the append policy that hashes long parts (as
  native does), and `EStrs.differ`, which settles two unequal hashed Strings of 32 units or more in
  O(1). That is native's HEAP_088 check.
- **Profile now:** 75% `EStrs.differ`, which is the two dependent loads of the keys' hash fields
  (2,000 keys, cache misses); 15% the Elm fold; 9% `Rt.getTag`.
- **JVM 43-44 ms against native 53.** Nothing is left to translate.

## 5. Routes prototyped and measured

Per-needle and per-round figures are µs per call, from `data/r1cmp-*.txt`. "utf8 round" is contains
round / indexes round on the byte haystack.

| route | utf8 round | flat round | verdict |
|---|---:|---:|---|
| native (copy of the AVX2 kernel) | 78 / 106 | 163 / 196 | reference |
| current `EStrs.indexOf` | 223 / 256 | 272 / 289 | |
| **JDK `String.indexOf(int)` on a cached view, rarest unit, `regionEq` verify** (`R1Rare.java`, then the `EStrs` patch) | **66 / 83-88** | **62-63 / 85-94** | best, and robust to mixed profiles (contains then indexes in one JVM gives the same figures) |
| Vector API, native's structure (`R1Vec3.java`: out-of-line 64-position scan, mask, `ctz`) | 106 / 121 (isolated) | 194 / 244 | profile-sensitive: indexes 192-208 µs after contains ran in the same JVM |
| Vector API, inline loop (`R1Vec.java`) | 188 / 245 | 376 / 498 | poor when not fully inlined |
| JDK `String.indexOf(String)` on a cached view | 955 / 383 | 973 / 381 | slower (a `String` needle is not the fast stub; pathological on frequent first units) |
| first+last pair, int-lane `min` (`R1Alt.fl`) | 534 / 640 | 468 / 590 | slower as the primary filter |
| SWAR, longs via `VarHandle` (`R1Alt.swarVH`) | 567 / 932 | — | slower, and `VarHandle` is `java.lang.invoke` (excluded for kernels) |
| SWAR, longs via `ByteBuffer.getLong` | 878 / 846 | — | slower |
| byte-lane mask store + `Arrays.mismatch` to find the first candidate | 1,686 / 2,772 | — | much slower |
| one-pass `indexes` with the current filter (`R1All.java`) | — / 442 | — / 345 | slower |

**Why the view works.** `String.indexOf(int)` is HotSpot's `indexOfChar` intrinsic (AVX2 on this
CPU), the one memchr a JDK program can reach. Without a launch flag it needs a `java.lang.String`. A
Latin-1 copy of a byte-form haystack costs 69-71 µs/MiB, about one current scan. A `char[]` copy
costs 293 µs/Mi units when it compresses to Latin-1, and stays UTF-16 otherwise (scanned at 55
bytes/ns).

Searching the needle's rarest unit gives a candidate only where that unit occurs. The rank is a
fixed one: controls and non-ASCII first, then other ASCII, then digits, then space and lower-case
letters, ties to the earliest unit. The `memchr` crate's rare-byte heuristic works the same way. Two
needles in these workloads show why the rank matters:

- `abcdefghabcdefghZ` filters on `Z` and gets no candidate.
- `|000255|` filters on `|`, with one false candidate per chunk.

**The patch** (`EStrs-view-search.diff`, about 100 lines in `EStrs.indexOf`):

- **Caching.** Native's M1 policy: a haystack of 4 Ki to 8 Mi units gets a view on its second
  consecutive search, and 4 views are kept (native's flat cache keeps 8).
- **Search.** The rarest unit is found with `String.indexOf(c, at)` and the needle is verified with
  `regionEq`.
- **Fallback.** After 64 false candidates beyond one per 64 units scanned, the patch falls back to
  the block filter.
- **Unchanged.** One-off searches and haystacks under 4,096 units take the current path.

**Costs and risks of the view:**

- **Memory.** Each cached view costs 1 byte/unit (Latin-1) or 2 bytes/unit, pinned while cached.
  Peak RSS of the steady process rose from 93-95 MiB to 167-172 MiB (`data/rss.txt`). Each timed
  run rebuilds the haystack, so each run made a new 1 MiB view. G1 treats 1 MiB arrays as humongous,
  which inflates heap growth; the live data is only a few MiB.
- **Re-search behaviour.** The view is built on the second search, so a program that searches many
  different large strings twice each pays one copy per string.
- **Concurrency.** The prototype's static cache assumes Elm's single thread. A product version should
  make each cache entry an immutable (key, view) pair, so a racing reader never pairs a key with
  another key's view, or keep the cache per thread.
- **Adversarial inputs.** Rarest unit frequent in the haystack: the fallback bounds the loss. All-`a`
  text with needle `aaab` costs 42 µs/MiB, the same as today (`data/adversarial.txt`).

**A flaw in the current kernel the brief did not ask about.** When the first and last units of a
needle are both frequent, the first-unit filter fires in every block and switching to the last unit
does not help. `|zzz|` or `|abcdefgh` in text with `|` every 32 units costs **720-940 µs/MiB, 17-20x
its usual rate**, with or without the view, whose fallback lands in the same filter. A pure-Java
first+last pair filter costs 106-123 µs/MiB on those inputs (`data/adversarial-pair.txt`). Native's
pair filter has no such case here, since `|` at both offsets never coincides.

**The Vector API in detail** (`data/startup.txt`, `r1cmp-*.txt`):

- **Isolated speed.** With clean profiles it matches native: 106 µs per contains round against 78,
  121 µs per indexes round against 106.
- **The launch flag.** It needs `--add-modules jdk.incubator.vector`. A jar manifest cannot add a
  module: only `Add-Exports`, `Add-Opens`, `Enable-Native-Access` and `Launcher-Agent-Class` exist.
  So `java -jar app.jar` cannot enable it, and every start prints `WARNING: Using incubator modules`
  on stderr.
- **Start-up.** The flag alone adds about 6 ms of process wall time (median 155 → 161 ms over 11
  runs).
- **Cold calls.** The first call of the kernel on 1 MiB takes 66.7 ms against 3.9 ms, because the
  interpreter and C1 box every vector; the first 10 calls take 112 ms against 9 ms.
- **Mixed profiles.** Its speed halves when one JVM runs contains and then indexes (192-208 µs per
  indexes round against 121).
- **Fallback.** A runtime could gate it on `ModuleLayer.boot().findModule("jdk.incubator.vector")`
  and keep today's kernel otherwise. It compiles warning-free under `-Xlint:all -Werror` with
  `--add-modules`. The view route gets better figures without any of these costs.

**Other questions the brief raised:**

- **Two-way and Horspool.** I did not prototype them. The needles here are 1 to 17 units and the time
  is in finding candidates, not verifying them. `regionEq`'s `Arrays.mismatch` is 5-8% of samples.
  A skip table does not beat a 59 bytes/ns memchr on such needles.
- **`Arrays.mismatch` verification.** `regionEq` already uses `Arrays.equals`, which is mismatch.
- **Avoiding rope flattening.** The JVM's flatten-on-first-search is what makes its rope rows cheaper
  than native's. A product version could build the view straight from the rope, skipping the
  `ERope.flat` copy, when nothing else needs the flat copy.
- **The `indexes` result list.** About 2% of samples; nothing to gain.

## 6. The residual, summarised

| cause | share of the remaining 1.6-4.0x |
|---|---|
| search kernel: clean-scan rate (int-lane widening, 24 against 56 bytes/ns on bytes) | about half of each utf8/rope row; little on flat |
| search kernel: candidate handling (about 195 against 43 ns per firing block) | the other half: the two `|…|` contains needles and the `|`/`o.` indexes needles |
| per-call overhead, Elm loop, list building, list equality | under 3% (JFR) |
| allocation | none in the kernel; the 1,000-cell result lists of `indexes` are under 1% |
| JIT warm-up | none: default (3/11) and steady (20/15) agree within 4% on the six search rows (string-eq-prefix 51 against 43 ms, not a search cost), and within 5% with the patch |
| haystack construction inside each timed run | 0-4 ms per run on both backends (under 2%) |

## 7. Recommendations, ranked

1. **View search: the JDK's `String.indexOf(int)` on a cached `java.lang.String` view, filtered on
   the needle's rarest unit, cached by native's M1 policy.**
   - **Gain (measured end to end):** the six contains/indexes rows go from 1.6-4.0x native to
     0.56-1.03x. The three split rows go from 1.9-2.5x to 0.75-1.16x, and rope-tiny-leaves from 3.9x
     to 1.3x. html-scan is neutral (1.23 → 1.15). The string-search category geomean (13 rows, with
     the three affix rows unchanged) would fall from 1.99 to about 0.85.
   - **Effort:** about 100-150 lines in `EStrs` (`EStrs-view-search.diff` is a working start), a
     self-test modelled on `R1Fuzz.java`, a `strings.md` section, and an invariant row next to
     JVM_STR_003 for the thresholds (`VIEW_MIN` = 4,096, `VIEW_MAX` = 8 Mi, 4 entries).
   - **Risk:** memory (one copy per cached haystack, G1 humongous behaviour, +75 MiB peak RSS here),
     thread-safety of the cache, and unit-rank heuristics on unusual text (bounded by the fallback).
   - **Invariants and neutrality:** JVM_STR_001 holds (the view is a cache, never an Elm value) and
     JVM_STR_002 holds (positions are UTF-16 units). Runtime only, so native-neutral, with no
     compiler or `eco-jvmc` change.
2. **Fix the dense-first-and-last pathology with a first+last pair block filter.**
   - **When:** used when the current filter has fired in `SEARCH_SWITCH` blocks without a match and
     the last unit is no rarer (or equal to the first). Also the view path's fallback.
   - **Gain:** 720-940 → 106-123 µs/MiB on such inputs. No change on the benchmarks.
   - **Effort and risk:** small effort, low risk.
3. **Leave the Vector API for later.**
   - **Gain:** it reaches native speed only in isolation.
   - **Cost:** a launch flag `java -jar` cannot carry, a stderr warning, 60-100 ms of cold-start cost,
     and profile fragility.
   - **Revisit when:** the launcher (or `JDK_JAVA_OPTIONS` in a wrapper) adds flags anyway, or the
     API leaves incubation.
4. **Do not pursue** JDK `String.indexOf(String)`, SWAR (`VarHandle` is also excluded for kernels),
   mask plus `Arrays.mismatch`, a pure-Java one-pass `indexes`, two-way/Horspool for these needle
   lengths, or avoiding rope flattening. Each was measured slower or has nothing to gain (section 5).
5. **string-eq-prefix:** no action (0.81x).
