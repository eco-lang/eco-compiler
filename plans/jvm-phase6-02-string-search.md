---
status: done
updated: 2026-12-14
---

# JVM phase 6 — 02: string search on the JDK's memchr

Parent: [jvm-phase6-00-master.md](jvm-phase6-00-master.md) (K3, K4). Research:
`design_docs/jvm-backend/strings-bytes-lists.md §4` (§2 native's AVX2 first+last filter, §3 the
JVM kernel, §5 routes measured, §7 ranking) and `R1-method/` (`EStrs-view-search.diff` is a working
start; `R1Fuzz.java` the differential harness; `data/` the raw figures).

Lane: Java (`jvm/runtime/src/eco/runtime/EStrs.java` and a new helper class; one owner). Runtime only:
no compiler, profile or eco-jvmc change.

## Why

The six `string-search-{contains,indexes}-{flat,utf8,rope}` rows are 1.6-4.0x native on the final
tree, and 97-99% of their time is `EStrs.indexOf`. Native filters 64 positions per step on the
needle's first and last units with AVX2 and visits candidates by `ctz`. The JVM's vectorised
first-unit filter scans at 24 bytes/ns (C2 widens bytes to int lanes) against native's 56, and spends
about 195 ns per firing block against native's 43 ns per candidate. HotSpot's `indexOfChar`
intrinsic (`String.indexOf(int)`) scans at 59 bytes/ns but needs a `java.lang.String`. Measured end to
end with a patched `EStrs`: the six rows go to 0.56-1.03x native, the string-search category geomean
from 1.99 to about 0.85.

## Work

### 1. The view search (K3)

- For a haystack of at least `VIEW_MIN` units (start at 4,096) that is searched a second time (native's
  caching policy, as R1 §2 describes), make a `java.lang.String` copy of its units ("view"): Latin-1
  from the byte form (`new String(bytes, off, len, ISO_8859_1)`), from the `char[]` form otherwise.
  The view is a cache, never an Elm value (JVM_STR_001 holds); positions stay UTF-16 units
  (JVM_STR_002 holds). Ropes: the view is made from the cached flat copy.
- Search: pick the needle's rarest unit by the fixed rank of R1 §5 (controls and non-ASCII, other
  ASCII, digits, space and lower-case; ties to the earliest unit), find candidates with
  `view.indexOf(rare, from)`, verify with the existing `regionEq`. After a budget of false candidates,
  fall back to the block filter (step 2) for the rest of that search.
- Where the view lives (decide by measurement, record in the invariant):
  - **preferred:** a lazily filled field on the root owner of the array (beside the cached hash /
    flat copy), so its lifetime is the string's and there is no global state; or
  - a small LRU keyed by array identity and range, confined to the eco thread (JVM_SCHED_002), with a
    byte budget.
  Either way: no unbounded retention, safe if a kernel on another thread searches (it may skip the
  cache), and a bound on peak RSS (R1 saw +75 MiB on the benchmark from G1 humongous regions; a
  `VIEW_MAX` above which no view is made, start at 8 Mi units, and the RSS figure in the report).
- Keep `indexOf`'s entry under 325 bytecode bytes; the view path is out of line.

### 2. First+last pair filter (K4)

The current block filter fires in every block when the needle's first unit is dense (e.g. `|zzz|` in
text with `|` every 32 units: 720-940 µs/MiB, 17-20x its usual rate). Add a first+last pair block
filter, used when the first-unit filter has fired in `SEARCH_SWITCH` consecutive blocks without a
match and the last unit is not denser; it is also the view search's fallback. Measured 106-123
µs/MiB on those inputs.

### 3. Not done (measured and rejected in R1 §5)

Vector API (needs `--add-modules`, which a jar manifest cannot carry, prints an incubator warning, 60
ms slower first call; revisit if the launcher gains flags or the API leaves incubation); JDK
`indexOf(String)`; SWAR; mask + `Arrays.mismatch`; one-pass `indexes`; two-way/Horspool for these
needle lengths; searching rope leaves in place.

### 4. Tests

