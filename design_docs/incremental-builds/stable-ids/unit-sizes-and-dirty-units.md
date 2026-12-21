# Unit placement and dirty-unit size (part 04 units, part 05 rebuilds)

Date 2026-12-21. Scripts and raw outputs: `/tmp/stable-ids/research2/units/` (listed in §7).
Nothing under `/work` was changed. No compiler was built or run.

Tags: **[M: file]** measured from that file; **[V: file:line]** verified in code; **[I]** inferred.

Data used:
- `D` = `/tmp/stable-ids/monokeys/out/dump-m1d-base-r1.txt` (base, 14,504 defs, 54,206 specs), and
  `dump-m1d-e1-r1.txt` / `dump-m1d-e2-r1.txt` (probes). Same program as `sid-t3.mlir`.
- `T` = `/tmp/stable-ids/bin/sid-s3.txt`: a text MLIR of an s3-era self-compile, 58,941 functions,
  about 1.05 M ops. It is the same program family but an older compiler build than `D`. I use it
  only for things the dump lacks: ops per function, reference edges, nullary functions. Owner
  symbols were mapped to home modules through the dump's def names (41,703 mapped, 39 unmapped,
  0 ambiguous) [M: `owners-s3.tsv`].
- `sid-t3.mlir`, the bytecode, for section sizes.

Conventions:
- **Spec home** is the global's text before its last `.`. Accessors (61 specs) go to a pool.
- **Bucket symbol** is (global, filing key). Part 04 hashes the stable emitted symbol, which
  differs, but both are one-to-one with specs (mkCollisions=0), so the distributions are the same
  [I].
- **"Source definitions"** are the dump's `def` lines per module. That counts reachable
  definitions, constructors included, so for package modules it can be lower than the source
  file. The rule was also run with lowercase names only: the 20 largest units are unchanged.
- The **part 04 rule** is `k = nextPow2(ceil(defs/50))`. Note that the research doc gives T ≈ 500
  *functions* (`frontend-cache-research.md` §3.2), while plan 04 says about 50 *definitions*. I
  used plan 04's figure.

## 1. Distribution (Q1)

| | modules | mean | median | p90 | p99 | max |
|---|---|---|---|---|---|---|
| specs per home module | 387 | 140 | 21 | 171 | 2,888 | 11,024 (List) |
| defs per module | 449 | 32 | 19 | 70 | 201 | 420 (Parse.Error) |

[M: `q1.out`]

Most specs per definition: List 212, Bytes.Decode 180, Maybe 180, Result 128, Tuple 103, Task 97,
Dict 76, Lexer.Primitives 76. Most specs per global: `List.foldl` 3,767, `Bytes.Decode.Decoder`
2,044, `List.foldr` and `List.foldrHelper` 1,702 each, `List.map` 1,266, `Task.andThen` 1,117.

**Part 04 rule on the dump.** 542 units, plus the link unit. This is inside the plan's 350 to 600.

| specs/unit | mean | median | p90 | p99 | max |
|---|---|---|---|---|---|
| part 04 | 100 | 26 | 83 | 2,041 | 5,525 |

- Specs in units larger than 500: **61.6 %** (14 units).
- Specs in units larger than 2,000: **44.1 %** (6 units).

[M: `q1.out`]