- A self-test from `R1Fuzz.java`: random haystacks (byte, char, mixed, slices with non-zero offset,
  ropes, below/above `VIEW_MIN`, `VIEW_MAX`), needles of 1-40 units including the rank edge cases and
  dense first/last units, comparing `contains`/`indexes`/`indexOf` against a naive reference.
- The existing `EStrOracleTest`, `StringKernelEStrTest` and E2E string tests unchanged.

## Done when

- The six search rows at most 1.2x native steady (expected 0.56-1.03x); split, rope-tiny-leaves and
  html-scan rows not slower; the `|zzz|` case at most 2x its normal rate.
- Peak RSS of the string-search workloads recorded; the self-compile not slower (the compiler searches
  strings: check `EStrs.indexOf`'s share in the JFR run).
- Invariant row beside JVM_STR_003 for the view thresholds and its lifetime rule; `design_docs/jvm-backend/strings-bytes-lists.md §1`
  section.
- Master gates (plan 05) pass.

## As built (2026-12-14)

Agent P6-02. Code: `jvm/runtime/src/eco/runtime/EStrView.java` (new), `EStrs.java` (`indexOf` hook,
`search`, `firedBytes/Chars`, `pairBytes/Chars`, `noPair`), `EStr.java` (field `view`); self-test
`jvm/test/eco/runtime/StringSearchTest.java`; invariant JVM_STR_010 (after JVM_STR_003);
`design_docs/jvm-backend/strings-bytes-lists.md §1` section 13. Scratch, harnesses and raw data: `/tmp/jvm6/P6-02/`.

**Where the view lives: a field on `EStr`, decided by measurement.**

- Size: with compact object headers (the JDK 27 default) an `EStr` is 32.0 bytes per instance with
  and without one more reference field (4 M instances measured, `/tmp/jvm6/P6-02/lay/M.java`); 32 to
  40 bytes with `-XX:-UseCompactObjectHeaders`. So the field costs nothing.
- Peak RSS, same session, same rows, field against the R1 prototype's four-entry static cache
  (`rt-lru.jar`): contains-flat 150 / 322 MiB, contains-rope 92 / 152, indexes-utf8 168 / 177,
  indexes-flat 245 / 219, html-scan 970 / 971; times equal within 5%.
- The field needs no thread confinement, eviction or budget, and never pins a dropped haystack. A
  rope's view is on its cached flat copy.

**Policy, differing from the brief's wording.** A view is made at a search *from position 0* of an
`EStr` already searched once (the first search sets the marker `EStrView.SEEN`). Counting every
`indexOf` call would copy on the second step of a single `String.indexes`/`split` walk, a loss for a
one-off search of a `char[]` haystack (copy 290 µs/Mi units). `VIEW_MIN` 4,096, `VIEW_MAX` 8 Mi,
false-candidate budget 64 + 1 per 64 units, as R1. Rank as R1 §5, with DEL counted as a control.

**Pair filter (K4).** The block filter switches first unit -> last unit after 4 firing blocks (as
before), then -> pair filter after 4 *consecutive* firing blocks on the last unit (at once if first
== last). The view search's fallback is the block filter, so it reaches the pair filter the same way
(going straight to the pair filter would cost all-`a`/`aaab` 106 µs/MiB instead of 42). The pair
blocks grow from 256 to 2,048 while clean, with 256-position sub-blocks on a hit: fixed blocks of
256 / 512 / 1,024 / 2,048 measured 116-132 / 91-106 / 82-97 / 79-95 µs on `|zzz|`; the growing form
79-84 (bytes) and 95 (chars) µs per Mi units, against 42 / 52 µs for clean text through the block
filter: **1.9x / 1.8x** its normal rate (was 780 / 880 µs, 17-19x). Other adversarial cases
unchanged (all-`a` `aaab` 42 µs, digits 43 / 55 µs). Raw: `adv-new3.txt`, `pbrun.txt`, `lockjobs.out`.

**Bytecode** (`javap`): `EStrs.indexOf` 108 bytes (was 90), `searchBytes` 308 / `searchChars` 291
(the fired-block walk moved out of line into `firedBytes/Chars` to stay under 325), `pairBytes` 193,
`EStrView.indexOf` 51.

**Benchmarks** (run-rows.sh protocol, 3 processes, steady 20/15; run started at load 1.18;
`/tmp/jvm6/P6-02/rows-new/`; against the native-vs-JVM benchmark results (removed from design_docs/ on 2026-12-15; in git history);
the run used the first build, with fixed 256-position pair blocks, which no benchmark row reaches):

| row | baseline JVM/native | after | JVM ms (min) before -> after |
|---|---:|---:|---|
| contains-flat / -utf8 / -rope | 2.43 / 4.08 / 2.16 | **0.63 / 1.00 / 0.52** | 180 / 290 / 266 -> 48 / 79 / 65 |
| indexes-flat / -utf8 / -rope | 1.84 / 2.64 / 2.54 | **0.57 / 0.93 / 0.95** | 170 / 274 / 149 -> 59 / 101 / 55 |
| split-flat / -utf8 / -rope | 1.87 / 2.45 / 2.53 | 0.71 / 1.09 / 1.12 | 125 / 323 / 204 -> 49 / 145 / 92 |
| affix-flat / -utf8 / -rope | 0.99 / 1.75 / 0.37 | 1.01 / 1.78 / 0.37 | 120 / 181 / 53 -> 123 / 182 / 55 (no search; noise) |
| rope-tiny-leaves | 4.02 | 1.37 | 199 -> 70 |
| string-search geomean (13) | 1.99 | **0.86** | |
| string-html-scan | 1.26 | 1.00 | min 95 -> 84 |

Same-session single-process A/B (`quick1.txt`, `quick2.txt`, current tree with and without this
change) agrees: e.g. contains-flat 188 -> 51 ms, split-utf8 333 -> 145, affix-utf8 181 -> 182.

**Peak RSS** (protocol run, MiB, baseline -> after): contains 96 / 92 / 90 -> 147 / 92 / 91; indexes
155 / 94 / 95 -> 254 / 163 / 165; split 194 / 366 / 361 -> 454 / 964 / 964; rope-tiny-leaves 370 ->
954; affix and html-scan unchanged (949-2,701). The live heap is not larger: split-utf8 has 2-10 MiB
after each young collection with and without the change (`gc-split-*.log`); G1 grows the heap to
972 MiB because the same allocation happens in a third of the time (region size 4 MiB, so the
views are not humongous). Lowering this would need a heap-sizing change, not a search change.

**Self-compile** (phase-5 J2 command with JFR, as `jvm3`, fresh project and ECO_HOME, the phase-5
compiler jar with only `EStr`, `EStrs`, `EStrs$Segments`, `EStrView` replaced; `sc/runs/jfr1`):
output byte-identical to phase 5's `jvm3/out.mlir`; user 165.9 s / sys 6.5 s (jvm3 168.7 / 3.4);
wall 83.4 s against 74.0 s with the 15-minute load average near 10 (other agents' bootstraps), so
the wall is not comparable while the CPU is. `EStrs.indexOf` 0.094% of 7,459 samples (jvm3 0.122%
of 6,563), no sample in `EStrView`: the compiler never makes a view. Peak RSS 10.04 GB (jvm3 10.24).

**Gates** (final jar, md5 in the report): E2E tier `--strings-check` 1,913 pass / 6 skip / 0 fail,
1,684 runs checked, 0 string records, BOXES 33/33; stress 115/115, 0 records; all 64 self-tests
(62 + `StringSearchTest` + `JsonTest` run from the repo root) exit 0; `check-jvm-shape-access.sh`
and `check-jvm-array-access.sh` OK. `StringSearchTest`: 32,083 checks; mutations of the pair-filter
tail, the view bound, the fallback start and the rank each fail it.

**Not met / notes.** The `|zzz|` criterion is met only after growing the pair blocks (the plan's R1
figure, 106-123 µs, was 2.5-2.9x). split-utf8/-rope 1.09/1.12x and rope-tiny-leaves 1.37x are above
1.0 but were not targets. Measured and rejected as R1 §5 says; nothing else tried.