The 20 largest units (specs, then the module's bucket count k):

| unit | specs | k |
|---|---|---|
| List#0 | 5,525 | 2 |
| List#1 | 5,499 | 2 |
| Bytes.Decode | 4,499 | 1 |
| Dict | 3,428 | 1 |
| Lexer.Primitives | 2,888 | 1 |
| Task | 2,041 | 1 |
| Maybe | 1,977 | 1 |
| Result | 1,666 | 1 |
| Reporting.Result | 1,522 | 1 |
| eco/system Kv | 1,234 | 1 |
| Combine#0 | 885 | 2 |
| Combine#1 | 873 | 2 |
| JsArray | 718 | 1 |
| Tuple | 615 | 1 |
| Basics#1 | 488 | 2 |
| Basics#0 | 481 | 2 |
| Array#1 | 475 | 2 |
| Array#0 | 438 | 2 |
| Utils.Bytes.Decode | 431 | 1 |
| Type.State.IO#0 | 383 | 2 |

**Weighted by MLIR** [M: `q3b.out`]. The same rule over T's 41,764 owner specs gives 533 units.

| per unit | median | p90 | p99 | max |
|---|---|---|---|---|
| functions | 42 | 130 | 1,626 | 5,494 |
| ops | 888 | 3,338 | 20,161 | 124,488 (Dict) |

- Units of more than 50k ops hold 23.6 % of all ops.
- If the 9.3 s MLIR phase is spread by op count, Dict's unit costs about 1.1 s of codegen and each
  List bucket about 0.55 s [I]. Part 04's "27 ms per unit" is the mean, not what these units cost.

**Constructor specs** [M: `ctor.out`]. 14,283 of the 54,206 specs (26 %) are constructor or type
names. In the heavy units:

| module | constructor specs | all specs |
|---|---|---|
| Bytes.Decode | 2,300 | 4,499 |
| Lexer.Primitives | 2,000 | 2,888 |
| Maybe | 1,430 | 1,977 |
| Result | 1,175 | 1,666 |

Their translation is presumably cheap, so the time figures below overstate those buckets [I].

## 2. Dirty units and rebuilt specs per edit (Q2)

**Method.** A unit is dirty when its content {(spec key, record hash)} differs between the base
and the edited program, so a membership change counts as well as a changed record. Rebuilt =
the summed size of the dirty units in the edited program (part 05 re-translates every spec of a
dirty unit).

This is a **lower bound**: slice components 3 to 6 (rows and signatures of referenced specs,
copied bodies, layouts) can dirty more units, and the dump has no edges to see them [V:
`MonoKeys.elm:235` writes only `List.length r.refs`].

**Time.** Converted at the *average* translation cost: 24.4 s / 54,206 = **0.45 ms/spec**. The
cost per item is unmeasured. Stages (3.4 s) and codegen (9.3 s) are spread evenly, giving about
0.24 ms/spec, shown in brackets.

**Results under part 04's rule** [M: `q2q3.out`; synthetic edits: 100 trials with random new
symbols, plus one random eco/compiler requester spec whose record changes]:

| Edit | dirty units | specs rebuilt | ~time |
|---|---|---|---|
| **e1**, real (new top-level fn + lambda → new Array.indexedMap, JsArray.indexedMap, JsArray.foldl) | 3 (JsArray 720, Array#1 476, Prune 11) | **1,207** | 0.5 s (+0.3) |
| **e2**, real (lambda inside `rebuild`; 6 specs appear, 3 disappear) | 3 (JsArray 720, Array#0 439, Prune 10) | **1,169** | 0.5 s (+0.3) |
| S1: List.map with a new lambda (new map, foldr, foldrHelper, foldl; source `List.elm:123-205`) | both List buckets in 7/8 of trials | median **11,070**, p90 12,550 | 5.0 s (+2.6) |
| S1b: List.map at a new element type (+ reverse, cons) | | median 11,090 | 5.0 s |
| S2: Dict.insert at a new key/value type (insert, insertHelp, balance, RBNode, RBEmpty, Basics.compare) | | median 3,991, p90 5,444 | 1.8 s (+0.9) |
| S3: Array.indexedMap with a new lambda (like e1) | | median 1,252, p90 2,681 | 0.6 s |
| S4: Maybe.map at a new type | | median 2,052, p90 3,501 | 0.9 s |
| S6: body edit of a non-generic eco/compiler function (all 6,534 single-spec functions) | 1 | unit median 34, p90 63, p99 370, max 2,888 | ≤ 0.02 s typical |
| S5: new constructor on `Compiler.IR.Mono`'s types [I: proxy = every spec homed in the 81 importing modules, `q2_ctor.out`] | ≥ 137 | ≥ 5,040, plus the List/Dict buckets that hold instances at those types (likely all of them, +14k) | ≥ 2.3 s |
| S5 on `Compiler.IR.Typed.Optimized` (34 importers) | ≥ 67 | ≥ 2,581 | ≥ 1.2 s |

- e1 and e2 are mild only because Array and JsArray are small modules.
- Any new instance or new lambda in List, Dict, Bytes.Decode, Maybe, Result or Task costs 2k to
  11k re-translated specs. At the average cost that is 1 to 5 s of translation plus 0.5 to 2.6 s
  of stages and codegen. This is the same order as M0's whole 8 s go/no-go margin.

## 3. Alternatives (Q3)

Every option below is a pure function of the program and its stable symbols. None depends on
cache history, so clean equals incremental by construction [I]. What differs is how much an edit
moves units.

Unit size distributions on D [M: `q2q3.out`]:

| Placement | units | median | p90 | p99 | max | specs in units >500 | >2000 |
|---|---|---|---|---|---|---|---|
| part 04 (defs/50) | 542 | 26 | 83 | 2,041 | 5,525 | 61.6 % | 44.1 % |
| a: k = nextPow2(ceil(specs/64)) | 1,375 | 42 | 58 | 71 | 86 | 0 | 0 |
| **a: T = 128** | 845 | 75 | 111 | 133 | 159 | 0 | 0 |
| **a: T = 256** | 594 | 50 | 207 | 255 | 289 | 0 | 0 |
| a: T = 512 | 480 | 28 | 360 | 500 | 541 | 3.9 % | 0 |
| d: jump hash, k = ceil(specs/128) | 728 | 90 | 133 | 145 | 155 | 0 | 0 |
| d: jump hash, k = ceil(specs/256) | 542 | 38 | 252 | 272 | 282 | 0 | 0 |
| f: one unit per family (global) | 10,843 | 1 | 2 | 67 | 3,767 | 32.2 % | 10.7 % |

Rebuilt specs per edit (synthetic edits: medians) [M: `q2q3.out`]:

| Placement | e1 | e2 | S1 List.map | S2 Dict.insert | S3 Array | S4 Maybe | S6 body-edit unit (median/p99/max) |
|---|---|---|---|---|---|---|---|
| part 04 | 1,207 | 1,169 | 11,070 | 3,991 | 1,252 | 2,052 | 34 / 370 / 2,888 |
| a T=64 | 157 | 369 | 218 | 371 | 191 | 168 | 39 / 64 / 71 |
| a T=128 | 207 | 513 | 427 | 714 | 374 | 326 | 62 / 124 / 125 |
| a T=256 | 413 | 833 | 833 | 1,318 | 710 | 611 | 62 / 243 / 249 |
| a T=512 | 849 | 1,169 | 1,528 | 2,300 | 1,223 | 1,058 | 62 / 442 / 442 |
| d jump/128 | 356 | 734 | 606 | 832 | 432 | 346 | 62 / 129 / 134 |
| d jump/256 | 455 | 1,209 | 1,148 | 1,480 | 761 | 636 | 62 / 245 / 281 |
| f family | 307 | 306 | 8,443 | 1,299 | 306 | 1,054 | 1 / 1 / 1 |

### a. Bucket count from spec count, in power-of-two classes

Part 04 rejected this because "it would move with every new instantiation elsewhere". The data
says a class boundary is rarely crossed. Modules whose k changes when n specs are added to each
module in turn [M: `q2q3.out`]:

| T | +1 | +5 | +10 | +50 |
|---|---|---|---|---|
| 64 | 2 modules (128 specs) | 5 (314) | 19 (3,543) | 189 (10,477) |
| 128 | 0 | 0 | 4 (2,658) | 29 (5,549) |
| 256 | 0 | 0 | 3 (2,539) | 7 (3,443) |
| 512 | 0 | 0 | 1 (2,041) | 1 |

- **A crossing** dirties every unit of that one module once. Under power-of-two classes, bucket b
  splits into b and b+k.
- **Amortised cost:** a module crosses once per doubling, so the extra rebuilding is at most about
  2 specs per spec added over time [I].
- **The spikes:** Task sits at 2,041 specs, 7 below 2,048, so under T=128 or T=256 the next 7 new
  Task specs reshuffle all of Task (2,041 specs, about 0.9 s). Maybe is 71 below a boundary and
  Basics 55. List is 5,360 below.
- **No hysteresis:** a module that oscillates across a boundary reshuffles on every crossing.
  Hysteresis would depend on history, so it is not allowed.
- **Part 05 needs counts without translating** [I]. k must be known before translation. The spec
  count per home is known after replay from the effect logs, and the unit of an unchanged spec is
  computed then, so it fits.

### b. Two-level: (home, requester family or type key)

The dump has no types and no edges, so this was evaluated on T's final reference graph [M:
`q3b.out`]. A spec's requester modules are the homes of its callers outside its own module, plus,
transitively, those of callers inside the module; the key is the least of them.

| variant | units | owner specs/unit median / p90 / max | new List instance from module R (median / p90 / max over R) |
|---|---|---|---|
| part 04 on T (reference) | 533 | 24 / 72 / 4,697 | 9,376 / 9,411 / 11,275 |
| b1: (home, least requester) | 2,484 | 4 / 28 / 3,293 | **12 / 41 / 1,027** |
| b2: one instance unit per least-requester module (X4/X5 "modreq") | 663 | 11 / 118 / 3,293 | 40 / 215 / 1,183 |
| b3: b2 split by the instance's package | 1,029 | 9 / 65 / 3,293 | 21 / 79 / 1,030 |

- **The leftover 3,293-spec units are an artefact of the proxy, not of the rule.** 14,635 owner
  specs have no referrer at all in the final MLIR, because inlining removed every call: List 3,863,
  Bytes.Decode 2,318, Maybe 1,399, Result 1,146. They show up as home-rooted [M].
- Exact numbers need the mono-level reference edges (§5).
- **Back end:** X5 measured a modreq-like layout of 272 units as the *fastest* clean lowering
  (46.9 s against 50.4 s for LPT-12), with a 27.5 s largest unit
  [M: `exp-x5-per-unit-overhead.md`].
- **A type-keyed variant** (the first type argument) cannot be evaluated: no dump holds spec types.

### c. Requester ownership

- **What X2 found:** per-requester copies cost +19.5 % code (A) and dominator sharing +1.7 % (B).
  86 % of instances have exactly one requesting module, and the most is 72
  [M: `exp-x2-duplication-census.md`]. X7: 10 % of specs have more than one owner.
- **Why part 04 rejected it** (D2): it needs specs duplicated per requester. b is the same
  placement **without** duplication, so that objection does not apply to it.
- **The "least-symbol requester flips" objection** (research §3.2, blockers E7) was about *names*
  (`_hoist_k` renames), and there it is real. For *placement* a flip only moves one spec between
  two units, so both are dirty once. It is not a correctness problem. 22.4 % of owner specs have
  more than one requester module in T [M], so new requesters of shared instances do cause such
  moves.

### d. Consistent or rendezvous hashing with k growing with spec count

- **When k grows by one, about 1/k of the specs move, but every old bucket loses some.** Under
  whole-unit regeneration that dirties every unit of the module, just like a doubling.
- **Crossings come every T specs** instead of once per doubling. The amortised cost is about
  s/T rebuilt specs per spec added: for List, 43 at T=256 and 86 at T=128 [I].
- **+50 specs** crosses 38 modules (16,326 specs) at T=128 [M].
- It pays off only together with per-function reuse (e), where just the moved specs would be
  rebuilt. Without e, reject it.

### e. Per-function reuse inside a dirty unit

**What the writer does** [V: `~/.elm/0.19.1/packages/the-sett/elm-mlir/6.0.0/src/Mlir/Bytecode/StreamEncode.elm`
(module doc; `collectAndEncodeOps`) and `IrSection.elm` (`encodeOp`, about line 405)]:
- Every top-level op is encoded **on its own, with no values in scope**.
- Operand value indices are local to the function. Isolated regions are separate, length-prefixed
  IR sections.
- The only non-local content in a function's bytes is these table indices:
  - the op-name index (`DialectSection.opIndex`);
  - the location index;
  - the attribute-dictionary index;
  - result and block-argument type indices;
  - block-argument location indices.
- The indices are append-only within one `StreamTables`. So a function's bytes are a pure
  function of the function **plus the table state before it**.

**So a function is self-contained modulo table indices.** Two ways to splice:

1. **Relocation (no bundle overhead).** Cache each function's bytes with *local* indices, plus the
   ordered list of table-entry keys it uses. At unit assembly, add all keys to the unit's
   accumulator and rewrite every index varint through a local-to-unit map, then recompute the
   section lengths of isolated regions, since varint widths change. This needs:
   - **An op-framing walker** in the bytecode package: name, mask, location, attributes, results,
     operands, successors, regions. No properties or use-lists are written, so it is small
     (estimate a few hundred lines) [I].
   - **A way to rebuild table entries from their cached form.** Entries are encoded only at
     `assembleModule`, from accumulator values found by an "entry key"
     [V: `AttrType.elm` module doc]. A function's cached entries must be values the accumulator
     can be re-fed: either the entry key must be parseable back into an entry, which is unverified,
     or an attribute/type serialiser is needed. Attribute/type entries reference each other and
     strings by index, but since they are re-encoded at assembly that is not a relocation problem.
   - **Cost:** the cache side stores per-function entry lists. In my proxy, per-function distinct
     table text summed over functions is **5.2×** the global table text (16.8 M against 3.2 M
     chars) [M: `q3e.out`, token proxy]. The **bundle is unchanged.**
2. **Per-function mini-modules** (the rejected "fragment per function"). Tables are 37.9 % of the
   bytecode (string 3.29 MB, attr/type 2.84 MB plus 0.30 MB offsets, IR 10.55 MB of 16.98 MB)
   [M: `q3e.out`]. At 5.2× table duplication the bundle grows by about 27 MB, to about **2.6×**.
   This matches part 04's "roughly twice the bytes".

**For comparison, part 04's own per-unit tables** (its C2 unknown): over the 533 part 04 units the
same proxy gives **1.63×** the global table text. That is roughly +3.6 MB, about +21 % on the
17 MB file [M: `q3e.out`, proxy; C2 must measure the real bytes].

**What e buys for part 05:** a dirty unit then needs nodes only for its *changed* specs. Unchanged
functions are spliced from bytes, so unit size stops mattering for re-translation. Residual risk:
a spliced function must not depend on anything that changed. That is what the per-spec slice
already decides, at per-spec instead of per-unit granularity.

### f. One fragment per family (all instances of one definition)

- 10,843 units with a median of 1 and a maximum of 3,767 (`List.foldl`). It does not bound the
  bad case: S1 rebuilds 8,443 specs [M].
- Its fragment count is about 20× part 04's.
- Reject it.

### Recommendation

1. **Part 04: change the unit rule to (a)**, k = nextPow2(ceil(specs per home / T)).
   - **T = 256:** 594 units, which keeps the 350 to 600 estimate. Maximum 289 specs per unit.
   - **Per edit:** e1 413, e2 833, S1 833 (against 11,070), S2 1,318 (against 3,991). The worst
     case is the rare boundary crossing: the whole module once.
   - **T = 128** halves these numbers again (845 units, maximum 159). Choose it only if C2 confirms
     the per-unit back-end cost: X5 measured module-aligned units as free at 272 to 327 units and
     X4 suggested 400 to 650, but nothing has been measured at 800+, and link time with many
     objects was not isolated [M: X5 "Limitations"].
   - Bucket *by symbol hash* stays, so grouping does not change code, and part 04 D2's "can be
     revisited without renaming" still holds.
2. **Part 05 M3: add per-function reuse by relocation (e)** as the structural remedy for "dirty
   units need all their nodes". It makes the number of specs rebuilt per edit about the number of
   *changed* specs plus the body-copy closure, whatever the unit size. Cost: an op-framing
   rewriter and a way to rebuild table entries from the cache. The bundle size is unchanged.
3. **Keep (b) as a candidate**, to be re-measured from mono-level edges (§5). On the MLIR proxy it
   is the most local option (a median of 12 to 40 rebuilt for a new List instance), and X5 shows
   modreq-like units lower well. Its open issues:
   - churn from new requesters (22 % of specs are shared);
   - the unit of an unchanged spec depends on other specs' references. Records hold those, but
     it adds a cross-spec dependency to the placement.
4. **Reject (d) and (f).**

## 4. Body-copy closure (Q4, finding F4)

**It cannot be computed from the dumps.** The monoKeys dump writes only the number of references
per spec (108,233 in total, mean 2.0) [M: D; V: `MonoKeys.elm:235`]. The references themselves
are in memory (`refs`, `MonoKeys.elm:1002`, `:1045`).

Inlining edges are invisible in any output, because the copied body is gone. Bytes-fusion copies
are also invisible.

**A proxy from the final MLIR** [M: `q4.out`; I as to meaning]: per part 04 unit,

| | median | p90 | max |
|---|---|---|---|
| foreign owner specs referenced | 36 | 137 | 2,286 (List#0) |
| foreign *nullary* specs referenced (constant-thunk candidates) | 2 | 13 | 56 |
| the same, closed over nullary-to-nullary references | 3 | 63 | 298 |

So the thunk part of the closure looks small: a handful per typical unit, and up to about 300.
The inlining part is unknown. Each inlining round can bring in new callees, up to 4 rounds [V:
`Config.elm:595` `postMonoFixpointIterations`].

## 5. Unknown without new instrumentation (for M0)

| # | Unknown | Instrumentation (module, what to dump) |
|---|---|---|
| U1 | Mono-level requester edges, needed for (b) exactly and to derive which new specs an instantiation creates | `Monomorphize/Solver/MonoKeys.elm:235`: write `r.refs` (the referenced filing keys) instead of their count. Optionally, per spec, the holders of the lambda-set members in its filing type (K4 keys) and the head of its first type argument. |
| U2 | Cost per spec (translation); constructor specs against functions | M0(b) per-item time census, keyed by filing key, in `processItem` (`Monomorphize.elm`). Also needed to turn the rebuilt-spec counts above into time. |
| U3 | Body-copy closure (F4) | (i) `MonoOpt/InlineSimplify.elm` `tryInlineCall` (`:5178`): log (caller spec, callee spec, round) on every inline. (ii) `GenerateMlir`: log each constant-thunk expansion and each bytes-fusion body copy (`Backend.elm:163` `withInlineBodies` consumers; `queueSkippedLambdas`) as (emitting spec, copied spec). All with stable symbols. |
| U4 | Extra dirty units from slice components 3 to 6 | part 04 C3's `slices.dump`, run over the edit corpus with units under each candidate rule |
| U5 | Real per-unit bytes and table duplication (my 1.63× is a text proxy) | C2: bytes per fragment, and its string and attr/type section sizes |
| U6 | Back-end per-unit cost above 327 units, and link time with 600 to 1,400 objects | X5 rerun with `a` at T = 256 and T = 128 |
| U7 | Whether an `AttrType` entry key can rebuild its entry (relocation, e) | read and test `AttrType.elm`'s key function; otherwise write a small serialiser |
| U8 | How often real edits cross a power-of-two boundary | U1's dump over the edit corpus (X1, X12, X13 edits) |

## 6. Caveats

- T is an older compiler build than D. Its owner specs (41.7k) are post-optimizer: constructor
  specs and merged specs differ.
- All b and Q4 numbers are proxies.
- The synthetic edits assume the listed new specs, taken from the source of `List.elm`,
  `Dict.elm` and `Array.elm`, and a random requester.
- The times use the average per-spec cost, which is unmeasured per item.

## 7. Files

Everything is under `/tmp/stable-ids/research2/units/`:

| Kind | Files |
|---|---|
| Shared loader | `common.py` |
| Q1 | `q1_distribution.py`, `q1.out` |
| Q2 and Q3 a, d, f | `q2q3.py`, `q2q3.out` |
| S5 proxy | `q2_ctor.py`, `q2_ctor.out` |
| Constructor census | `ctor.out` |
| MLIR to tables | `parse_mlir.py`, `map_modules.py`, giving `funcs-s3.tsv`, `owners-s3.tsv`, `nullary-s3.txt` |
| Q1 MLIR weight, Q3 b and c | `q3b_requester.py`, `q3b.out` |
| Q3 e | `q3e_sections.py`, `q3e_unit_tables.py`, `q3e.out` |
| Q4 | `q4_bodycopy.py`, `q4.out` |
