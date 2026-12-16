# Why ten benchmarks run faster on eco's JVM backend than on eco native

Date: 2026-12-13/14. Branch: eco-to-jvm. Research only: no source was changed.

## The question

the native-vs-JVM benchmark results (removed from design_docs/ on 2026-12-15; in git history) (section (c)) lists ten compute benchmarks
that run 3-7x faster on eco's JVM backend than on eco's native backend. Its "likely cause" column
was not profiled. This report finds out what the JVM compiles those workloads down to, what native
executes instead, and which techniques explain the gap.

## Method

- **Same front end on both sides.** Both programs were built from the same day's Stage 1 compiler
  (`guida.js`). That removes the front-end mismatch noted in the original report.
  - Native: `eco-boot-native` at `-O2`, linked against the `build`-preset runtime and kernels.
  - JVM: `eco make --output=bench.jar` under `test/jvm/eco-jvm-profile.json`, run on Temurin
    27.0.1.1+4 with default G1.
- **Machine.** A 24-vCPU Xeon 6521P VM with 15 GiB RAM. The original report used a 12-vCPU
  i5-12600H with 29 GiB. Here the JVM defaults to a 3.9 GiB max heap instead of 7.35 GiB, with
  more GC and compiler threads.
- **Assembly on both sides.**
  - Native: `sudo perf record` plus `perf annotate -M intel`, `objdump` on named symbols, and
    `--call-graph dwarf`.
  - JVM: `-XX:+PrintAssembly` with an `hsdis` built from OpenJDK's LLVM backend, plus
    `PrintCompilation`, `PrintInlining`, JFR, and perf with a `Compiler.perfmap`.
- **Counters and probes.** `perf stat` instruction, cycle and branch counts per element; uprobes for
  call counts; the runtime's GC statistics.
- **Attribution by experiment.** Three kinds of experiment, each recorded per workload:
  - JVM ablations: `-XX:-Inline`, `-XX:TieredStopAtLevel=1`, `-XX:-DoEscapeAnalysis`,
    `-XX:-EliminateAllocations`, `-XX:-UseTLAB`, `-XX:-UseSuperWord`, Serial/Parallel GC, `-Xmn`,
    targeted `CompileCommand=dontinline`, and `AlwaysPreTouch`.
  - Native variants: hand-edited MLIR re-lowered with the same `eco-boot-native`. A control
    re-lowering of the unedited MLIR gave a byte-identical binary.
  - Native runtime knobs: `ECO_HEAP_CONFIG` nursery sizes, and the GC thread count.
- **Who did the work.** One agent per workload, ten in all. Their full reports are reproduced in
  the appendix.

## Reproduction on this machine

Median ms. Native: warm-up 3, runs 11. JVM: warm-up 20, runs 15. One fresh process per run.

| workload | native | JVM | ratio here | ratio in report |
|---|---:|---:|---:|---:|
| cb-string-map-kernel | 97 | 15 | 0.15 | 0.15 |
| cb-bytes-map-lambda | 84 | 14 | 0.17 | 0.17 |
| levenshtein | 163 | 45 | 0.28 | 0.23 |
| ja-roundtrip | 82 | 23 | 0.28 | 0.27 |
| list-fold | 157 | 60 (26-61) | 0.38 | 0.15 |
| string-slice-large | 26 | 11 | 0.42 | 0.34 |
| dc-array-map-boxed | 104 | 47 | 0.45 | 0.31 |
| string-search-affix-rope | 149 | 78 (fastest 55) | 0.52 | 0.16 |
| fasta | 252 | 132 (97-132) | 0.52 | 0.33 |
| ctor-tokens | 86 | 65 (34-35 on reruns) | 0.76 | 0.37 |

The native times match the report. The JVM's spread is explained under "Measurement caveats".

## Summary

The JVM is not doing anything exotic.

- **Four workloads** are won by one JIT technique: inlining Java kernels and runtime code into the
  compiled Elm loop, together with type speculation and scalar replacement. In each case the native
  side is held back by something that can be fixed ahead of time.
- **Six workloads** are explained by eco-side choices that have nothing to do with the JIT:
  - native chunked lists allocate on every traversal step;
  - native's nursery is far smaller than G1's young generation, and the median hides G1's pauses;
  - the Java runtime caches a flattened rope.

In six of the ten, a native variant or a runtime setting was built and measured, and it closed most
or all of the gap. None of the fixes found needs profile feedback or a JIT.

| workload | native → JVM ms | instructions per unit, native vs JVM | main cause | native, fixed (ms) |
|---|---|---|---|---|
| cb-string-map-kernel | 97 → 15 | 159 vs 20.5 per char | `Char.toUpper` kernel not marked GC-leaf; out-of-line string builder | **40** with the leaf fact; est. 15 with an inline builder |
| cb-bytes-map-lambda | 82 → 14 | 188 vs 41 per round | 4 opaque `elm_bytebuffer_data/len` calls per round; a `Just` allocated per decode | **55** without the `Just`; est. 15-20 with the helpers inlined |
| ja-roundtrip | 82 → 23 | 1,795 vs ~470 per iteration | heavy C++ Json.Auto/TypeGraph kernels, kernel allocation path, generic `==` | not built |
| string-slice-large | 26 → 10 | 392 vs 133 per slice | dead closure-intern call, 15 forwarding checks per slice, Java caches 1-char strings | not built; est. 8-9 ns vs 14.3 (JVM 5.6) |
| levenshtein | 163 → 45 | ~267 vs ~127 per cell | chunked lists: each `x :: rest` step allocates a 32 B view out of line | **68** with plain cons cells |
| fasta | 249 → 94 | ~70 + 2×230 vs ~40 per list node | the same chunk-view allocation, in `Fasta.pick`'s table walk | **93** with plain cons cells (JVM 91) |
| list-fold | 157 → 24 | fold: 28 vs ~35 per element | nursery too small; `List.range` lowered to out-of-line scratch pushes | **45** with a 256 MiB eden; **28** with an inline cons loop too |
| dc-array-map-boxed | 104 → 47 | map loop: 36 vs ~44 per element | nursery sizing only | **47** with a 512 MiB nursery |
| ctor-tokens | 86 → 35 | compiled code roughly level | nursery sizing; the median hides G1's pauses | **33-35** with a 256 MiB nursery |
| string-search-affix-rope | 148 → 55 | ~1,020 rope-walk steps per round vs ~10 instructions per test | Java caches a flat copy of the rope; native walks a 252-deep rope per call | not built; est. ~41 |

Bold figures were measured; the rest are estimates from the profiles. IPC is high on both sides in
every workload (about 4.5-6), so the time gaps follow the instruction-count gaps.

## The techniques, one by one

### 1. Inlining across the kernel boundary (the one JIT technique that matters)

The Java kernels and runtime are bytecode, so C2 inlines them into the Elm loop. eco's kernels and
runtime helpers are opaque C++ calls, or LLVM statepoints that cannot be inlined.

With inlining off, the JVM falls to native's level or behind it:

| workload | JVM default | `-XX:-Inline` | C1 only | native |
|---|---:|---:|---:|---:|
| cb-string-map-kernel | 15 | 85 | 114 | 97 |
| cb-bytes-map-lambda | 14 | 1,002 | 613 | 82 |
| ja-roundtrip | 23 | 152 | 161 | 82 |
| string-slice-large (size 26,000) | 97 | 510 | 484 | 249 |
| levenshtein | 45 | 112 | 156 | 163 |
| list-fold | 24 | 50 | 49 | 157 |
| ctor-tokens (fastest) | 33 | 76 | 78 | 84 |

In the native code the barrier takes several forms:

- **A missing fact.** `Elm_Kernel_Char_toUpper` has no `eco.gc_leaf`, because Char has no row in
  `compiler/src/Compiler/IR/Kernel/Facts.elm`.
  - So a 7-instruction wrapper becomes a GC statepoint. RS4GC runs before the LLVM optimiser, so it
    cannot be inlined.
  - Three roots are spilled around the call.
  - `SpanGCSafety` re-derives the string cursor from the heap object twice per character. Each
    derivation is a header load, a forwarding check, a 20-way kind switch through an indirect jump,
    then a view-backing load, another forwarding check and a `bzhi`.
  - Adding the attribute by hand took the workload from 97 to 40 ms.
- **Opaque runtime helpers.** These are out-of-line calls in the hot loop:
  - `elm_bytebuffer_data` / `elm_bytebuffer_len`: 4 calls per decode round;
  - `eco_string_scratch_push_cp`: one per character, a thread-local `std::vector<u16>::push_back`
    with `_GLIBCXX_ASSERTIONS`;
  - `eco_cons_head_char` / `eco_cons_head_i64`: primitive head reads are always calls;
  - `eco_utf8_strings_enabled`: a 3-instruction getter.
- **Heavy C++ kernels.** In ja-roundtrip, `tg::view` default-constructs and copies a 96-byte struct,
  and calls `tg::graph()` three times out of line. There are at least 32 C++ calls per iteration,
  and about 90 % of native samples are in C++.

C2's loop for `String.map Char.toUpper` (cb-string-map-kernel) is about 16 instructions per
character, unrolled twice, with no calls:

```
movsx  r9d, byte ptr [r10 + rdx + 12]   ; Latin-1 byte[] load (codePointAt, inlined)
cmp    r9d, 128 ; jae -> trap           ; toUpper inlined: ASCII?
lea    r8d, [r9 - 97] ; cmp r8d, 26     ; 'a'..'z'
add    r9d, -32
test   r9d, r9d ; jl -> trap            ; appendCodePoint inlined
cmp    r8d, 128 ; jge -> appendWide
cmp    edi, eax ; je  -> grow           ; n == b.length
mov    r8, qword ptr [rsp + 56]         ; builder's byte[] (scalar-replaced builder)
mov    byte ptr [r8 + r13 + 12], r9b    ; store
... unrolled copy 2 ...
```

Native's loop for the same workload re-derives the leaf's data pointer twice per character:

```
movzx  edi,BYTE PTR [rbx]          ; read char
mov    ecx,DWORD PTR [r14]         ; leaf header
cmp    edx,0x1b                    ; forwarded?
cmp    edx,0x13                    ; kind 3..22?
jmp    rdx                         ; indirect jump per char
mov    rcx,QWORD PTR [rax+0x8]     ; view -> backing
mov    edx,DWORD PTR [rcx]         ; backing header
cmp    eax,0x1b                    ; forwarded?
bzhi   rax,QWORD PTR [rcx+0x8],rax ; large body ptr
...    call Char_toUpper_$_2567     ; statepoint, 3 roots spilled
...    call eco_string_scratch_push_cp
```

### 2. Type speculation with deoptimisation

C2 replaces generic multi-shape code with a single class check that falls back to an uncommon
trap. Native runs every shape behind jump tables, and every heap read carries a forwarding check.

- In ja-roundtrip, the 1,107-bytecode `runDecoder` compiles to 194 instructions: only the profiled
  case is kept.
- In string-slice-large, every object costs one class-pointer compare.
- Native's string code there dispatches through 2 jump tables and runs 15 forwarding checks per
  slice. Invariant HEAP_006 says forwarding headers exist only during GC pauses, yet the check runs
  on every mutator read, even of objects allocated a few instructions earlier.

Part of this is AOT-reachable: a string op's result shape is often known statically at the next
op.

### 3. Escape analysis / scalar replacement (decisive once, minor elsewhere)

| workload | default | `-XX:-DoEscapeAnalysis` |
|---|---:|---:|
| cb-bytes-map-lambda | 14 | 221 (12 objects per round all removed) |
| ja-roundtrip | 23 | 37 |
| levenshtein | 45 | 52 |
| string-slice-large | 97 | 104 |
| cb-string-map-kernel | 15 | 17-18 |
| list-fold, dc-array-map-boxed, fasta, ctor-tokens | — | no change |

On the JVM, escape analysis removes the cost of the non-fused Bytes decoder and the closures it
builds. eco native already fuses that decoder, so it builds no closures. Native loses here because
its fused decoder returns a `Maybe`: one `Just` is allocated per decode and immediately tag-tested.
The remaining native equivalents are local MLIR folds:

- the `Just` in cb-bytes-map-lambda (folding the case into the `scf.if`: 82 → 55 ms);
- the dead `(bs, prev)` tuple in levenshtein (est. 7-9 ms).

### 4. Inline allocation everywhere, including inside runtime code

Compiled Elm already bump-allocates inline on native, in about 7 instructions. The C++ runtime and
kernels do not. Every kernel allocation goes through `eco_alloc_with_roots` →
`NurserySpace::allocate` → `initHeaderForTagSlow` → `Allocator::wrap`: about 100-230 instructions
and up to 5 calls. On the JVM the same allocations are inline TLAB bumps; `-XX:-UseTLAB` costs it
5-6x on every allocation-heavy workload.

This allocation path is what makes chunk views (fasta, levenshtein), Json.Auto objects (ja-roundtrip)
and scratch builders expensive.

### 5. Young-generation size (GC policy, not code)

- **The sizes.** eco's eden is 64-96 MiB. G1 grows its young generation to 1.2-2.5 GB to meet its
  GC-time goal.
- **What happens natively.** When a run's live data (a 4.4 M-element list, 1.4 M records, 2 M
  tokens) is bigger than eden, it is copied by 2-4 minor GCs per run. With `promotion_age=1`, half
  of it is copied again into the old generation, and no major GC ever runs.
- **Evidence:**
  - With eco's young size, the JVM is as slow as native: list-fold takes 152 ms with
    `-Xmn64m`, dc-array-map-boxed 176 ms with a 96 MiB young generation and one GC thread.
  - With a 256-512 MiB nursery set through `ECO_HEAP_CONFIG`, native matches the JVM: list-fold
    45 ms, dc-array-map-boxed 47 ms, ctor-tokens 33-35 ms. CPU per run drops 6-7x and RSS drops
    (dc-array-map-boxed: 2.5 GB to 0.45 GB).
- **Parallel GC on list spines.** It barely helps on either side. eco's 8 minor-GC threads make the
  pause only 1.2x shorter for 3.3x the CPU. G1 with 18 threads had 400-900 ms young pauses on
  dc-array-map-boxed, which the agent attributes to work stealing on long cons chains (inferred,
  not isolated).

### 6. Object size

JDK 27 turns compact object headers on by default:

| object | JVM | eco |
|---|---:|---:|
| cons cell | 16 B | 24 B |
| record | 24 B | 32 B |
| Array leaf | 144 B | 272 B |

This is worth about 9 ms on dc-array-map-boxed (`-XX:-UseCompactObjectHeaders`: 47 → 56 ms). eco's
per-record 8-byte kind word could be dropped where field kinds are static.

### Not contributing

- **Vectorisation:** none in any hot loop, and `-XX:-UseSuperWord` changed nothing. SuperWord gives
  up on loops whose exits are uncommon traps.
- **Loop unrolling:** 2x in one loop, and `LoopUnrollLimit=0` changed nothing.
- **Intrinsics:** only `vectorizedMismatch`, in affix-rope, which follows from the flat-copy cache.
- **OSR:** not a factor.

## The eco-side causes

### A. Chunked lists allocate on traversal (fasta, levenshtein; part of list-fold)

- **Where the chunks come from:**
  - `List.reverse` (the `eco.list.reverse` template) and `++` (`__eco_list_append_k3`) build chunk
    chains. The inline `List.reverse` template chunks even when the runtime flag
    `eco_g_list_chunks` is off. That is inferred from a byte-patched binary.
  - Short lists (n >= 4) are chunked too.
- **Why traversing them allocates:**
  - In a user-written `x :: rest` loop, each tail becomes `eco_list_tail_hybrid` → `listTailOf` →
    `consChunkView`. That is a new 32-byte view per element, through the out-of-line allocation
    path above.
  - `EcoListCursor` rejects loops whose tail has two uses. `Fasta.pick` uses its tail twice: once
    for the `[ (c, _) ]` lookahead test, once for the recursion.
  - Two identical `eco.project.list_tail` ops are not merged, so each node allocates two views.
- **Scale in fasta:** 16.36 M views per run, 499 MiB, 98.9 % of runtime allocations and 76 % of all
  instructions executed.
- **Measured fixes:**

| variant | fasta | levenshtein |
|---|---:|---:|
| original | 249 | 163 |
| tail taken once | 176 | — |
| plain cons cells | 93 (JVM 91) | 68 (JVM 45) |

- **Size-dependent representation:** `chunkChainFits` uses a chunk chain only if the list fits in a
  quarter of eden, otherwise separate cons cells. That switch is the "steps" the README mentions:
  list-fold runs faster at 3.0 M than at 2.2 M.

### B. Out-of-line scratch builders (list-fold, ctor-tokens, cb-string-map-kernel)

- **List.range.** `EcoListTemplate` replaces eco's own inline cons loop for `List.range` (15
  instructions, 0 calls per element) with a call to `eco_scratch_push_scalar` per element, which in
  turn calls `vector<u8>::emplace_back`. It then finishes through `eco_scratch_finish` →
  `ListChainWriter::put`. That is 100+ instructions and 3-6 calls per element.
  - list-fold: 45 → 28 ms with the plain cons loop restored.
  - ctor-tokens: about 7.5 ms of `List.range`.
- **String.map.** It pushes u16s into a thread-local vector, then runs an OR pass and a scalar
  narrowing copy that reloads the vector bounds on every byte. C2 writes bytes straight into a
  buffer pre-sized to the input and hands it over without a copy.
  - A microbenchmark of the real builder: 2.0 ns/char, against 0.37 for direct byte stores.

### C. Nursery policy (list-fold, dc-array-map-boxed, ctor-tokens)

- Eden grows once (to 192 MB) and is capped at 384 blocks. It does not follow the survival rate.
- `promotion_age=1` copies long-lived data twice.
- Major GC is triggered relative to a 20 GiB cap, so dead promoted data piles up. That is native's
  1.4-2.5 GB RSS on these workloads.

### D. Different kernel algorithms on the Java side

- **affix-rope.** `EStrs.startsWith`/`endsWith` flatten the rope once into a cached `byte[]`
  (`ERope.flat`, +1 MiB) and call `Arrays.equals`.
  - Native walks a left-deep rope about 252 nodes deep on every call (`acc ++ chunk` never
    rebalances): 1,020 walk steps per round, 72 % of samples.
  - Even C1-only, the JVM is at 32 ms.
  - Native already has the same cache (M1, `searchHaystack`), but only `indexes`/`split` use it.
  - Either way this defeats the benchmark's purpose (`plans/string-rope-search-in-place.md`).
- **string-slice-large.** Java returns a cached 1-char ASCII string for `String.left 1`; native
  allocates and copies.
- **ja-roundtrip.** The Java port runs the same algorithm as the C++ one, so this is not an
  algorithm difference. The gap there is the C++ kernels' shape and their allocation path.

### E. Codegen debris visible in the native asm

- **A dead `eco_intern_closure0` call** per call of the enclosing function, in string-slice-large and
  ja-roundtrip (about 12 % of string-slice-large). LLVM keeps it because it is a statepoint.
- **Generic `Utils.equal`** (about 290 instructions) where the JVM profile's `valueEqTypes` gives a
  per-type `==` that C2 reduces to one compare. `valueEqTypes` is set in the JVM profile only.
- **Repeated forwarding and tag checks** on the same header, TLS allocation-pointer reload and
  store per cell, and spills around non-leaf calls.

## Measurement caveats in the original comparison

- **The median hides G1's GC.** G1 collects only every 5-20 runs, so the median run of 15 often has
  no pause. ctor-tokens' mean per run was 61 and 85 ms in two JVM processes, against a 35 ms
  median and native's 86. In ja-roundtrip a hidden young GC averages about 4 ms per run.
- **JVM bimodality is first-touch page faults.** After G1 grows the heap, runs allocate into
  never-touched memory and take 2-3x longer until the next young GC recycles it.
  `-XX:+AlwaysPreTouch` removes it in list-fold, fasta and affix-rope.
- **affix-rope has moved on this branch.** The current Java runtime hashes new strings at build time
  with a table-driven CRC32C (`EStrs.append` → `composeTwo` → `crcBytes`). That is 38 of its 54 ms.
  As built, the JVM is now slower than native on `string-search-affix-flat` (133 vs 114 ms) and
  `-utf8` (185 vs 98 ms). Natively the same hash uses the hardware `crc32` instruction.
- **ja-roundtrip's description is wrong.** Each iteration does constant work: the encoded value is a
  view, and the decoder at the same type returns it directly. "Encode the 20,000 rows … size times"
  misstates what is measured.
- **CPU time differs from wall time.** On allocation-heavy workloads the JVM sometimes uses many
  times native's CPU (dc-array-map-boxed: 44-180 CPU-seconds per process under G1).

## What native would need, ranked across the ten

None of these needs a JIT or profile feedback.

1. **Make list traversal allocation-free.** Accept tails with two uses (lookahead) in
   `EcoListCursor`, merge duplicate `list_tail`/`list_head` projections, and don't chunk short or
   primitive lists (or honour `eco_g_list_chunks` in the inline `List.reverse` template). At minimum,
   inline the `consChunkView` allocation.
   - Measured: fasta 249 → 93, levenshtein 163 → 68.
2. **Adaptive nursery sizing** from the survival rate, avoiding a second copy of long-lived
   survivors, and a major-GC trigger on promoted-bytes growth. This trades RSS and pause time.
   - Measured: list-fold 157 → 45, dc-array-map-boxed 104 → 47, ctor-tokens 86 → 33-35, with less
     CPU and RSS.
3. **Complete the kernel GC-leaf facts.** Start with a Char row in `Kernel/Facts.elm`.
   - Measured: cb-string-map-kernel 97 → 40.
   - Audit the other pure kernels for the same omission.
4. **Inline fast paths for runtime helpers**, or make them header-only or non-statepoint leaves:
   - the Bytes cursor (`elm_bytebuffer_data/len`), primitive list head reads, and
     `eco_utf8_strings_enabled`;
   - a header-inline bump allocator for C++ kernels.
   - Estimated: cb-bytes-map-lambda 55 → 15-20; ja-roundtrip about −20 ns/iter.
5. **Inline builders.** Restore inline cons loops for `List.range` and similar templates; give
   `String.map/filter` a byte buffer pre-sized to the input.
   - Measured: list-fold 45 → 28.
   - Estimated: cb-string-map-kernel 40 → about 15.
6. **Local MLIR folds:**
   - fold a `case` on a just-built `Maybe` into the branches (measured: cb-bytes-map-lambda 82 → 55);
   - fold a tuple whose only uses are projections (levenshtein, est. 7-9 ms);
   - delete capture-free closure interning, or emit it as a constant (string-slice-large about 12 %).
7. **Per-type `==` natively**, using the `type_id` that `valueEqTypes` already attaches, or at least
   an identity check before the generic walk.
8. **String kernels:**
   - make `startsWith`/`endsWith` independent of rope depth (the M1 flat cache, or a stack-free
     descent);
   - cache 1-char ASCII strings;
   - skip forwarding checks where HEAP_006 rules them out (needs a GC design check).
9. **Smaller objects.** Drop the per-record kind word when field kinds are static.

### Done since (2026-12-14)

`plans/native-perf-gaps-from-jvm-study.md` worked through this list on eco native, one change at a
time (`benchmarks/native-perf-loop.md`). These are medians in ms against its own baseline; the
GC-bound three are means.

| workload | before | after |
|---|---:|---:|
| cb-string-map-kernel | 94 | 19 |
| cb-bytes-map-lambda | 83 | 9 |
| ja-roundtrip | 81 | 51 |
| string-slice-large at 26,000 | 256 | 153 |
| levenshtein | 163 | 33 |
| fasta | 253 | 85 |
| list-fold | 162 | 32 |
| ctor-tokens | 88 | 23 |
| string-search-affix-rope | 148 | 28 |
| dc-array-map-boxed | 105 | 106 |

dc-array-map-boxed is unchanged, because its gap is nursery size, which was left to a separate
experiment. The whole suite improved by −15.7 % (geometric mean), and the self-build by about 8.6 %.

What each item became:
1. **List traversal:** done (lookahead tails, merged projections, plain cons for short lists).
2. **Nursery sizing:** not done (separate experiment). The P10 diagnosis is in the plan.
3. **GC-leaf facts:** done.
4. **Runtime fast paths:** done.
5. **Inline builders:** done.
6. **MLIR folds:** done.
7. **Equality:** the identity check and a fast path for same-constructor Customs are done; per-type
   `==` is a design note (`plans/type-specialised-equality.md`).
8. **String kernels:**
   - `startsWith`/`endsWith` and the rope cache: done.
   - Shared one-unit strings: done.
   - Forwarding checks: removed from compiled code. This left one cost: prng +36 %, a
     store-forwarding hazard.
9. **Smaller objects:** a design note (`plans/compact-custom-record-headers.md`).

Constant data in function bodies is now built once (CAF hoisting's data-only mode), which took
ctor-tokens from 80 to 23 ms.

## Bugs found in passing

- **`buildBalancedRope` (`StringOps.cpp:585-625`)** merges while `top <= next` and should merge
  while `top >= next`. As a result, `String.concat`/`join` results above 128 Ki units become a
  chain, not a balanced rope.
- **JVM runtime (affix-rope):** the table-driven CRC32C at string build makes the JVM 1.3-1.9x
  slower than native on the affix-flat/-utf8 workloads. It should use `java.util.zip.CRC32C`
  (intrinsified) or skip hashing at build.

## Confidence

- **Measured:** every time, counter and ablation figure in this report, every bold "native, fixed"
  figure, the GC statistics, and the assembly excerpts.
- **Estimated from profiles:** the non-bold fix figures, and the split of residual gaps.
- **Not fully proven:**
  - why the forwarding checks are emitted on mutator reads;
  - the G1 work-stealing explanation;
  - that the inline `List.reverse` template ignores the chunks flag;
  - the exact runtime change that moved the affix-rope figure. The original report's
    `eco-runtime.jar` md5 was `7bcd05d9…`; today's is `8bb2582d…`.

---

# Appendix: the ten per-workload reports

The reports below are reproduced as the agents wrote them. `$W` in them refers to the session
scratch directory `/tmp/claude-1000/s/242787809827/scratchpad/jvmfast/` (and its `work/<workload>/`
subdirectories). That directory held the frozen artifacts, profiles, assembly dumps and variant
binaries, and may since have been cleared.


---

## Appendix: cb-string-map-kernel


Scratch dir: `W=/tmp/claude-1000/s/242787809827/scratchpad/jvmfast/work/cb-string-map-kernel`.
All timed or profiled runs were done under `flock $W/../../heavy.lock`.

### 1. Workload

`/work/examples/benchmarks/src/CallbackShapes.elm:170-200` (`benchStringMapKernel`, Bench.elm:329, size 800):

```elm
lowerA = String.repeat (m // 10) "abcdefghij"   -- m = 20000
...
rounds size (\r -> let (lower, upper) = if modBy 2 r == 0 then (lowerB, upperB) else (lowerA, upperA)
                   in if String.map Char.toUpper lower == upper then 1 else 0)
```

Each round runs `String.map Char.toUpper` over 20,000 ASCII letters, then compares the result
with a 20,000-char literal. One timed run is 800 rounds, so 16 M chars.

Times on this machine (fresh processes, median/fastest ms):

| side | runs | ms |
|---|---|---|
| native `bench` (3/11) | 3 processes | 98/97, 98/97, 98/96 |
| JVM (20/15) | 3 processes | 15/14, 15/14, 15/14 |

That is 6.06 ns/char native against 0.94 ns/char on the JVM: **6.5x**.

Hardware counters (`perf stat`; native over the whole process, which is 99.9 % this loop; JVM as
the difference between a 115-run and a 15-run process, so JIT and startup cancel; 224 M chars and
1.6 G chars respectively):

| per char | native | JVM (C2) | ratio |
|---|---:|---:|---:|
| instructions | **159** | **20.5** | 7.8x |
| cycles | 25.8 | 4.0 (all threads, includes GC) | 6.4x |
| branches | 32 | 5.6 | |
| L1D loads / stores | 35.5 / 16.1 | 1.6 / 1.0 | |
| IPC | 6.2 | 4.5 | |

The gap is all instruction count. IPC is very high on both sides, there are no branch misses
(0.01 %), and nothing waits on memory.

### 2. Native side

#### 2.1 Profile

`tools/native-perf.sh` (cycles, `prof/native-cbsm3.top.txt`) next to `perf record -e instructions:u`
(`$W/ninsn.data`):

| symbol | cycles % | instr % | instr/char |
|---|---:|---:|---:|
| `Bench_lambda_1716$cap` (the inlined map template) | 57.8 | 61.0 | 97 |
| `eco_string_scratch_push_cp` (out-of-line call, 1 per char) | 21.0 | 22.6 | 36 |
| `eco_string_scratch_finish` (1 per round) | 12.4 | 10.1 | 16 |
| `Char_toUpper_$_2567` (out-of-line call, 1 per char) | 4.1 | 5.3 | 8 |
| LOS alloc/free, GC, kernel | <2 | <1 | |

#### 2.2 What the MLIR says

`bench.native.txt.mlir:121445`: the lambda is
`eco.string.map(papCreate Char_toUpper) <{callee = @Char_toUpper_$_2567}>`. The callee is a
**direct, known symbol**. `EcoSpanTemplate.cpp` (`StringTemplateExpander::templ`, kSMap, about
lines 318-390) expands it inline into the lambda as a leaf walk: an `eco.string.shape` test, then
for each rope leaf a u8 or u16 cursor loop. Each step does `eco.span.read_char`, then `call
Char_toUpper_$_2567`, then `call eco_string_scratch_push_cp(cp)`. After the walk it calls
`eco_string_scratch_finish(mark)`.

**The report's hypothesis ("a generic closure call per character") is wrong.** There is no closure
call: the papCreate is interned once per round (`eco_intern_closure0`) and is never applied. The
per-char call is a *direct* `call Char_toUpper_$_2567`.

Input form: `String.repeat` builds each 20,000-char input as a rope (`STRING_APPEND_ROPE_MIN` = 16 K,
AllocatorCommon.hpp:134) of two all-ASCII UTF-8 leaves (9,760 + 10,240 bytes; inferred from
repeatHelp's doubling). The hot jump-table targets show each leaf is a `Tag_StringUtf8View` (0x15)
whose backing is a `Tag_LargeByteHeader` (0x14) body, read with `bzhi ..., 43`. So the native input
is **1 byte per char, the same density as the JVM's Latin-1 `byte[]`**, and string representation
is not a factor on the input side. On the output side native pushes **u16 units** into a
`std::vector<u16>` and narrows them to bytes in `finish`; the JVM writes bytes straight away.

#### 2.3 Why the lambda alone costs 97 instructions per char

`Char_toUpper_$_2567` is the Elm wrapper the front end generates
(`compiler/src/Compiler/GenerateMlir/StringSpan.elm:915 charCase`): an ASCII fast path with a
fallback to `eco.call @Elm_Kernel_Char_toUpper`. That kernel declaration
(`bench.native.txt.mlir:136615`) **has no `eco.gc_leaf`**, because Char has no row in
`compiler/src/Compiler/IR/Kernel/Facts.elm`. So:

1. `Char_toUpper_$_2567` is not GC-free. Every call to it is an `llvm.experimental.gc.statepoint`
   with three live GC pointers (`bench.ll`, lambda line 514: `gc-live(%59, %.0616700, %.0617699)`).
2. RS4GC runs **before** the LLVM optimizer, both per partition (EcoBackend.cpp:747-752, "It runs
   before optimization here, as everywhere else") and in the whole-module path. A statepoint call
   cannot be inlined, so a 7-instruction function stays an out-of-line call with spills and reloads
   around it.
3. `SpanGCSafety` (SpanToLLVM.cpp:403-) counts that call as a GC point (`mayCollect`: it is not
   `eco.callee_gc_leaf`). The raw-pointer cursor into the leaf therefore has to be **re-derived
   from the leaf object after every char**: before the call it is turned into an offset from a
   freshly derived base, and after the call the base is derived again and the offset added. Each
   derivation is the full `eco_string_data` inline sequence: header load, forwarding check, switch
   over 20 string kinds (indirect `jmp`), then for a view the backing load, the backing header,
   another forwarding check, a compare chain, `bzhi` of the large body pointer, an indirect-flag
   test, and the add. `eco_string_scratch_push_cp` is a plain non-statepoint call, but it does
   write memory, so LLVM cannot reuse the derivation from the previous iteration.

Hot loop of the original exe (`perf annotate -M intel`, `prof/native-cbsm3.annotate.txt`, cycle %):

```
    0.93 : 9ee3de: movzx  edi,BYTE PTR [rbx]        ; read char (u8 cursor)
    1.44 : 9ee3e1: test   r14b,0x4                  ; --- derivation #1 of the leaf data ptr
           9ee3eb: mov    ecx,DWORD PTR [r14]       ; leaf header
    2.89 : 9ee3f6: cmp    edx,0x1b                  ; forwarded?
    1.56 : 9ee404: add    edx,0xfffffffd
    1.11 : 9ee407: cmp    edx,0x13                  ; kind in 3..22 ?
    1.93 : 9ee410: lea    rsi,[rip+...]             ; jump table
    3.20 : 9ee41b: add    rdx,rsi
    5.98 : 9ee41e: jmp    rdx                       ; indirect jump per char
    4.40 : 9ee426: mov    rcx,QWORD PTR [rax+0x8]   ; view -> backing
           9ee42f: mov    r12d,DWORD PTR [rax+0x10] ; view offset
           9ee433: mov    edx,DWORD PTR [rcx]       ; backing header
           9ee43a: cmp    eax,0x1b                  ; forwarded?
    0.98 : 9ee448: cmp    eax,0xe
    4.07 : 9ee451: cmp    eax,0x14                  ; LargeByteHeader
    0.27 : 9ee5bd: bzhi   rax,QWORD PTR [rcx+0x8],rax ; large body ptr
    0.27 : 9ee5c3: test   edx,0x10000
    0.51 : 9ee5ce: add    rax,r12
    0.69 : 9ee482: inc    rbx                       ; advance cursor
    0.98 : 9ee485: mov    r12,rbx
           9ee488: sub    r12,rax                   ; cursor -> offset
    4.45 : 9ee48b: mov    r13,r15
           9ee48e: sub    r13,rax                   ; end -> offset
           9ee491: mov    rax,QWORD PTR [rbp-0x48]  ; shuffle 3 GC roots through stack slots
           9ee495: mov    QWORD PTR [rbp-0x40],rax
           9ee499: mov    rax,QWORD PTR [rbp-0x58]
           9ee49d: mov    QWORD PTR [rbp-0x38],rax
           9ee4a1: mov    QWORD PTR [rbp-0x50],r14
    0.60 : 9ee4a5: call   64f5b0 <Char_toUpper_$_2567>   ; statepoint
    1.22 : 9ee4aa: mov    r14,QWORD PTR [rbp-0x50]  ; reload relocated roots
    6.11 : 9ee4b2: mov    QWORD PTR [rbp-0x48],rcx
           ...
           9ee4c8: mov    edx,DWORD PTR [r14]       ; --- derivation #2 (same sequence again)
   22.97 : 9ee4dc: mov    esi,edx                   ;   (skid: the header load after the return)
    3.18 : 9ee4f8: add    rsi,rdi
    0.82 : 9ee4fb: jmp    rsi                       ; second indirect jump per char
    5.60 : 9ee50a: test   rdi,rdi                   ; view -> backing -> ... -> bzhi
    5.13 : 9ee604: mov    cl,0x2b
    0.65 : 9ee3c2: add    r12,rcx                   ; offset -> cursor
    0.98 : 9ee3c5: add    r13,rcx
    4.85 : 9ee3ca: call   3f8d80 <eco_string_scratch_push_cp>
    2.98 : 9ee3d2: mov    r15,r13
    1.36 : 9ee3d8: je     9eec46                    ; leaf end?
```

Per char: about 97 instructions in the lambda (measured), 2 indirect jumps, 2 direct calls, about
14 loads of heap headers and fields, and 5 spill stores plus 5 reloads for the GC roots.

`Char_toUpper_$_2567` (8 instructions per char) is cheap in itself; what hurts is having to call it:

```
64f5b0: cmp edi,0x7f ; ja slow ; lea ecx,[rdi-0x61] ; lea eax,[rdi-0x20] ; cmp ecx,0x1a ; cmovae eax,edi ; ret
```

`eco_string_scratch_push_cp` (RuntimeExports.cpp:5250) costs 36 instructions per char. It is a
`std::vector<u16>::push_back` on a `thread_local`, compiled with `-D_GLIBCXX_ASSERTIONS`
(build.ninja, `build` preset). The common path is 6 pushes and 6 pops of callee-saved registers,
a `fs:` TLS access with a TLS-init guard byte, a `c >= 0x10000` test, an end==capacity test, a
2-byte store, the `size` store, and the assertion `cmp`. Cycle hot spots are `push rbp` 15.9 %,
`mov rax, fs:0` 20.3 %, the store `mov WORD PTR [rbx],r12w` 15.4 %, and `pop rbx` 15.1 %.

`eco_string_scratch_finish` costs 16 instructions per char. The OR reduction over the units is
vectorised, but the narrowing copy is scalar, and on every byte it **re-reads the vector's
begin/end and repeats the `_GLIBCXX_ASSERTIONS` bounds check**, because the `u8` store may alias
the vector's fields:

```
  6.93 : 3f94b0: lea    rdi,[r12+rsi*1]
 10.13 : 3f94b7: mov    rbx,QWORD PTR [r14-0x320]   ; u.end   (TLS vector, reloaded per byte)
  6.00 : 3f94be: mov    rax,QWORD PTR [r14-0x328]   ; u.begin
 19.45 : 3f94c8: sar    rbx,1                        ; size()
  5.89 : 3f94cb: cmp    rbx,rdi ; jbe assert_fail     ; operator[] assertion
  6.09 : 3f94d7: movzx  eax,BYTE PTR [rax+rsi*2]
  7.03 : 3f94db: mov    rdi,QWORD PTR [rsp+0x8]     ; out.dst reloaded
  7.04 : 3f94e0: mov    BYTE PTR [rdi+rsi*1],al
```

It also adds a second pass over the data (u16 scratch, then u8 out), and the result goes into a
fresh large object (`allocAsciiOut`, LOS).

#### 2.4 GC

Native GC statistics at exit (`$W/native.out`): 3 minor GCs, **1.48 ms in total out of 1.40 s**
(99.9 % mutator), no major GC. The 11,200 results of 20 KB each go to the large-object path
("Direct old-gen bytes 216.85 MB"), and the minor sweeps free 186.6 MB of large bodies. LOS
`tryAllocate`/`free` are 0.3 % of cycles. **GC and allocation play no part in the gap.**

### 3. JVM side

#### 3.1 Compiles and inlining

`-XX:+PrintCompilation` (`$W/jvm-pi.log`): `EStr::codePointAt`, `Char_toUpper_$_2567`, and
`EStrBuilder::appendCodePoint` reach tier 4 on their own. Then `Bench_lambda_1716$cap` gets a
C2 OSR compile at bci 106 (the char loop) and a normal C2 compile. In a long run, C2 compiles the
driver `_tail_mono_inline_4156_31955$cap` with the lambda inlined into it. That driver holds
89.7 % of perf samples (`prof/jvm-cbsm2.top.txt`); `vectorizedMismatch_stub` (the `==`) holds 2.5 %.

`PrintInlining` for the lambda: `StringLoops::flat` and `length` are inlined;
`EStr::codePointAt`→`unitAt` inline (hot); `Char_toUpper_$_2567` inline (hot);
`StringLoops::append`→`EStrBuilder::appendCodePoint`→`appendUnit` inline (hot);
`EStrBuilder::<init>` inline; `EStrBuilder::build` inline (hot); `Rt::stringEq` inline, but
`EStrs::equal` is not ("too big"), so it is a call that ends in the `vectorizedMismatch` intrinsic.
(The "failed to inline: callee is too large" lines in the log are from the earlier C1 or
low-frequency compiles.)

The JVM lowering of the same op (`EcoToJvmString.cpp`; javap of `P13.Bench_lambda_1716$cap`)
first calls `StringLoops.flat` (a rope is flattened once and the result cached), then
`new EStrBuilder(len)`, sized to the input. The loop is `codePointAt` → `invokestatic
Char_toUpper` → `StringLoops.append`, and the result comes from `build()`. All of it is plain
bytecode that C2 can see into.

#### 3.2 The hot loop (C2, `prof/jvm-cbsm2.asm.txt`, perf sample %)

```
  1.03% +0x03c0  mov    edi, edx
  4.67% +0x03c2  movsxd rdx, edi
  2.58% +0x03c5  add    rdx, r11
  1.65% +0x03c8  movsx  r9d, byte ptr [r10 + rdx + 12]   ; Latin-1 byte[] load (codePointAt)
  0.38% +0x03ce  cmp    r9d, 128 ; jae -> slow/trap     ; toUpper: ASCII?
 11.52% +0x03db  lea    r8d, [r9 - 97]
  0.72% +0x03df  cmp    r8d, 26  ; jae -> (non-lower path)  ; 'a'..'z'
  2.86% +0x03e9  add    r9d, -32
         +0x03ed  test   r9d, r9d ; jl  -> trap           ; appendCodePoint: cp >= 0
  4.26% +0x03f6  movzx  r8d, r9w
  0.57% +0x03fa  cmp    r8d, 128 ; jge -> appendWide     ; appendUnit: u < 0x80
  2.12% +0x0407  cmp    edi, eax ; je  -> grow           ; n == b.length
  1.08% +0x040f  movsxd r13, edi
  6.54% +0x0412  mov    r8, qword ptr [rsp + 56]        ; builder's byte[] (EA'd field, on stack)
  0.75% +0x0417  mov    byte ptr [r8 + r13 + 12], r9b   ; store byte
  3.37% +0x041c  movsx  r9d, byte ptr [r10 + rdx + 13]  ; ---- unrolled copy 2
  9.41% +0x0425  cmp    r9d, 128 ...                    ; same checks
  5.62% +0x0462  mov    r8, qword ptr [rsp + 56]
  1.03% +0x0467  mov    byte ptr [r8 + r13 + 13], r9b
  2.37% +0x046c  cmp    edx, esi ; jl -180              ; inner strip (<= 2000 iterations)
         +0x047f  test   dword ptr [rsi], eax  {poll}    ; safepoint poll once per strip
```

Per char: about 16 instructions, **0 calls**, 1 load from the input, 1 store to the output, 1
reload of a stack slot, 6 compare-and-branch pairs that never fire, unrolled 2x, and a safepoint
poll once every 2,000 chars (loop strip mining). It is **not vectorised**: SuperWord gives up on a
loop whose exits are uncommon traps. The only zmm use is zeroing the new array.

- **Allocations.** `EStrBuilder` is scalar-replaced: its `b` and `n` live in a register and
  `[rsp+56]`, and `build()`'s `new byte[16]` reset is dead and removed. The output `byte[20000]`
  is a TLAB bump allocation at +0x19a..0x1c7, zeroed with `vmovdqu64 zmmword` (8.8 % of samples
  on the `add rdi,64` of that loop). `build()` **hands the buffer over**: the trim-copy is not
  taken, because the capacity is exactly the length. The EStr result is a 32-byte TLAB bump at
  +0x758.
- **Calls.** The callback, the builder append, and the code-point read are all inlined. No
  closure is involved; the bytecode already names the static method.
- **Bounds checks** are hoisted by loop predication (the `cmp r9,r10 ; jae` before the loop at
  +0x2d2/+0x2e5). The only per-char check left is the builder's `n == b.length`.
- **GC** (`-Xlog:gc`, `$W/jvm-gc.log`): two G1 young pauses of about 2.6 ms during the 225 ms of
  timed runs (about 2 %).

#### 3.3 String form

Both sides read **one byte per char**: an all-ASCII UTF-8 leaf natively, a Latin-1 `byte[]` on the
JVM. Both produce a 1-byte-per-char string. The difference is how the output is built: the JVM
writes bytes directly into a buffer pre-sized to the input length; native writes u16 into an
out-of-heap scratch vector, then ORs and narrows into a new large object. The JVM's `flat` of a
2-leaf rope is cached on the rope, so it happens once per input, not once per round.

### 4. Attribution by experiment

#### 4.1 Native variant: one attribute (`$W/var/`)

`bench.native.txt.mlir` lowered as-is with `eco-boot-native` gives an exe **byte-identical** to
`suite/build/bench` (md5 d97f14f7...), so the text MLIR is a faithful input. Then a single edit:
`eco.gc_leaf` added to the declarations of `@Elm_Kernel_Char_toUpper`/`toLower` (`$W/var/leaf.mlir`).
The kernel is `CharExports.cpp:32`, a pure `char32_t` mapping that never allocates, so the edit is
sound.

| exe | ms (3 processes) | instr/char | cycles/char |
|---|---|---:|---:|
| bench (original) | 98/97 x3 | 159 | 25.8 |
| **bench-leaf** | **40/40, 40/39, 40/40** | **64** | **11.2** |

The lambda shrinks from 1,084 to 470 instructions, and every `Char_toUpper_$_2567` call is gone
(inlined). The u8 loop becomes:

```
9eb7c0: call   Elm_Kernel_Char_toUpper   ; cold, non-ASCII only
9eb7c5: mov    edi,eax
9eb7c7: call   eco_string_scratch_push_cp
9eb7cc: inc    r15
9eb7cf: cmp    rbx,r15 ; je leaf_end
9eb7d8: movzx  edi,BYTE PTR [r14+r15*1]
9eb7dd: test   dil,dil ; js 9eb7c0
9eb7e2: lea    ecx,[rdi-0x61] ; lea eax,[rdi-0x20] ; cmp cl,0x1a ; cmovae eax,edi
9eb7ee: jmp    9eb7c5
```

This is 11 instructions plus one call per char, with no cursor re-derivation and no spills.
Profile of bench-leaf: push_cp 49 %, finish 22 %, lambda 17 %.

#### 4.2 Native microbenchmark of the builder (`$W/micro/micro.cpp`, clang 14, same flags)

The runtime's `push_cp`/`finish` copied verbatim (out of line, thread_local vector), over the same
20,000-byte input:

| variant | ns/char | ms per 800 rounds |
|---|---:|---:|
| A: out-of-line toUpper + push_cp + finish (`_GLIBCXX_ASSERTIONS`) | 2.19 | 35.0 |
| B: inline toUpper, push_cp + finish | 2.01 | 32.1 |
| B without `_GLIBCXX_ASSERTIONS` | 1.75 | 27.9 |
| C: inline toUpper, byte store into an output pre-sized to the input length (JVM shape) | 0.37 | 5.9 |
| D: C plus memset of the output (JVM zeroing) | 0.37 | 6.0 |

B (32 ms) matches bench-leaf (40 ms; the rest is `==`, the LOS allocation, and the rope walk).
Replacing the scratch-vector builder with a direct, pre-sized byte write saves about 1.6 ns/char,
or about 26 ms per run. (C is faster than the JVM because clang vectorises it; eco's own
pipeline turns LoopVectorization off, EcoBackend.cpp:575.)

#### 4.3 JVM ablations (`$W/abl.txt`, 3 processes each, median/fastest ms)

| flags | ms (3 processes) | reading |
|---|---|---|
| default | 15/14 15/14 15/14 | |
| `-XX:-Inline` | 85/84 84/83 85/84 | close to native's 97: without inlining, the JVM looks like eco native |
| `-XX:TieredStopAtLevel=1` (C1) | 114/113 115/114 116/114 | |
| dontinline `P4::Char_toUpper_$_2567` | 33/32 x3 | **one out-of-line call per char = +18 ms** |
| dontinline `StringLoops::append` | 40/37 39/37 38/37 | **out-of-line builder append = +24 ms** |
| dontinline `EStrBuilder::appendCodePoint` | 42/39 40/39 40/39 | same |
| dontinline `EStr::codePointAt` | 29/29 30/29 29/29 | +14 ms |
| dontinline toUpper + append | 47/46 x3 | |
| dontinline toUpper + append + codePointAt | 58/57 x3 | three calls per char, still below native's 97 |
| `-XX:-DoEscapeAnalysis` | 17/17 18/17 18/17 | builder not scalar-replaced: +2-3 ms |
| `-XX:-EliminateAllocations` | 19/18 x3 | +4 ms |
| `-XX:LoopUnrollLimit=0` | 14/13 x3 | unrolling is worth nothing (slightly better without) |
| `-XX:-UseSuperWord` | 15/14 x3 | no vectorisation to lose |
| `-XX:-UseLoopPredicate` | 16/15 x3 | +1 ms |
| `-XX:+UseSerialGC` | 17/16 x3 | GC choice is about +-2 ms |
| `-XX:+UseParallelGC` | 14/14 14/14 15/14 | |
| `-XX:-UseTLAB` | 13/13 x3 | no TLAB effect (slightly faster; not investigated) |

#### 4.4 Decomposition of the 97 → 15 ms gap

Native 97 ms → JVM 15 ms is a gap of 82 ms (6.5x). By experiment:

| cause | evidence | ms of the 82 | bucket |
|---|---|---:|---|
| `Char_toUpper_$_2567` is a statepoint (kernel slow path not gc_leaf), so it is not inlined, and SpanGCSafety re-derives the cursor twice per char plus 3 root spills | native variant with gc_leaf: 97 → 40 ms (159 → 64 instr/char) | **~57 (70 %)** | d |
| Builder: out-of-line `push_cp` per char into a u16 `std::vector` (+asserts), then OR + scalar narrowing copy into a new LOS string, against C2's inlined, scalar-replaced, pre-sized `byte[]` store with buffer hand-over | micro B 32 ms → C 6 ms; JVM dontinline append +24 ms; bench-leaf profile push_cp 49 % + finish 22 % | **~25 (30 %)** | a (cross-boundary inlining + EA), b (builder algorithm), d |
| GC / allocation | native 1.5 ms per 1.4 s; JVM ±2 ms with other GCs | ~0 | c |
| vectorisation / unrolling | `-UseSuperWord`, `LoopUnrollLimit=0`: no change | 0 | |
| `_GLIBCXX_ASSERTIONS` in the runtime build | micro 2.01 → 1.75 ns/char | ~4 (inside the builder line) | e |

As a ratio: ~2.4x comes from the missing gc_leaf fact, which is a native codegen artefact
(97/40), and ~2.7x from the builder append not being inlined or byte-direct (40/15). The JVM
ablations agree from the other side: making C2 call toUpper and append out of line costs it
+32 ms (47 ms), and `-XX:-Inline` brings it to 85 ms, close to native.

### 5. Classification

- **(d) codegen overhead: the main cause.** `Elm_Kernel_Char_toUpper` is not marked
  `eco.gc_leaf` (there is no Char row in Kernel/Facts.elm). As a result `Char_toUpper_$_2567` is a
  statepoint, and RS4GC-before-opt makes it un-inlinable. That costs 3 GC-root spills and reloads
  per char, and `SpanGCSafety` re-derives the string cursor twice per char through a 20-way kind
  switch. Measured: 97 → 40 ms with one attribute. A second issue is that `SpanGCSafety` assumes
  a leaf can move even when its body is in the large-object space (never moved).
- **(a) JIT/VM technique: cross-boundary inlining.** The builder append is Java bytecode, which C2
  inlines and scalar-replaces (`EStrBuilder` fields in registers). Native calls an opaque C++
  `push_cp` per char. This is not inherently a JIT technique: an AOT compiler could do the same
  with an inline IR builder or LTO of the runtime helper. Profile feedback is not needed, because
  the callee is static. C2's other contributions are small here: unroll x2, loop predication for
  bounds checks, strip-mined safepoints, and uncommon traps instead of slow paths (smaller loop
  body). There is no vectorisation and no closure devirtualisation (no closure call exists on
  either side).
- **(b) algorithm/representation.** The JVM builder is a growable `byte[]` sized to the input
  length that widens only on demand and hands its buffer to the result without copying. Native
  writes u16 to a scratch vector, then ORs and narrows into a freshly allocated large object (a
  second pass, about 16 instr/char in `finish`). The input form is the same on both sides (1 byte
  per char).
- **(c) GC/allocator: none** (native GC 1.5 ms per 1.4 s; JVM 2 young pauses per 225 ms).
- **(e) measurement.** The `build` preset compiles the runtime with `_GLIBCXX_ASSERTIONS`, which
  costs about 0.25 ns/char (micro B 2.01 → 1.75 ns), roughly 4 ms per run of the native 97. The
  JVM has no equivalent cost. Nothing else differs that matters.

### 6. What eco native would need (ranked by payoff here)

1. **Mark `Elm_Kernel_Char_toUpper`/`toLower` (and other pure Char kernels) `gc_leaf`** with a
   Char row in `compiler/src/Compiler/IR/Kernel/Facts.elm` (gcAlloc = GcNone, no callback).
   Measured 97 → 40 ms (2.4x). A trivial, cheap AOT change. More generally: any small Elm
   function whose only GC point is a kernel slow path should be GC-leaf whenever the kernel is
   pure.
2. **Have the String.map/filter templates write into an inline byte builder instead of calling
   `eco_string_scratch_push_cp` per char.** For a u8 input under a Char→Char map, reserve
   `len(input)` bytes up front, store bytes inline, and widen only when a code point ≥ 0x80
   appears; or at least make `push_cp` an inline LLVM sequence (pointer bump plus capacity check
   on a pointer pair loaded once). With `finish` handing the buffer over instead of copying, this
   is micro B → C: about 1.6 ns/char, roughly 26 of the remaining 40 ms. Cheap AOT change
   (template change plus a runtime helper). It needs a GC-safe destination: an off-heap buffer
   copied once at the end is still fine (copying is about 0.1 ns/char if done with memcpy-class
   code rather than the asserting per-byte loop).
3. **Fix `eco_string_scratch_finish`'s narrowing loop**: hoist `u.data()`/`u.size()` out of the
   loop (the `u8*` aliasing makes clang reload them per byte) and drop the per-element assertion.
   Part of the 16 instr/char there.
4. **SpanGCSafety: skip re-deriving cursors into objects that cannot move** (large-object bodies),
   or carry the post-call base as a loop value instead of deriving it again before each call.
   After (1) this no longer matters for this workload, but it matters for every template whose
   callback really may collect.
5. Building the shipped runtime without `_GLIBCXX_ASSERTIONS` (release preset) is worth about
   4 % here. Out of scope for the comparison, but it is a confound.

None of these need profile feedback or a JIT: the callee is statically known on both sides.

### 7. Confidence and open points

- Verified by experiment: per-char instruction counts on both sides (perf stat); the native
  hot-loop structure (asm, LLVM IR statepoints); the 97 → 40 ms effect of the gc_leaf attribute
  (rebuilt exe, 3 processes; the unmodified rebuild is byte-identical to the original); the
  builder cost (microbenchmark); JVM inlining (PrintInlining) and the effect of each inlining
  (ablations); GC is negligible on both sides.
- Inferred: that the leaves are `StringUtf8View` over large byte bodies (from the hot
  jump-table targets and the tag enum, not from dumping the objects); the rope having 2 leaves
  (from repeatHelp plus the 16 K rope threshold; `eco_string_leaf_at` has 0 samples either way).
- Not done: a native build with an inline byte builder (needs a template/runtime change under
  /work). The 40 → ~15 ms estimate rests on the microbenchmark.

---

## Appendix: cb-bytes-map-lambda


Scratch dir: `W=/tmp/claude-1000/s/242787809827/scratchpad/jvmfast`, files in `$W/work/cb-bytes-map-lambda/`
(called `$O` below). Every timed or profiled run was under `flock $W/heavy.lock`.

### 0. Verdict up front

**The report's hypothesis is half right.** The JVM half holds: C2 inlines both lambdas, the closures,
the `Decoder` wrappers and the whole Java `Bytes.decode` interpreter, then scalar-replaces every
allocation. The native half is **wrong**. Native builds **no closure** per decode and makes **no
indirect call**. The fused decoder already inlines `x * k` and `x + k` as an `imul` and an `add`.
Native loses for three other reasons:

1. **A `Just` is heap-allocated per decode, then immediately tag-tested** (2 x 24 B per round).
   The fused decoder returns `Maybe` from an `scf.if` (`Just v` in the then-branch, `Nothing` in the
   else-branch), and `Maybe.withDefault` then does `get_tag`/`project` on the result at the join.
   Nothing pushes the case into the branches, so the allocation stays, along with a full generic
   `get_tag` sequence (embedded-constant test, forwarding-pointer test, kind dispatch) on an object
   whose header was stored three instructions earlier. **Measured: removing it gives 82 → 55 ms.**
2. **Four opaque out-of-line runtime calls per round**: `elm_bytebuffer_data` and
   `elm_bytebuffer_len`, once each per decode (`eco.span.cursor` / `eco.span.require` lowering).
   They are statepoints, so LLVM can neither inline nor CSE them, and they spill the Bytes pointer
   around each call. They take 32 % of samples in the baseline and **71 % in the no-`Just` variant**.
3. **No CSE across the two decodes.** C2 merged the two decodes of the same byte into a **single
   byte load** per round. Eco reads it twice and re-derives the cursor twice.

Per round: native **188 instructions / 34.6 cycles**, JVM **41 instructions / 5.7 cycles**.

### 1. The workload

`/work/examples/benchmarks/src/Bench.elm:331`: `cb-bytes-map-lambda`, which is
`CallbackShapes.benchBytesMapLambda 10000000`.
`/work/examples/benchmarks/src/CallbackShapes.elm:233-261`:

```elm
benchBytesMapLambda size =                    -- bytes = [1,2,3,4,5] built once
    ... decodeRounds bytes size 0 == 2 * triangle + size

decodeRounds bytes k acc =
    if k <= 0 then acc
    else decodeRounds bytes (k - 1)
            (acc + Maybe.withDefault 0 (D.decode (D.map (\x -> x * k) D.unsignedInt8) bytes)
                 + Maybe.withDefault 0 (D.decode (D.map (\x -> x + k) D.unsignedInt8) bytes))
```

Each round does two decodes of byte 0 of a 5-byte buffer, each through a fresh capturing lambda.
There are 10 M rounds per timed run. MLIR symbol: `@CallbackShapes_decodeRounds_$_2548` (a
`scf.while`); the JVM method is `eco.program.P4::CallbackShapes_decodeRounds_$_2548 (Object,J,J)J`.

Times on this machine (fresh processes, native warmup 3 / runs 11, JVM warmup 20 / runs 15):

| backend | median / fastest ms | per round |
|---|---|---|
| native `bench` | 86/85, 84/82, 86/84, 87/85, 81/80, 81/80 | ~8.2 ns |
| JVM (default flags) | 14/14 (2 processes), 14/13 | ~1.4 ns |

### 2. Native side

#### 2.1 MLIR: bytesFusion is ON and works

`bench.native.txt.mlir:41593`: the decode is fused. There is no `Elm_Kernel_Bytes_decode` call, and
the lambda bodies are inlined:

```mlir
%4 = "eco.papCreate"(%arg4) <{function = @Bench_lambda_1694$cap ...}>   // dead
%5 = "eco.call"() <{callee = @Bytes_Decode_unsignedInt8_$_2549}>       // CAF, dead value
%7 = "eco.papCreate"(%6, %4) <{function = @Bench_lambda_5640$cap ...}> // dead
%8 = eco.construct.custom(%7) <constructor = "Decoder">                // dead
%9 = eco.span.cursor %arg3 : !eco.value -> !eco.span.cursor<bytes, u8>
%10 = eco.span.require %9, %c1_i32
%11 = scf.if %10 -> (!eco.value) {
  %value, %result = eco.span.read %arg3, %9 : i64, ...
  %28 = eco.int.mul %value, %arg4 : i64                                 // the lambda, inlined
  %29 = eco.construct.custom(%28) <constructor = "Just", slot_kinds = [1]>   // <-- allocation
  scf.yield %29
} else { %28 = eco.constant Empty ; scf.yield %28 }
%12 = eco.get_tag %11                                                   // case at the join
%14 = eco.case ... { eco.project.custom %11[0] } , { 0 }
... the same again for the second decode with eco.int.add ...
```

The `papCreate`s and the `Decoder` construct are dead and LLVM deletes them, so no closure
reaches the asm. Only the CAF-initialised test of `Bytes.Decode.unsignedInt8` remains, as one
`cmp [caf],0` per decode. The `Just` is not dead: it feeds `eco.get_tag` through the `scf.if`
result. The fused emitter makes it deliberately
(`compiler/src/Compiler/GenerateMlir/BytesFusion/Emit.elm:2203-2232`, `emitJustResultWithVar`;
header comment lines 27-34: "A decoder that reaches its end gives `Just` its result value"). No
later pass does case-of-known-constructor through the `scf.if` join.

`bench.ll` shows the same shape after -O2: `eco_bump_state` bump, three header/field stores, a
`phi [obj, inttoptr 6]`, and then the generic `get_tag` expansion with `eco_follow_forward`.

#### 2.2 perf (flat): `$W/tools/native-perf.sh $O/nperf cb-bytes-map-lambda=10000000 3 11`

```
58.68%  CallbackShapes_decodeRounds_$_2548
20.41%  elm_bytebuffer_data
11.69%  elm_bytebuffer_len
 2.45%  [k] (kernel: nursery page faults / minor-GC helper wakeups)
 0.78%  Elm::markwork::idleUntilWorkOrDone   (GC helper threads)
```

Samples inside `decodeRounds` by block (`$O/nperf.annotate.txt`, local %; skid applies):

| block | local % | ≈ % of total |
|---|---:|---:|
| loop tail + CAF test | 6.4 | 3.8 |
| decode 1: spills + `call data` + `call len` | 11.2 | 6.6 |
| decode 1: byte load + bump alloc + `Just` init | 19.5 | 11.4 |
| decode 1: `get_tag` / project on the fresh `Just` | 15.5 | 9.1 |
| decode 2: CAF + spills + 2 calls | 18.0 | 10.5 |
| decode 2: byte load + alloc + init | 14.0 | 8.2 |
| decode 2: `get_tag` / project | 15.4 | 9.0 |

#### 2.3 The hot loop (objdump of `suite/build/bench`, decode 1; decode 2 is identical with `add`)

```asm
8cf191: lea    rax,[rip+0x2b1ce0]        # __eco_caf$Bytes_Decode_unsignedInt8_$_2549
8cf198: cmp    QWORD PTR [rax],0x0       # CAF initialised? (dead Decoder's only remnant)
8cf19c: jne    8cf1b3
  ...                                      (cold: call Bytes_Decode_unsignedInt8_$_2549)
8cf1b3: mov    QWORD PTR [rbp-0x38],r12   # spill Bytes ptr (statepoint: GC root)
8cf1b7: mov    QWORD PTR [rbp-0x30],rdi
8cf1bb: call   elm_bytebuffer_data        # eco.span.cursor -> out of line, ~26 insns
8cf1c0: mov    r15,rax
8cf1c3: mov    rdi,QWORD PTR [rbp-0x30]   # reload (may have been relocated)
8cf1c7: call   elm_bytebuffer_len         # eco.span.require -> out of line, ~13 insns
8cf1cc: mov    rdi,QWORD PTR [rbp-0x30]
8cf1d0: test   eax,eax                    # require 1 byte (only len != 0 tested: width 1)
8cf1d2: je     8cf240                     #   -> Nothing (constant 6)
8cf1d4: movzx  r15d,BYTE PTR [r15]        # THE byte
8cf1d8: mov    rax,0xffffffffffffff08
8cf1df: mov    rcx,QWORD PTR fs:[rax]     # TLS bump state
8cf1e3: mov    rax,QWORD PTR [rcx]        # top
8cf1e6: lea    rdx,[rax+0x18]             # 24-byte Just
8cf1ea: cmp    rdx,QWORD PTR [rcx+0x8]    # end
8cf1ee: ja     8cf410                     #   -> eco_alloc_inline_slow (minor GC)
8cf1f4: mov    QWORD PTR [rcx],rdx
8cf1f7: imul   r15,r14                    # x * k   (lambda inlined)
8cf1fb: movabs rcx,0x100000007            # header: Custom kind 7, unboxed bitmap
8cf205: mov    QWORD PTR [rax],rcx
8cf208: mov    QWORD PTR [rax+0x8],0x10000 # ctor tag 0 (Just), slot count
8cf210: mov    QWORD PTR [rax+0x10],r15   # field
8cf214: test   al,0x4                     # get_tag: embedded constant?  (it never is here)
8cf216: jne    8cf249
8cf218: mov    edx,DWORD PTR [rax]        # reload the header just stored
8cf21a: mov    esi,edx
8cf21c: and    esi,0x1f
8cf222: cmp    esi,0x1b                   # forwarding pointer?  (never: just allocated)
8cf225: je     8cf43a                     #   -> eco_follow_forward
8cf22b: and    edx,0x1f
8cf22e: cmp    edx,0x7                    # Custom kind?
8cf231: jne    8cf2a0
8cf233: movzx  ecx,WORD PTR [rcx+0x8]     # ctor tag
8cf237: test   ecx,ecx
8cf239: jne    8cf27d                     # Nothing -> 0
8cf23b: jmp    8cf2b5
8cf2b5: mov    ecx,DWORD PTR [rax]        # project.custom: header AGAIN, forward test AGAIN
8cf2b7: and    ecx,0x1f
8cf2ba: cmp    ecx,0x1b
8cf2bd: je     8cf478
8cf2c3: mov    r13,QWORD PTR [rax+0x10]   # read back the value we stored at 8cf210
```

`elm_bytebuffer_data` (`runtime/src/allocator/ElmBytesRuntime.cpp:66` →
`HeapHelpers.hpp:1600-1622 byteBufferData`) runs 5 push/pop, an embedded-constant test,
`resolveFast` (mask, header load, forward test), a null test, and a 3-way kind dispatch
(ByteBuffer / LargeByteHeader / ByteBufferSlice). That is about 26 instructions on the plain-buffer
path. `elm_bytebuffer_len` is the same prologue plus `header.size`, about 13 instructions. The
data pointer is not cached because the C++ side cannot know the buffer did not move, and the
callers are GC statepoints.

**Per round** (perf stat, `instructions:u` / `cycles:u` over 14 runs x 10 M rounds; the
`size=1` run is 20 M instructions, so startup is negligible): **188 instructions, 34.6 cycles,
46 branches, 41 L1 loads, 22 stores**, IPC 5.4. Per round:

- **0** closure allocations;
- **0** indirect calls;
- **4** direct calls (`data`, `len`, x2);
- 2 CAF tests;
- **2** inline bump allocations of 24 B (3 stores each);
- 2 generic `get_tag` + 2 `project` sequences (4 header reloads, 4 forward-pointer tests);
- 2 byte loads of the same byte;
- about 6 spill/reload pairs around the calls.

#### 2.4 Closure / dispatch census

From `ECO_CLOSURE_STATS=1 ECO_DISPATCH_STATS=1` (`$O/stats.err`): **creates=250** closures for the
**whole process** (startup) and `sat=166 gen=162` dispatches in total. For 140 M decodes that is
**zero per round**. The env vars do work; they show no closure traffic because there is none. The
"Objects allocated: 1031" line does not count inline-bump allocations.

#### 2.5 GC

From the exit stats (`$O/stats.out`, 14 runs):

- 105 minor GCs;
- **6,384 MB reclaimed**, which matches 140 M rounds x 48 B;
- 226 objects survived;
- **total minor time 38.2 ms**, avg 364 µs (2.7 ms per timed run, about 3 %);
- 0 major GCs;
- nursery 128 MB.

`ECO_GC_EVENT_LOG` recorded only the populate job (the minors are in the stats). The GC proper is
cheap. The cost of the `Just` is its allocation and initialisation plus the store-to-load
`get_tag`/`project` chain (about 37 % of samples in those blocks), not the collections.

#### 2.6 Native ablations: hand-edited MLIR re-lowered with `$W/tools/eco-boot-native` (same -O2, split)

`$O/mkvar.py` edits only `decodeRounds` in `bench.native.txt.mlir`:

- **A** = "case-of-known-constructor": the `scf.if` yields the `i64` (`x*k` / `0`) directly. There is
  no `Just` and no `get_tag`. This is what a sink-case-into-branches rewrite would emit.
- **B** = A + the second decode reuses the first decode's cursor and `require` (CSE across decodes).
- **C** = cursor hoisted out of the loop. The span verifier refuses it ("a cursor is used after an
  op that may run a GC without being re-derived (BFOPS_039)", because of the CAF call in the loop),
  so it was not measured.

| binary | median/fastest ms (3 processes) | insns/round | cycles/round | top symbols |
|---|---|---:|---:|---|
| baseline | 81-87 / 80-85 | 188 | 34.6 | decodeRounds 59 %, data 20 %, len 12 % |
| **A** (no `Just`) | **55/54, 55/54, 55/55** | 123 | 22.6 | **data 46 %, len 24 %**, decodeRounds 28 % (`$O/pA.data`) |
| B (A + CSE) | 61/60 x3 | 141 | 25.1 | slower than A: the span lowering re-derives the cursor after the CAF statepoint, so B calls `data` 3 times + `len` once (`$O/asmB.txt`) |

Variant A's loop (`$O/asmA.txt`) is what remains: per decode, the CAF test, 2 spills, `call data`,
`call len`, the byte load, `imul`/`add`. In A, 70.6 % of cycles (≈ 39 of 55 ms) are inside the two
helpers. Inlining them would leave ≈ 16 ms of loop body, which is near the JVM's 14 ms (an
inference from the profile, not measured).

### 3. JVM side

#### 3.1 MLIR (JVM profile, bytesFusion OFF): `bench.jvm.txt.mlir:35128`

Each decode builds `papCreate(Bench_lambda_1694$cap, k)` (fn/`CapsJ`), calls the
`Bytes.Decode.unsignedInt8` CAF, builds `papCreate(Bench_lambda_5434$cap, readU8, f)` (the
`Decode.map` closure, `CapsO2`) and a `Decoder` (`CustomO`). It then calls
**`Elm_Kernel_Bytes_decode`** = `eco.kernel.elm.Bytes.decode`, and does `get_tag`/project on the
result. `Bytes.decode` (`/work/elm-kernel/jvm/src/eco/kernel/elm/Bytes.java:169`) calls
`((Closure) decoder).call_OJ_O(bytes, 0L)`, catches `DecodeFailure`, checks `instanceof Tuple2`, and
returns `Shapes.customOfSlot(0, t, 1)` (a `Just`). `Bench_lambda_5434$cap` calls the inner decoder
`Elm_Kernel_Bytes_read_u8` → `Reads.u8` → `Tuple2JJ(offset+1, byte)`, applies `f`, and builds another
`Tuple2JJ`.

As written, that is **12 objects per round**:

- 2 `CapsJ`;
- 2 `CapsO2`;
- 2 `CustomO`;
- 4 `Tuple2JJ`;
- 2 `CustomJ`.

There are also 2 megamorphic-looking `call_OJ_O` virtual calls and 2 kernel calls.

#### 3.2 What C2 does

`-XX:+PrintCompilation`, plus
`-XX:CompileCommand=PrintInlining,eco.program.P4::CallbackShapes_decodeRounds_$_2548`, in `$O/pc.out`.

`decodeRounds` gets an OSR C2 compile at bci 51, an uncommon-trap recompile, and then a normal C2
compile (id 861, 345 bytes). The inlining tree for **both** decodes:

```
@ 111  Bench_lambda_1694$cap::<init> -> CapsJ::<init> -> Fn::<init> -> Closure::<init>   inline (hot)
@ 116  P4::Bytes_Decode_unsignedInt8_$_2549                                              inline (hot)
@ 135  Bench_lambda_5434$cap::<init> -> CapsO2::<init> -> ...                            inline (hot)
@ 147  CustomO::<init>                                                                   inline (hot)
!@ 158  eco.kernel.elm.Bytes::decode                                                     inline (hot)
   @ 6  Bench_lambda_543{4,5}$cap::call_OJ_O   TypeProfile (18476/36953) / (18477/36953)  inline (hot)
     @ 10  P13::Bench_lambda_5434$cap                                                    inline (hot)
       @ 12 fn.Elm_Kernel_Bytes_read_u8::call_OJ_O -> Bytes::read_u8 -> Reads::u8
             -> Reads::need -> ElmBytes::width ; ElmBytes::array/arrayOffset ; Reads::result -> Tuple2JJ::<init>
       @ 32  P13::Bench_lambda_1694$cap                                                  inline (hot)
       @ 51  Tuple2JJ::<init>                                                            inline (hot)
   @ 40  Shapes::customOfSlot -> Tuple2JJ::kind/getLong -> Shapes::customJ -> smallTyped, CustomJ::<init>
@ 165  Rt::getTag                                                                        inline (hot)
```

Everything is inlined, including the Java kernel and the runtime helpers. The `call_OJ_O` site in
`Bytes.decode` is bimorphic by profile (50/50 across the two lambdas). Inside each inlined copy the
receiver is the object allocated a few bytecodes earlier, so its exact type is known and the
dispatch is static.

#### 3.3 The x86 (`$W/tools/jvm-asm.sh $O/jasm 'eco.program.P4::CallbackShapes_decodeRounds_$_2548' cb-bytes-map-lambda=10000000`; the final C2 nmethod; `$O/jasm.asm.txt`)

The whole round, both decodes, is this loop (+0x60 .. +0x110):

```asm
+0x0060  mov  rdx, r10                         ; k
+0x0063  test rdx, rdx
+0x0066  jle  -> exit                          ; k <= 0
+0x006c  mov  r8d, dword ptr [rdi + 120]       ; static P4.unsignedInt8 CAF (narrow oop)
+0x0070  lea  r10, [rdx - 1]                   ; k - 1
+0x0074  mov  r9d, dword ptr [r12 + 8*r8 + 4]  ; its klass
+0x0079  shr  r9d, 10
+0x007d  cmp  r9d, 16650                       ; == CustomO (Decoder)?   speculative
+0x0084  jne  -> uncommon trap
+0x008a  lea  r11, [r12 + 8*r8]
+0x008e  mov  r9d, dword ptr [r11 + 12]        ; Decoder field 0 = the read_u8 closure
+0x0092  mov  r8d, dword ptr [r12 + 8*r9 + 4]
+0x0097  shr  r8d, 10
+0x009b  cmp  r8d, 17694                       ; == fn.Elm_Kernel_Bytes_read_u8?  (devirtualised)
+0x00a2  jne  -> uncommon trap
+0x00a8  mov  r8d, dword ptr [rbx + 12]        ; ElmBytes.width
+0x00ac  test r8d, r8d
+0x00af  jl   -> trap                          ; Reads.need: negative
+0x00b5  cmp  r8d, 1
+0x00b9  jl   -> trap                          ; Reads.need: < 1 byte (-> DecodeFailure path)
+0x00bf  mov  r9d, dword ptr [rbx + 8]         ; ElmBytes.offset
+0x00c3  mov  r11d, dword ptr [rbx + 16]       ; ElmBytes.array
+0x00c7  mov  r8d, dword ptr [r12 + 8*r11 + 8] ; array.length
+0x00cc  cmp  r9d, r8d
+0x00cf  jae  -> trap                          ; JVM array range check (kept, not hoisted)
+0x00d1  mov  r8d, dword ptr [rsi + 152]       ; Shapes.customs registry
+0x00d8  shl  r11, 3
+0x00dc  movzx rax, byte ptr [r11 + r9 + 12]   ; THE byte -- loaded ONCE for both decodes
+0x00e2  mov  r11, rdx
+0x00e5  imul r11, rax                         ; x * k
+0x00e9  movzx r9d, byte ptr [r12 + 8*r8 + 9]  ; registry.hasSmall (Shapes.smallTyped)
+0x00ef  test r9d, r9d
+0x00f2  jne  -> trap
+0x00f8  add  rdx, rax                         ; x + k
+0x00fb  add  rcx, r11                         ; acc += x*k
+0x00fe  add  rcx, rdx                         ; acc += x+k
+0x0101  xor  r9d, r9d
+0x0104  xor  eax, eax
+0x0106  mov  r11, qword ptr [r15 + 48]
+0x010a  test dword ptr [r11], eax             ; safepoint poll
+0x010d  test r9d, r9d
+0x0110  je   -> +0x0060
```

There are **42 static instructions per round**. perf stat difference between size 20 M and 10 M
(35 runs x 10 M extra rounds) gives **41.3 instructions and 5.7 cycles per round** (IPC ≈ 7).

The breakdown:

- **0 calls.**
- **0 allocations**: all 12 objects are scalar-replaced. `-Xlog:gc` shows 7 young pauses, all
  during the first 0.22 s of startup, and none in the timed region.
- **1 byte load.** The second decode's guard loads and its byte load were GVN'd into the first:
  the fields are final, the bytes are immutable, and no stores remain between the two decodes.
- **2 speculative class checks** of loop-invariant objects (the CAF `Decoder` and its `read_u8`
  closure), not hoisted out of the loop.
- **3 bounds checks**: Elm-level `need` (width ≥ 0, ≥ 1) and the JVM array range check.
- 1 `hasSmall` flag test.
- 1 safepoint poll.

There is no unrolling and no vector code (`long` loop counter; nothing to vectorise). To the
question "is the remaining work just two byte loads and an add?": less than that. It is **one** byte
load, an `imul` and three `add`s, wrapped in about 30 instructions of guards.

#### 3.4 JVM ablations (`$O/abl.sh`, one process each, warmup 20 runs 15; `abl-*.out`, `abl-*.gc`)

| flags | median / fastest ms | young GC pauses (whole run) |
|---|---|---:|
| default | **14 / 13** | 7 (startup only) |
| `-XX:-UseTLAB` | 14 / 14 | 6 |
| `-XX:-EliminateAllocations` | **172 / 168** | 77 |
| `-XX:-DoEscapeAnalysis` | **221 / 218** | 103 (each ~949 MB → 1 MB) |
| `-XX:-DoEscapeAnalysis -XX:+UseSerialGC` | 328 / 322 | 41,516 |
| `CompileCommand=dontinline,eco.kernel.elm.Bytes::decode` | **156 / 152** | 60 |
| `CompileCommand=dontinline,eco.program.P13::Bench_lambda_543*` (the map wrappers) | **97 / 94** | 45 |
| `-XX:TieredStopAtLevel=1` (C1) | 613 / 610 | 114 |
| `-XX:-Inline` | 1002 / 906 | 232 |

`-XX:-UseTLAB` does nothing because nothing is allocated. Without escape analysis the JVM is
**2.6x slower than native**, and at C1 it is 7x slower. With the map lambda's body out of line,
the JVM lands at **97 ms, about native's 84**. The 6x is entirely inlining plus scalar replacement
plus the GVN that follows from them.

### 4. Attribution (native 82-84 ms → JVM 14 ms)

| step | native ms | evidence |
|---|---:|---|
| baseline | ~82 | 188 insn, 34.6 cyc / round |
| remove the per-decode `Just` + generic `get_tag`/project (case-of-known-ctor through `scf.if`) | **55** (−27, ≈ 40 % of the gap) | variant A, measured; includes ~2.7 ms/run minor GC |
| inline + CSE `elm_bytebuffer_data`/`len` (4 calls/round, 70.6 % of A's cycles) | ≈ 15-20 (est.) | perf of A; not measurable without a runtime/lowering change (variants B/C show the span lowering re-derives cursors and refuses hoisting) |
| merge the two decodes into one byte load + hoist invariant guards | ≈ 1-3 (est.) | C2 asm, 41 insn/round |

The JVM side from the opposite end, measured: turning off scalar replacement costs +158 ms,
turning off inlining of `Bytes.decode` costs +142 ms, and keeping only the map wrapper out of line
costs +83 ms.

In short, of the ≈ 5.9x:

- **≈ 1.5x is the `Just` allocation and tag dispatch** that native's fused decoder still makes.
  The JVM gets rid of the same thing by scalar replacement.
- **≈ 3-3.5x is four opaque runtime calls** (with spills) per round that C2 has no counterpart
  to: the JVM inlines field reads of `ElmBytes`.
- **The rest (≈ 1.2x) is cross-decode CSE plus a tighter loop.**

Closures account for **0x** on the native side.

### 5. Classification

- **(a) JIT techniques native lacks**, measured by the JVM ablations:
  - inlining across the kernel boundary (`Bytes.decode`, `Reads.u8`, `Shapes.customOfSlot` are
    bytecode);
  - profile-guided plus exact-type devirtualisation of `call_OJ_O`;
  - escape analysis and scalar replacement of 12 objects per round;
  - GVN of the two decodes into one byte load;
  - speculative class checks with uncommon traps.

  These are what make the *non-fused* JVM path fast. Native already does the AOT equivalent of the
  first three through bytesFusion; it lacks the last two, plus the allocation elimination.
- **(d) eco native codegen overheads**, all measured or seen in the asm:
  1. The fused decoder emits `Just`, and the consumer's case at the `scf.if` join is not folded:
     an allocation plus a 15-instruction generic `get_tag` (embedded-constant, forward-pointer and
     kind tests) on a just-initialised object, plus a second header and forward test in `project`.
  2. `eco.span.cursor`/`require` lower to out-of-line `elm_bytebuffer_data`/`len` calls
     (statepoints) once per decode, about 40 instructions plus spills each pair. They are not
     inlined into Elm code and not CSE'd.
  3. The cursor is re-derived after every possible-GC op, and the dead CAF `unsignedInt8` call
     stays in the loop as a statepoint. That makes cross-decode CSE (variant B) *slower*, and loop
     hoisting is refused by the verifier.
  4. The dead closures and `Decoder` are left to LLVM DCE; harmless, except for the CAF test.
- **(c) GC/allocator**: minor-GC time is only 2.7 ms per run (3 %). The bump allocation is inline
  and cheap. The cost of the `Just` is in the initialise-then-reread chain, not in GC.
- **(b) algorithm/representation**: the Java `ElmBytes` keeps `array`/`offset`/`width` as plain
  final fields, so a read is a field load plus a range check. The C++ Bytes has three physical forms
  (ByteBuffer, LargeByteHeader, Slice), behind a forwarding-aware resolve, and the code reaches it
  through an exported C function. This is portable: an inline fast path for the plain ByteBuffer
  form would do it.
- **(e) measurement**: none significant. The JVM is steady at 14 ms in every process. The profiles
  differ (bytesFusion OFF on the JVM), which here *helps* the JVM because C2 recovers more than the
  fusion does.

### 6. What native needs (ranked by payoff for this workload)

1. **Inline the Bytes span-cursor fast path into Elm code** (cheap, AOT). Lower `eco.span.cursor`
   and `eco.span.require` for `bytes` to inline IR when the object is a plain `ByteBuffer`: header
   kind test, then `bytes` at +8 and `size` from the header. Keep `elm_bytebuffer_data` only for the
   Slice and LargeByteHeader forms. Alternatively, make them LTO-visible non-statepoint leaf
   functions, which `kernelGcLeaf`-style marking would allow, so LLVM can inline and CSE them.
   Expected 55 → ~15-20 ms on top of #2 (70 % of A's cycles). It also removes about 12 spill
   instructions per round.
2. **Case-of-known-constructor through `scf.if`/`eco.case` joins** (cheap, AOT, an MLIR rewrite).
   When every branch of an `scf.if` yields either an `eco.construct.custom` or an `eco.constant`
   and the only users are `get_tag`/`project`, sink the case into the branches. Alternatively, let
   the fused decoder take its continuation (`Maybe.withDefault`) as a parameter rather than
   returning a `Maybe`. **Measured 82 → 55 ms.** This is general: any fused decode consumed by
   `case`/`withDefault` benefits.
3. **CSE of repeated span cursor derivations within one round** (AOT). This needs the dead CAF
   call (`Bytes_Decode_unsignedInt8`, whose value is unused after DCE) to be removed *before* span
   lowering, so no statepoint separates the two decodes. Then the two `require`/`read` pairs on the
   same buffer and offset can be merged. Small (a few ms) once #1 lands; today it makes things
   worse (variant B 61 ms).
4. A cheaper `get_tag` on values known to be heap Customs, with no embedded-constant or forwarding
   test right after allocation. This is subsumed by #2 here.

None of this needs profile feedback or a JIT: the call targets are all static here. The JVM's
devirtualisation was needed only because its profile turns fusion off.

### 7. Confidence and open points

- **Verified by experiment:**
  - native counts (perf stat), the profile, the asm, the closure and dispatch census, and the GC
    stats;
  - variants A and B, re-lowered and timed three times each;
  - JVM inlining tree, asm, per-round instruction count (size-difference method) and GC log;
  - all the JVM ablations.
- **Inferred:**
  - the ~15-20 ms estimate for inlining the bytebuffer helpers (from A's profile; not built);
  - the split of the 27 ms `Just` saving into GC (2.7 ms, measured) versus alloc, init and tag
    chain (the rest, by subtraction).
- Variant B uses the first cursor across ops that could in principle GC (the dead CAF call). It is
  fine as a measurement, but it is not a legal transformation as written.
- JVM perf sample percentages per instruction were not collected; the loop is 42 instructions and
  all of it is in one nmethod.

---

## Appendix: ja-roundtrip


Scratch and raw outputs: `$W/work/ja-roundtrip/` (`W=/tmp/claude-1000/s/242787809827/scratchpad/jvmfast`).
All timed and profiled runs ran under `flock $W/heavy.lock`.

### 0. Summary

- **What `size` scales is not what the description says.** Each of the 1,000,000 iterations does O(1)
  work. It does not encode or decode the 20,000 rows. `Json.Auto.encode rows` wraps the list in a
  `Dynamic` and then in a JSON *view*: an object `{typeId, payload}` made in O(1). `Json.Auto.decoder`
  at the same type sees "a view of my own type" and returns `Ok payload` at once. No row field is read,
  written, boxed or hashed on either side. **The report's hypothesis ("monomorphic call sites that C2
  inlines across the generic codec; natively indirect calls per field") is wrong for this workload.**
  There are no per-field calls, and natively there is no indirect call in the loop at all.
- **The algorithm is the same on both sides.** `experimental-kernel/jvm/src/eco/kernel/experimental/dynamic/*.java` is a
  line-by-line port of `runtime/src/allocator/{TypeGraph,JsonMapping}.cpp` and
  `elm-kernel/src/json/JsonExports.cpp`: the same `nodeOfSlot` → `view` → `makeView` interpreter
  and the same `decodeAuto` short-cut. So this is not bucket (b). The Java port is even somewhat
  *worse*: it heap-allocates `Slot`, `View` and `Node` objects and a varargs `Object[]`.
- **Where the gap comes from** (82 → 23 ns per iteration; numbers in §4):
  - ~45 %: the C++ type-graph code is many small out-of-line functions across translation units,
    returning 96- and 112-byte structs through memory.
  - ~25 %: three kernel heap allocations per iteration go through a ~100-instruction generic
    allocator call chain, where the JVM does an inline TLAB bump.
  - ~20 %: `==` on `Result (Maybe Row)` calls the generic C++ `Utils.equal` walker natively. The JVM
    build emits a per-type `Eq.eq$303` (the JVM-only `valueEqTypes` profile key), which C2 inlines
    and folds to one pointer compare.
  - ~8 %: `List.range` builds its list with one runtime call per element natively, and inline natively
    on the JVM.
  - The rest: a dead per-iteration `eco_intern_closure0` call.
- **The reported JVM median leaves out GC.** G1 grows the young generation to about 1.2 GB, so a 10-30
  ms pause comes every ~6 runs, and the median run has none. That pause cost averages ~4 ms per run.
  The same large young generation is why RSS reaches 2-3 GB.

### 1. The workload

`Bench.elm:376`: `Workload "ja-roundtrip" … JsonAutoBench.roundTrip 1000000 1000000`.
`/work/examples/benchmarks/src/JsonAutoBench.elm:55-59`:

```elm
roundTrip size =
    (Result.map idSum (decodeRows (Json.Auto.encode rows)) == Ok (triangle rowCount))     -- once: O(20,000)
        && List.all (\_ -> Result.map List.head (decodeRows (Json.Auto.encode rows)) == Ok (List.head rows))
            (List.range 1 size)                                                            -- size times: O(1)
```

`decodeRows v = Decode.decodeValue Json.Auto.decoder v`. `rows` is a CAF (a list of 20,000 records
`{id, name, score, active, tag}`). Per iteration (lambda `Bench_lambda_883`, MLIR identical on both sides):

1. `Dynamic.from rows` (`Eco_Kernel_Dynamic_from_typed(rows, typeId)`) → a Dynamic `{typeId, rows}`.
2. `JsonAuto.fromDynamic`:
   - `json::fromTyped(slotOf(d))` → `nodeOfSlot`.
   - It walks the type graph for `List Row`: valid? primitive? `builtinOf`? `isOpaque`? then
     `tg::view` → `Form::List`.
   - `container(Typed, Array)` → `materialize` → `makeView` allocates the view `{typeId, rows}`.
3. `Json.Decode.decodeValue autoDecoder view`:
   - `Elm_Kernel_Json_run` → `runDecoder` → `case kDecAuto` → `decodeAuto`.
   - `classify(view) == View && view.typeId == typeId` → `makeOk(rows)`.
4. `Result.map List.head`, `Ok (List.head rows)`, `==`, and `List.all`'s loop over a 1M-element
   `List.range` list that is built first.

The loop's iteration count really is `size`: 250k → 21 ms, 1M → 81 ms natively. 4M → 471 ms, which
is super-linear, presumably GC of the 4M-element range list. That is not investigated further here.

**Measured on this machine** (fresh processes, native `--warmup 3 --runs 11`, JVM `--warmup 20 --runs 15`):

| backend | median / fastest ms (3 processes) | per iteration | RSS |
|---|---|---|---|
| native `bench` | 82/80, 81/80, 81/80 | 82 ns, ~365 cycles, **1,800 instructions** | 315 MB |
| JVM `bench.jar` | 23/22, 23/22, 23/22 | 23 ns, ~100 cycles, **~470-537 instructions** | 2.0-2.9 GB |

Both sides run at about 5 instructions per cycle (IPC ≈ 4.9 natively, 5.4 on the JVM). **The whole gap
is instruction count, not stalls or cache misses.** Native counts:

- command: `perf stat -e instructions:u,cycles:u,… bench --warmup 0 --runs 1 ja-roundtrip=1000000`
  against `=2000000`, differenced (`cstat*.txt`)
- per iteration: 1,795 instructions, 365 cycles, 355 branches, 434 loads, 329 stores

JVM counts:

- command: `perf stat` on `--warmup 20 --runs 20` against `--runs 60`, differenced over 40 M
  iterations (`jstat*.txt`)
- per iteration, all threads: 537 instructions, 99.5 cycles, 103 branches, 146 loads, 66 stores
- this includes G1 worker threads; the main thread is ~470 (perf: 83 % of samples are on the main
  thread)

### 2. Native side

#### 2.1 Where the cycles go

Flat profile (`tools/native-perf.sh nperf ja-roundtrip=1000000 3 11`, 4999 Hz), top symbols:

```
11.35% Elm::tg::view          8.01% Elm::json::nodeOfSlot    6.85% Elm::Kernel::Utils::eqHelp
 6.72% Elm::initHeaderForTagSlow  5.51% runDecoder   4.26% eco_alloc_with_roots  3.68% NurserySpace::allocate
 3.42% Bench_lambda_883       3.30% eco_intern_closure0      2.40% eco_scratch_push_scalar
 2.34% List_head_$_1357       2.27% List_all_$_1360          2.27% json::materialize
 2.12% equalRespectingConstants  1.99% StackRootGuard (x2 ctors ≈ 3.3%)  1.88% initHeaderForTag
 1.71% Allocator::wrap        1.70% Elm_Kernel_Json_run      1.69% resolveAndCompare  1.66% tg::graph
 1.43% Eco_Kernel_Dynamic_from_typed  1.37% vector<u8>::emplace_back  1.32% eqUnboxableSlot
 1.12% ListChainWriter::put   1.11% tg::isOpaque   1.09% Eco_Kernel_JsonAuto_fromDynamic
```

Compiled Elm code (`Bench_lambda_883`, `List_all`, `List_head`, `List_rangeHelp`) is about 9 % of
the samples. **About 90 % is the C++ runtime and kernels.**

Inclusive time per step, from DWARF call graphs:

- command: `perf record --call-graph dwarf,16384 -F 1999 bench --warmup 1 --runs 4`, `nd.data`
- normalised to the iteration loop (List_all 78.75 % + List.range 7.21 % = 85.96 % = 82 ns)

| step | incl. % | ns/iter |
|---|---:|---:|
| `Json.Auto.encode` total | 41.0 | 39.1 |
| · `Eco_Kernel_Dynamic_from_typed` (one kernel alloc) | 9.4 | 9.0 |
| · `fromDynamic` → `nodeOfSlot` (incl. `tg::view` 10.4 %) | 21.8 | 20.8 |
| · `materialize` → `makeView` (one kernel alloc) | 7.4 | 7.0 |
| `Elm_Kernel_Json_run` → `runDecoder` → `decodeAuto` → `makeOk` | 13.4 | 12.7 |
| `Elm_Kernel_Utils_equal` (generic `==`) | 12.4 | 11.8 |
| `List.range 1 size` (scratch push per element) | 7.2 | 6.9 |
| rest: `eco_intern_closure0`, `List_head` x2, inline `Ok` allocations, loop bodies | 12.0 | 11.5 |

**Exact call counts per iteration.** These come from uprobes, not sampling (`perf probe -x bench` on
25 functions, `perf stat` at sizes 100k and 200k, differenced; `percall.txt`).

| per iteration | calls |
|---|---:|
| `eco_alloc_with_roots`, `NurserySpace::allocate`, `initHeaderForTagSlow`, `Allocator::wrap` | 3 each |
| `tg::graph()` (an out-of-line atomic load) | 3 |
| `Utils::eqHelp` | 2 |
| `Dynamic_from_typed`, `fromDynamic`, `nodeOfSlot`, `tg::view`, `builtinOf`, `isOpaque`, `materialize` | 1 each |
| `Json_run`, `runDecoder`, `StackRootGuard(1)`, `StackRootGuard(2)` | 1 each |
| `Utils_equal`, `equalRespectingConstants`, `resolveAndCompare`, `eqUnboxableSlot` | 1 each |
| `eco_intern_closure0`, `eco_scratch_push_scalar`, `ListChainWriter::put` | 1 each |

That is **≥ 32 direct calls into C++ per iteration, plus 2 direct calls to `List_head`**. There are no
indirect calls in the hot path: `List_all_$_1360` calls `Bench_lambda_883` directly (`eco.list.all`
with a static `callee`).

Instructions by symbol:

- command: `perf record -e instructions:u` (`ni.data`)
- equality chain ≈ 16 % ≈ 290 instructions: `eqHelp` 8.3 %, `resolveAndCompare` 2.1 %, `eqUnboxableSlot`
  1.9 %, `equalRespectingConstants` 1.3 %, `equal` 0.9 %, part of `malloc` 1.5 %
- 3 kernel allocations ≈ 16.5 % ≈ 300 instructions, **≈ 100 per allocation**: `eco_alloc_with_roots`
  5.4 %, `NurserySpace::allocate` 3.2 %, `initHeaderForTagSlow` 4.2 %, `initHeaderForTag` 2.2 %,
  `wrap` 1.5 %
- type-graph walk ≈ 14 % ≈ 250 instructions: `nodeOfSlot` 5.1 %, `view` 4.3 %, `graph` 2.1 %,
  `isOpaque` 1.5 %, `builtinOf` 1.3 %
- decode ≈ 300 instructions: `runDecoder` 6.6 %, `Json_run` 2.5 %, `StackRootGuard` x2 3.9 %
- `List.range` ≈ 145 instructions per element: `scratch_push_scalar` 3.6 %, `vector::emplace_back`
  2.3 %, `ListChainWriter::put` 2.2 %

#### 2.2 The loop body, `Bench_lambda_883` (`objdump -M intel`, 108 instructions on the hot path)

```
9f4aef: lea    rdi,[rip+0x17446a]   # __eco_evaldesc___closure_wrapper_typed_List_head_$_1357
9f4af6: mov    edx,0x800
9f4afb: mov    esi,0x1
9f4b00: call   eco_intern_closure0        ; pap for List.head (0 captures) - result is DEAD (rax overwritten)
9f4b05: lea    r14,[rip+0x18d004]         ; __eco_caf$JsonAutoBench_rows
9f4b0c: mov    rdi,QWORD PTR [r14]
9f4b0f: test   rdi,rdi / jne
9f4b1c: call   Json_Auto_encode_$_1302    ; -> Eco_Kernel_Dynamic_from_typed + Eco_Kernel_JsonAuto_fromDynamic
9f4b21: lea    rcx,[rip+0x18cff0]         ; __eco_caf$Json_Auto_decoder
9f4b28: mov    rdi,QWORD PTR [rcx] ...
9f4b43: call   Elm_Kernel_Json_run
9f4b48: mov    r15,0xffffffffffffff08     ; TLS nursery cursor (inline bump allocation of Ok)
9f4b4f: mov    rcx,QWORD PTR fs:[r15]
9f4b53: mov    rdx,QWORD PTR [rcx]
9f4b56: add    rdx,0x18
9f4b5a: cmp    rdx,QWORD PTR [rcx+0x8]
9f4b5e: ja     9f4b98                     ; -> eco_ensure_nursery_slow
9f4b60: test   al,0x4                     ; Result.map inlined: constant? / tag checks / forwarding (0x1b)
9f4b64: mov    edx,DWORD PTR [rax] ; and esi,0x1f ; cmp esi,0x1b ; je eco_follow_forward ...
9f4c12: mov    rdi,QWORD PTR [rax+0x10]
9f4c16: call   List_head_$_1357
9f4c1b: mov    rcx,QWORD PTR fs:[r15]     ; Ok (List.head ...) inline: bump + 3 stores
9f4c1f: mov    rbx,QWORD PTR [rcx]
9f4c22: lea    rdx,[rbx+0x18]
9f4c26: mov    QWORD PTR [rcx],rdx
9f4c29: mov    QWORD PTR [rbx],r12        ; header 0x100000007
9f4c2c: mov    QWORD PTR [rbx+0x8],0x0
9f4c34: mov    QWORD PTR [rbx+0x10],rax
9f4c50: call   List_head_$_1357           ; List.head rows
9f4c55: ...                               ; second Ok, inline bump (same 7 instructions)
9f4c78: cmp    rbx,rsi                    ; pointer-equal fast path (never true: two fresh Oks)
9f4c7d: ... constant/tag pre-checks ...
9f4cbb: call   Elm_Kernel_Utils_equal     ; generic structural ==
9f4cc8: cmp    rcx,0x5                    ; True?
```

My reading:

- **Allocation in compiled code is already cheap.** The inline nursery bump takes 7 instructions,
  with no barrier and no safepoint poll.
- **The costs are the calls out**: two kernel entries for `encode`, one for `run`, one for
  `equal`, and one *dead* `eco_intern_closure0`.
- `nullableMaybe` is on natively, so `List.head` returns the row itself (no `Just`). But `Ok` is
  still built twice and handed to the generic `==`.
- The `eco_intern_closure0` call survives because LLVM cannot drop a call to an external function it
  doesn't know is pure. The pap is a capture-free closure, so it could be a constant, as it is on the
  JVM (`getstatic …List_head_$_1357.INSTANCE`). The call costs about 75 instructions (TLS cache probe)
  and 3.3 % of samples.

#### 2.3 `Elm::json::nodeOfSlot` (271 instructions; hot entry shown, `perf annotate -M intel`)

```
 4.45 4b8930: push rbp ... push rbx ; sub rsp,0xb8        ; 6 pushes, 184-byte frame
10.40 4b8944: mov    rbp,rsi
      4b8951: call   Elm::tg::graph()                     ; #1: out-of-line atomic load of g_graph
      4b8964: cmp    QWORD PTR [rax],0x0 ; je            ; graph->types == null?
      4b8975: cmp    DWORD PTR [rax+0x8],ebx ; jbe       ; id < type_count  (tg::valid)
      4b8981: call   Elm::tg::graph()                     ; #2  (tg::info)
      4b898d: cmp    BYTE PTR [rax+r12*4+0x4],0x0         ; kind == Primitive?
11.22 4b8993: je     ...
      4b899b: call   Elm::tg::builtinOf(unsigned int)     ; -> meta() inlined, more bounds checks
      4b89a0: cmp    al,0x5                               ; JsonValue?
      4b89aa: call   Elm::tg::graph()                     ; #3  (tg::info again)
      4b89b2: movzx  eax,BYTE PTR [rax+r12*4+0x4]
      4b89b8: cmp al,0x5 / lea ecx,[rbp-0x6]; cmp cl,0x4 / cmp al,0x6   ; Function/Polymorphic/Dynamic/...
      4b89d6: call   Elm::tg::isOpaque(unsigned int)      ; meta() again
      4b89e3: lea    rdi,[rsp+0x58]                       ; sret buffer for a 96-byte tg::View
      4b89f1: call   Elm::tg::view(Elm::tg::Slot)
      4b89f6: movzx  eax,BYTE PTR [rsp+0x58]              ; v.form
      4b8a66: lea rcx,[rip+…] ; movsxd rax,[rcx+rax*4]
 3.40 4b8a71: add    rax,rcx ; jmp rax                    ; switch (v.form)
      4b8a9a: mov BYTE PTR [rbp+0x2],0x0 ; xorps xmm0,xmm0; movups [rbp+0x20],xmm0
 3.00 4b8aa5: movups [rbp+0x2c],xmm0 ; movups [rbp+0x8],xmm0 ; ... mov QWORD PTR [rbp+0x60],rax
 4.30 4b8ad3: mov    WORD PTR [rbp+0x0],0x501             ; build the 112-byte Node in the caller's sret
```

#### 2.4 `Elm::tg::view` (List path), the hottest symbol (11.4 %)

```
      4b2b8e: mov BYTE PTR [rsp+0x8],0xb ; mov QWORD PTR [rsp+0x20],0 ; mov DWORD PTR [rsp+0x28],0
      4b2ba7: movups [rsp+0x30],xmm0 ; movups [rsp+0x3c],xmm0 ; mov DWORD [rsp+0x4c],-1
 2.12 4b2bcb: mov    DWORD PTR [rsp+0x60],0xffffffff      ; default-construct the 96-byte View: ~12 stores
      4b2bdd: mov    rax,QWORD PTR [rip+…]                ; g_graph (inlined here)
      4b2c35: cmp    DWORD PTR [rax+0x8],ebx ; jbe        ; valid(type)
 2.90 4b2c4c: movzx  eax,BYTE PTR [r15+r14*4+0x4]         ; info(type).kind
 8.99 4b2c52: cmp    al,0x4 ; jne                         ; Custom?
 2.29 4b2e4d: cmp    al,0x9 ; ja
      4b2e5f: movsxd rax,DWORD PTR [rcx+rax*4]
12.70 4b2e63: add    rax,rcx                              ; switch (t.kind) jump table
 3.03 4b2e66: jmp    rax
 2.62 4b2f0a: mov    BYTE PTR [rsp+0x8],0x1               ; v.form = List
      4b2f0f: mov    eax,DWORD PTR [r15+r14*4+0x8]        ; elem_type_id
      4b2f18: movups xmm0,XMMWORD PTR [rsp+0x18]
18.81 4b2f1d: movups xmm1,XMMWORD PTR [rsp+0x28]          ; <- 16-byte reload of 4/8-byte stores: store-forwarding stall
      4b2f22: movups xmm2,[rsp+0x38] ; movups xmm3,[rsp+0x48]
 8.50 4b2f2c: movups [rdi+0x40],xmm3 ; 5.19 movups [rdi+0x30],xmm2 ; movups [rdi+0x20],xmm1 ; movups [rdi+0x10],xmm0
      4b2f3c: mov al,[rsp+0x8]; mov [rdi],al; mov rax,[rsp+0x9]; mov [rdi+0x1],rax; mov eax,[rsp+0x11] ...
11.26 4b2f67: movups XMMWORD PTR [rdi+0x50],xmm0          ; copy the whole View out to the sret slot
```

**About 60 % of `view`'s samples are spent building a 96-byte struct on the stack and copying it to
the caller.** The hottest single instruction (18.8 %) is a 16-byte load that overlaps narrower stores
made just before, which is the classic store-to-load-forwarding failure. The type-graph question
itself takes about 10 instructions.

#### 2.5 The kernel allocation path (3x per iteration: Dynamic, view, Ok)

`Eco_Kernel_Dynamic_from_typed` → `makeDynamicSlot` (`DynamicHeap.hpp:40`):

```
5e3298: call   eco_alloc_with_roots          ; 6 pushes, LOS threshold check, TLS heap load, then:
            3e6f59: call NurserySpace::allocate  ; bump (73-instr function)
            3e6f6f: call initHeaderForTag        ; -> call initHeaderForTagSlow (198 instrs: switch(tag),
                                                 ;    splitPhysicalSlots for Custom, memset of ext words)
5e329d: cmp    DWORD PTR [rax+0x4],0x2 ; test BYTE PTR [rax+0x1],0xfc   ; asserts (-UNDEBUG build)
5e32a9: mov QWORD PTR [rax+0x8],0x1fffa ; mov [rax+0x10],rbx ; mov [rax+0x18],rcx
5e32c8: call   Elm::Allocator::wrap(void*)   ; pointer -> HPointer, out of line
```

That is 5 calls and about 100 instructions for one 32-byte object. Compiled Elm code does the same job
in 7 instructions (§2.2). `json::makeView` and `decodeAuto`'s `makeOk` take the same path.

#### 2.6 GC

From the exit statistics:

- 33 minor GCs in 14 runs, 29.2 ms in total (≈ 2.1 ms per 82-ms run, **2.5 %**); 0 major GCs
- True mutator time: 97.5 %
- Bytes allocated by the kernels: 1,283 MB / 14 M iterations ≈ 92 B per iteration
- Promoted: 38 MB, almost all of it the `ListBacking` chunks of the `List.range` list

GC is not a factor natively. The time is mutator time spent in kernel C++.

### 3. JVM side

#### 3.1 What C2 compiles and inlines

From `-XX:+PrintCompilation` plus `CompileCommand=PrintInlining` (`pi.log`):

- Tier-4 compiles of `List_all_$_1360` (OSR and normal), `JsonMapping::nodeOfSlot`, `Walker::view`,
  `Decoders::runDecoder`, `Families::custom` and `List_rangeHelp_$_340`.
- `List_all_$_1360` inlines the whole lambda across the kernel boundary:

```
@ 20 Bench_lambda_883 inline (hot)
  @ 8 Json_Auto_encode_$_1302 inline
    @ 5 eco.kernel.experimental.Dynamic::from_typed inline → Dynamic::make → Walker$Slot::<init>, Shapes::customJO inline
    @ 8 eco.kernel.experimental.JsonAuto::fromDynamic inline → Dynamic::slotOf, Walker$Slot::of inline
      @ 4 JsonMapping::fromTyped inline
        @ 1 JsonMapping::nodeOfSlot (358 bytes)   failed to inline: hot method too big
        @ 4 JsonMapping::valueOf inline → makeView → Shapes::customJO inline
  @ 16 eco.kernel.elm.Json::run inline → Decoders::run inline
        @ 34 Decoders::runDecoder (1107 bytes)    failed to inline: hot method too big
  @ 19 Result_map_$_1358 inline → Rt::getTag, List_head_$_1357, CustomO::<init> inline
  @ 25 List_head_$_1357 inline ; @ 35 CustomO::<init> inline
  @ 38 eco.program.Eq::eq$303 inline → eq$302 inline → eq$300 inline
```

- The JVM still makes **2 calls per iteration**, to `nodeOfSlot` and `runDecoder`. Those two make
  2 more: `nodeOfSlot` → `view`, and `runDecoder` → `Families.custom`.
- **Scalar replacement:** the JFR allocation profile has only Slot, View, Node, CustomJO, Object[]
  and ConsJ. `CustomO` is 0.01 %.
- The `List_all` asm has exactly **2 inline TLAB allocations** per element: the `Walker$Slot` passed
  to `nodeOfSlot`, and the view `CustomJO`.
- The Dynamic `CustomJO`, the `Slot` inside `Dynamic.make`, both `Just`s and both `Ok`s are
  eliminated. (`repr.nullableMaybe` is off on the JVM, so `List.head` does build a `Just` there;
  EA removes it.)
- Allocated per iteration: **196 B** (G1 log: 6,556 MB freed over 35 M iterations), against 92 B
  natively.

#### 3.2 The loop: `List_all_$_1360`, C2, with perf samples

Command: `tools/jvm-perf.sh jp2 … -- CompileCommand=print,…`, then `jvm-asm-extract.py --top`.
About 150 instructions per element.

```
 0.21% +0069  movabs r10, …                 ; P2 statics: rows CAF
       +0083  cmp r10d, ConsO-klass ; jne     ; speculative type check (uncommon trap)
 0.23% +00a5  movzx r9d, byte ptr [r12+8*r10+9] ; Shapes.customs.hasSmall (registry) == false
 0.47% +00b4  mov rsi, qword ptr [r15+432]  ; TLAB top            <- new Walker$Slot (32 B)
       +00be  add r10, 32 ; cmp r10,[r15+448] ; jae slow ; mov [r15+432], r10
       +00d6  mov [rsi], markword ; vpxord zmm0 ; vmovq [rsi+8],xmm0 ; mov [rsi+16], 301 (type id)
       +0113  mov dword ptr [rsi+24], r10d    ; slot.ref = rows   (no Dynamic object anywhere)
 0.17% +0117  call nodeOfSlot                 ; ---- call #1
       +0124  … node.src == TYPED? kind checks …
 0.07% +017b  mov rcx, [r15+432] ; add 24 ; cmp ; jae ; mov [r15+432]   <- new CustomJO view (24 B)
 0.11% +01c3  mov qword ptr [rcx+8], 65525    ; tag K_VIEW
 0.72% +01cb  mov qword ptr [rcx+16], rbx     ; typeId
       +01d3  mov dword ptr [r11], r9d        ; payload
       +01e0  mov r9d, [r10+196]              ; Json_Auto_decoder CAF
       +01f0  cmp r11d, CustomJ-klass ; jne   ; decoder node type check
 0.01% +0207  call runDecoder                 ; ---- call #2
 1.08% +0218  shr r8d,10 ; cmp r8d, GenericCustom-klass …   ; Result.map: getTag inlined
 0.66% +024d  … Ok.tag == 0 …                 ; (no Just/Ok allocated: scalar-replaced)
 1.09% +027a  … ConsO check on the decoded list (List.head inlined) …
 1.02% +02e6  … ConsO check on rows (second List.head) …
 0.22% +033d  cmp r11d, r10d                  ; eq$303 → eq$302 → eq$300 folded to: same Row pointer?
 0.20% +0340  jne …
 0.63% +0346  mov r10, [rsp] ; mov r10d,[r10+8]   ; next cons cell
 0.59% +0364  mov r11,[r11+56] ; 1.50% cmp r11, Cons-klass ; je loop
```

The whole `Result.map List.head (…) == Ok (List.head rows)` costs about 30 instructions: tag and type
checks plus **one 32-bit compare of two compressed pointers**. Natively the same expression costs 2
`List_head` calls, 2 inline `Ok` allocations and a call into `Utils.equal` (~290 instructions).

#### 3.3 `nodeOfSlot`, `view` and `runDecoder` (C2 standalone)

`JsonMapping.nodeOfSlot` (≈ 120 instructions on the hot path, 24.9 % of main-thread samples):

```
 0.83% +0022  mov r10d, dword ptr [rsi+16]    ; slot.type
       +0026  movabs rcx, TypeTable.class ; mov ebx,[rcx+124]   ; TypeTable.current (a plain static)
       +0033  mov r11d,[r12+8*rbx+8] ; mov r8d,[r12+8*r11+8] ; cmp r10d,r8d ; jae   ; valid(): array bound
 1.49% +004a  … kinds[type] …  1.74% cmp r9d,3 ; 0.89% cmp r9d,1   ; kind == PRIMITIVE? (inlined)
 0.33% +00e1  cmp r11d,5 ; je   ; builtinOf == JSON_VALUE (inlined, no call)
 0.73% +0154  cmp r11d,7 ; …8 ; …9            ; DYNAMIC / WITNESS / TYPE / BYTES (inlined)
 0.06% +01ab  mov r8,[r12+8*r8+32] ; and r8d,1 ; jne   ; isOpaque (inlined)
 0.10% +01c7  call Walker.view                ; the only call
 0.27% +01e7  movabs r10, int[] (enum switch map) ; cmp r10d,2   ; switch (v.form) → LIST
 0.22% +0203  mov rax,[r15+432] ; add r10,56 ; cmp ; jae ; mov [r15+432],r10   ; new Node (56 B), TLAB
 0.66% +022f  prefetchw ; mov [rax],markword ; vpxord zmm0 ; vmovdqu64 [r10],xmm0 ; field stores
 0.40% +0278  cmp rsp,[r15+40] (poll_return) ; ret
```

`Walker.view` takes about 55 instructions: the View is allocated inline (56 B, `vpxord`/`vmovdqu64`
zeroing), then come the `TypeTable` array reads, the kind switch and the return. There are no struct
copies and no calls.

`Decoders.runDecoder` is 1,107 bytecodes but **compiles to 194 instructions**. C2 kept only the
profiled `DEC_AUTO` path; every other decoder kind is an uncommon trap (`call …; esi = -187`).
The hot path is about 70 instructions:

- check the decoder's klass (CustomJ), then `tag ∈ [5,10)?` and `tag == 23`
- devirtualise `JsonValue.autoSupport()` with a klass guard (`cmp r10d, metadata('eco/kernel/experimental/JsonAuto$1')`)
- inline `AutoDecode.decodeAuto`: `view.tag == 65525 && view.typeId == typeId`
- allocate the varargs `Object[1]` inline (TLAB)
- `call Families.custom` to build the `Ok`; this one is not inlined, 9.6 % of the main thread

The JVM also skips the native `runDecoder`'s two `StackRootGuard` shadow-stack pushes. JVM roots are
found through oop maps (`ImmutableOopMap {[0]=Oop}` at each call), so they cost nothing at run time.

#### 3.4 Main-thread profile and GC

Main-thread samples (`perf script --tid <main>`, jp2):

| method | % | ≈ ns/iter |
|---|---:|---:|
| `List_all` (lambda, Dynamic, Slot, view, Result.map, head, eq) | 25.3 | 5.8 |
| `nodeOfSlot` | 24.9 | 5.7 |
| `runDecoder` | 14.6 | 3.4 |
| `Walker.view` | 12.4 | 2.8 |
| `Families.custom` | 9.6 | 2.2 |
| `List_rangeHelp` | 9.0 | 2.1 |

GC in the default run (`-Xlog:gc`, warmup 20 / runs 15, `jgc.log`):

- 23 young pauses, 244 ms in total
- in steady state the heap is about 2 GB and the young generation about 1.2 GB
- a pause (`1237M->38M`, 7-31 ms) comes every ~150 ms, that is every ~6 runs, copying the 30-48 MB
  that is live, mostly the 1M-element `List.range` list
- the timed 15 runs saw 3 pauses (61 ms, about 4 ms per run on average). **The median of 23 ms is a
  run with no GC pause in it.**
- The 2-3 GB RSS is G1 growing the heap toward MaxHeap (3.9 GB here) so as to collect rarely, at
  196 B/iteration × 1 M iterations per run

### 4. Attribution by experiment

#### 4.1 JVM ablations

Each row is one process with `--warmup 20 --runs 15`, under flock, logged in `abl.txt`.

| flags | median / fastest ms | RSS | reading |
|---|---|---|---|
| default | 24 / 23 | 2.9 GB | |
| `-XX:-DoEscapeAnalysis` | 37 / 34 | 2.9 GB | +13 ns/iter: scalar replacement of Dynamic, Slot, 2 Just, 2 Ok |
| `-XX:-EliminateAllocations` | 35 / 32 | 2.4 GB | the same, so it is allocation elimination, not lock elision |
| `-XX:-Inline` | 152 / 151 | 3.2 GB | inlining is worth 6.5x; without it the JVM is 1.9x *slower than native* |
| `-XX:TieredStopAtLevel=1` (C1) | 161 / 160 | 2.9 GB | C1 has no EA and no profile pruning: 2x slower than native |
| `-XX:-TieredCompilation` | 23 / 22 | 2.6 GB | no difference |
| `-XX:-UseTLAB` | 190 / 189 | 2.6 GB | 7 allocations per iteration × ~24 ns each via the shared-eden slow path |
| `-XX:+UseSerialGC` | 33 / 26 | 0.56 GB | small young generation: GC pauses land in the median |
| `-XX:+UseParallelGC` | 22 / 21 | 1.2 GB | |
| `-Xmn64m` | 63 / 58 | 1.2 GB | every young GC copies the live 1M-cons range list (24+ MB): GC-bound |
| `-Xmx512m` | 39 / 20 | 0.52 GB | fastest is unchanged; the median now includes pauses |
| `dontinline Dynamic::from_typed` | 26 / 24 | 3.0 GB | the Dynamic allocation now escapes: only +2 ns |
| `dontinline Eq::eq$303` | 31 / 30 | 2.9 GB | +7 ns: per-type equality not inlined, so the Ok objects must exist |
| `dontinline List_head, Result_map` | 28 / 27 | 2.7 GB | +4 ns |
| `-XX:FreqInlineSize=2000 -XX:InlineSmallCode=20000` | 25 / **15** | 1.2 GB | C2 now inlines `nodeOfSlot`/`view`/`runDecoder` too: G1 log ≈ 18 B/iter, so Slot, View, Node, view, Object[] and Ok are all scalar-replaced; fastest run 15 ms (the median is noisy) |
| `-Xmx7350m` (report machine) | 89 / 22 | 4.0 GB | **artefact**: a ~3 GB young generation touches fresh pages each run |
| `-Xmx7350m -XX:+AlwaysPreTouch` | 23 / 21 | 3.5 GB | pre-touching removes it |
| report's flags (`-Xmx7350m`, GC threads 10/3, CICompilerCount 4), 2 processes | 102 / 24, 101 / 22 | 4.2 GB | the same page-fault artefact |

`-Xint` (`--warmup 0 --runs 1`): **3,158 ms**, i.e. 38x slower than native.

#### 4.2 Native side

- **Instruction counts per iteration**: native 1,795 (perf stat, differenced), JVM about 470 on the
  main thread (537 including the G1 workers). IPC is about 5 on both sides, so instruction count
  alone explains the 3.5x.
- **GC knob**: native GC is 2.5 % of the run (§2.6), so heap knobs cannot move this workload. I did
  not run nursery ablations: a 2.1 ms-per-run ceiling is below run-to-run noise.
- **Size scaling**: 250k → 21 ms, 1M → 81 ms, confirming the per-iteration cost is constant.

#### 4.3 Decomposition of the 59 ns/iteration gap

Per step, native times are from §2.1 (DWARF inclusive) and JVM times from §3.4 (main thread).

| step | native ns | JVM ns | gap ns | share | main cause (bucket) |
|---|---:|---:|---:|---:|---|
| `Json.Auto.encode` (Dynamic + nodeOfSlot + view + view object) | 39.1 | ~10.5 | 28.6 | 48 % | see items 1-3 below |
| `decodeValue` → `decodeAuto` → `Ok` | 12.7 | 5.6 | 7.1 | 12 % | 2 `StackRootGuard` + `optional<DecodeCtx>` + generic `makeOk` alloc natively; C2 pruned `runDecoder` to the AUTO path (a) and allocates inline (a/c) |
| `== Ok (List.head rows)` | 11.8 | ~0.5 | 11.3 | 19 % | generic `Utils.equal` walker natively; JVM per-type `eq$303` (front-end `valueEqTypes`, JVM profile only) inlined, with Ok/Just scalar-replaced (d)+(e)+(a) |
| `List.range 1 size` | 6.9 | 2.1 | 4.8 | 8 % | a runtime call per element (`eco_scratch_push_scalar` + `vector<u8>::emplace_back`, then `ListChainWriter::put` per element) against an inlined cons loop (d) |
| rest | 11.5 | ~4 | 7.5 | 13 % | dead `eco_intern_closure0` (~3 ns) (d); 2 `List_head` calls with forwarding checks (d) |
| **total** | **82** | **23** | **59** | | |

The `Json.Auto.encode` row breaks down as follows:

1. **The type-graph walk: 20.8 ns native against 8.5 ns JVM.**
   - Natively `nodeOfSlot` calls `tg::graph` 3 times, plus `builtinOf`, `isOpaque` and `view`, all
     out of line across translation units. It passes the 96-byte View and 112-byte Node structs
     through memory, and `view` hits a store-forwarding stall.
   - On the JVM, C2 inlines all the `TypeTable` accessors into `nodeOfSlot`/`view` and allocates
     Node and View by TLAB bump.
   - Bucket: (d) for the C++ kernel's shape. Cross-TU inlining is an AOT (LTO) matter, but the JVM
     wins only because its "kernel" is inlinable bytecode, so (a) as well.
2. **Two kernel heap allocations, Dynamic and view: about 16 ns native against about 1 ns JVM.**
   - Natively each goes through the 5-call, ~100-instruction allocator path.
   - On the JVM the Dynamic is scalar-replaced and the view is a 10-instruction TLAB bump.
   - Bucket: (c) allocation path, plus (a) escape analysis across the kernel boundary. Escape
     analysis is worth only ~2 ns here, per the `dontinline from_typed` row.
3. **Calls and frames: about 3 ns.** `Json_Auto_encode`, `Dynamic_from_typed`, `fromDynamic` and
   `fromTyped` frames, each with 6 pushes.

So, of the 3.5x:

- **~1.7x is the C++ shape of the Json.Auto/TypeGraph/Json kernels**: out-of-line accessors, struct
  copying, shadow-root guards, interpreter dispatch that a JIT prunes by profile.
- **~1.25x is the kernel allocation path.** Three generic `eco_alloc_with_roots` calls per iteration,
  where compiled Elm code and the JVM both bump inline.
- **~1.25x is generic structural `==`** against a per-type, inlined equality.
- **The rest is `List.range` and the dead closure-intern call.**

The JVM's own help from profile-only techniques is real but small in absolute terms:

- pruning `runDecoder` to one case: a few ns
- speculative klass checks and the devirtualised `AutoSupport` interface call: a few ns
- EA: 13 ns relative to C2 without EA (from 24 to 37 ms), but part of what EA removes (the `Just`s)
  doesn't exist natively, because native `List.head` doesn't allocate (nullableMaybe)

### 5. Classification

| # | cause | bucket |
|---|---|---|
| 1 | Kernel C++ type-graph walk compiled as many small out-of-line functions across TUs (`tg::graph`, `builtinOf`, `isOpaque`, `view`), returning 96/112-byte structs by memory; a store-forwarding stall in `view` | (d). It is not codegen, it is the shape of the C++ runtime. Portable: inline the accessors (header-only) or use LTO; return small structs |
| 2 | Kernel allocations through `eco_alloc_with_roots` → `NurserySpace::allocate` → `initHeaderForTag(Slow)` → `Allocator::wrap` (~100 instructions, 5 calls) | (c). Compiled Elm code already bumps inline (7 instructions) |
| 3 | Generic `Elm_Kernel_Utils_equal` against a per-type `Eq.eq$NNN` that C2 inlines | (e)/(d): `valueEqTypes` is a JVM-profile-only front-end setting ("the native lowering ignores it", `Config.elm:90-95`), so this is a config difference between the two builds, not JIT magic. (a) only for the inlining and scalar replacement on top of it |
| 4 | `runDecoder`'s 1,107 bytecodes compiled to the one profiled case, with uncommon traps; devirtualised `AutoSupport` interface | (a) speculative pruning and devirtualisation by profile. A native fast-path check for `kDecAuto` + view at the top of `Elm_Kernel_Json_run` gets the same result AOT |
| 5 | Escape analysis across the kernel boundary (Dynamic, Slot, Just, Ok never materialised) | (a): inlining across the kernel/runtime boundary, because kernels are bytecode. Worth ~2-13 ns |
| 6 | Shadow-stack `StackRootGuard` pushes in kernels against oop maps | (c) |
| 7 | `List.range` built by a per-element runtime call into a growable scratch buffer, then chunked | (d) |
| 8 | Dead `eco_intern_closure0` call for an unused capture-free pap, not removed because the runtime call is not known pure | (d) |
| 9 | JVM median excludes GC: a young GC every ~6 runs, 7-31 ms, so ~4 ms per run on average is not in the median. 2-3 GB RSS from G1 sizing. With the report's `-Xmx7350m` the median rises to 89-102 ms here from first-touch page faults (gone with AlwaysPreTouch) | (e) |
| 10 | Benchmark description: "encode the 20,000 rows … size times" really means O(1) per iteration (view short-cut) | (e) |
| ✗ | Report hypothesis "per-field indirect calls natively / monomorphic C2 sites in a generic codec" | **refuted**: no per-field work exists on either side |

### 6. What eco native would need, ranked by payoff for this workload

1. **A fast path for "a Json.Auto view decoded at its own type"** (AOT, cheap). In
   `Elm_Kernel_Json_run`, check `decoder->ctor == kDecAuto && classify(value) == View && id
   matches` first and return `Ok payload`. That skips `runDecoder`'s guards, `optional<DecodeCtx>`
   and `decodeAuto`'s `StackRootGuard`. Better still, make `fromTyped` for a List/Record/Custom type
   id that is known at compile time skip `nodeOfSlot` entirely: the compiler knows the type id 292
   and could emit `makeView(292, v)` directly (a `Dynamic.from` + `fromDynamic` fusion). Expected:
   ~40-45 ns of the 82 (items 1, 2, 4 above).
2. **Make the TypeGraph accessors inlinable** (AOT, cheap). Move `graph`, `valid`, `info`, `meta`,
   `builtinOf`, `isOpaque` and `ctorAt` into `TypeGraph.hpp` as inline functions, or build the
   runtime and kernels with ThinLTO. Stop default-constructing and copying the 96-byte `tg::View`
   (return a small struct, or construct in place). Expected: ~10 ns (`view` is 11 % of samples, and
   60 % of that is the copy).
3. **Inline kernel allocation** (AOT). Give the kernels a header-inline bump allocator with the same
   fast path as compiled code: TLS cursor, a limit check, a header store with the size known at the
   call site, a constant tag, no `initHeaderForTagSlow` switch, and `wrap` inlined. Keep
   `eco_alloc_with_roots` for the slow path. Expected: ~3 × 25 ns of allocation path down to ~3 × 3
   ns, i.e. ~15-20 ns.
4. **Per-type equality natively** (AOT, front end and lowering). `valueEqTypes` already gives each
   `eco.value.eq` its `type_id`. A native lowering that emits a specialised comparison (here: tag 0 /
   tag 0 → compare the Row words → pointer-equal) instead of calling `Utils.equal` would remove ~11
   ns. Even a cheaper trick helps: compare the payloads by identity before calling the generic walker.
5. **Lower `List.range` to an inline chunk-filling loop** (AOT). Today it is one
   `eco_scratch_push_scalar` call per element plus a later `ListChainWriter::put` per element.
   Expected: ~5 ns.
6. **Constant capture-free paps** (AOT). Emit a zero-capture pap as a static constant, as the JVM does
   with `INSTANCE`, or mark `eco_intern_closure0` `readnone`/`willreturn` so that LLVM deletes the
   dead call. Expected: ~3 ns.
7. Only items 4 (the inlining part), and the pruning in 1, correspond to what C2 does by profile. All
   of the above are reachable AOT because the types are static. None of them needs a JIT.

### 7. Confidence and open points

**Verified by experiment:**

- The O(1)-per-iteration structure: source plus size scaling.
- The exact native call counts (uprobes).
- The instructions per iteration on both sides (perf stat differencing).
- The native per-symbol and per-step profile (flat and DWARF).
- The JVM inlining tree, the scalar-replaced allocations (asm: 2 TLAB bumps in `List_all`; JFR
  classes) and the pruned `runDecoder` (asm).
- The GC numbers on both sides.
- All ablation rows in §4.1.

**Inferred:**

- The ns split of the JVM's `List_all` body between encode, equality and the rest is estimated from
  the asm layout, not measured separately.
- The payoff estimates in §6 are projections from the per-step costs. I did not build a modified
  native runtime: the brief forbids rebuilding the shared artifacts, and a private runtime rebuild
  was out of scope.
- The store-forwarding interpretation of the hot `movups` in `tg::view` comes from the asm pattern
  (narrow stores followed by a wide overlapping reload). The PMU event `ld_blocks.store_forward` is not
  exposed in this KVM guest, so I could not confirm it.
- With larger inlining budgets the JVM reaches 15 ms fastest, but its median stays at 24-25 ms. I did
  not find out why (possibly recompilation or GC placement).
- The 4M-size super-linearity natively (471 ms) is not investigated.

---

## Appendix: string-slice-large


Scratch and raw outputs: `W=/tmp/claude-1000/s/242787809827/scratchpad/jvmfast`, `O=$W/work/string-slice-large`.
Artifacts are the shared ones in `$W/suite/build`. All timed/profiled runs were under `flock $W/heavy.lock`.

### 1. The workload

`examples/benchmarks/src/Bench.elm:282` -> `StringSpans.benchSliceLarge 2600` -> `benchSlices 600 n`
(`examples/benchmarks/src/StringSpans.elm:122-163`):

```elm
s = text 65536                                   -- 64 Ki ASCII chars, built once
starts = List.range 0 ((65536 - 600) // 97) |> List.map (\k -> k * 97)   -- 670 offsets
firstCode t = String.foldl (\c a -> if a < 0 then Char.toCode c else a) -1 (String.left 1 t)
pass str = List.foldl (\i acc -> let t = String.slice i (i + 600) str
                                 in acc + String.length t + firstCode t) 0 starts
go left ok = ... go (left - 1) (ok && pass s == want)       -- n passes
```

Per slice (n x 670 slices per run) the program does: one `String.slice` of 600 units, a
`String.length` of the result, a `String.left 1` of the result (a 1-unit slice), and a
`String.foldl` over that 1-char string. **No slice is ever copied in 600-unit form on either
side**: 600 > the copy limit of 128 units, so both runtimes make a *view* (native: a 24-byte
`ElmStringUtf8View` heap object; JVM: an `EStr(byte[] a, off, len)` that shares the parent array).
The parent string is 1 byte/unit on both sides (native: UTF-8 large-byte body, since the string is
ASCII and `utf8_strings_enabled` is on; JVM: Latin-1 `byte[]`). The 1-unit `String.left 1` is a
*copy* on native (new 16-byte UTF-8 leaf) and a *table lookup* on the JVM (`EStrs.ASCII1[b]`).

#### Times on this machine (median / fastest ms; native warmup 3 runs 11, JVM warmup 20 runs 15)

| size | native | JVM | ratio |
|---:|---:|---:|---:|
| 2,600 (default) | 26 / 25 | 10 / 10 | 0.38 |
| 26,000 (10x) | 249 / 248 | 97 / 97 | 0.39 |

Linear in size on both sides; the ratio holds at 10x. Per slice (26,000 x 670 = 17.42 M slices
per run): **native 14.3 ns, JVM 5.6 ns**.

#### Hardware counters per slice (marginal, from two sizes, so start-up and JIT cancel)

| | instructions | cycles | branches | L1d loads | IPC |
|---|---:|---:|---:|---:|---:|
| native (`perf stat`, sizes 2,600 vs 26,000, 1+5 runs) | **392** | 58 | 75 | 76 | 6.7 |
| JVM (`perf stat -e ...:u`, sizes 26,000 vs 52,000, 20+15 runs) | **133** | 22.3 | 31 | 20 | 6.0 |

Both sides run at very high IPC (no cache problem: L1 miss rate 1.3 % native); **the gap is
instruction count: 2.95x more instructions, 2.6x more cycles**. The native figure of 392 was
confirmed exactly by single-stepping one whole slice iteration in gdb (391 instructions, trace
in `$O/g3.trace`, script `$O/g3.py`; `gdb record` cannot be used because of BMI2 `bzhi`).

### 2. Native side

#### Profile (cycles, `tools/native-perf.sh $O/np string-slice-large=26000 1 5`)

```
49.26%  Bench_lambda_2259                    (firstCode: String.left 1 + String.foldl)
29.81%  _tail_mono_inline_4426_105920$cap    (the List.foldl pass loop, String.slice inlined)
11.08%  eco_intern_closure0                  (interning a capture-free closure, result unused)
 2.93%  eco_utf8_strings_enabled             (3-instruction getter, called twice per slice)
 2.19%  [kernel]
 <0.4%  everything else (GC marker idle, list cursor, ...)
```

Instructions (`perf record -e instructions:u`): 56 % lambda_2259, 25 % tail loop, 14.7 % intern,
2.1 % utf8 getter.

#### Executed path of one slice (gdb single-step, 391 instructions), by part

| part | instr | what |
|---|---:|---|
| tail loop: list cell, clamp arithmetic, shape tests of parent, `utf8_enabled` call | ~85 | `String.slice` front half, all inline except the getter call |
| tail loop: view allocation (24 B) + `String.length` of view + spills + call | ~70 | inline bump allocation from a TLS nursery pointer |
| `Bench_lambda_2259` prologue/epilogue | 18 | not inlined into the loop (3.1 KB function) |
| `eco_intern_closure0` call (setup + body) | **48** | **dead**: the closure for `\c a -> ...` is created but never used |
| `String.left 1`: shape dispatch (jump table), `utf8_enabled` call, 16-B leaf alloc, source pointer decode (bzhi), 1-byte copy | ~86 | a fresh 1-char string every slice |
| `String.foldl` over the 1-char string: shape dispatch (jump table), stride setup, 1-byte remainder loop, 8-wide main-loop guard | ~84 | span template expansion |

Call counts per slice: 4 (`Bench_lambda_2259`, `eco_intern_closure0`, `eco_utf8_strings_enabled` x2).
Heap allocations per slice: 2 (24-B view + 16-B leaf) = 40 B; the GC stats agree: 3,949.5 MB
reclaimed / 104.5 M slices = 39.6 B/slice. Forwarding checks (`and x,0x1f; cmp x,0x1b; je`)
executed per slice: **15**; tag `and 0x1f` extractions: 22; indirect jumps (jump tables): 2.

#### The tail loop: `String.slice` inline + view allocation (gdb trace, Intel)

```
; list cell: forwarding check, Cons tag (6), head (Int start), tail
+64   mov ecx,DWORD PTR [r13+0x0] ; and edx,0x1f ; cmp edx,0x1b ; je <fwd>   ; forwarding check
+85   and ecx,0x1f ; cmp ecx,0x6 ; jne ...                                   ; Cons?
+93   mov r14,QWORD PTR [rbx+0x8]          ; head = start
+102  mov r8,QWORD PTR [rbx+rcx*1]         ; tail
; parent length: forwarding check again, then header.size
+201  mov edx,DWORD PTR [r12] ; and edx,0x1f ; cmp edx,0x1b ; je <fwd>
+220  mov ecx,DWORD PTR [rcx+0x4]          ; len (re-read every slice: calls in the loop are statepoints)
; JS slice clamping, branch-free (sar/andn/cmov) x2
+268  mov rsi,r14 ; sar rsi,0x3f ; and esi,ecx ; add rsi,r14 ; mov rdi,rsi ; sar rdi,0x3f
+287  andn r14,rdi,rsi ; cmp r14,rcx ; cmovge r14,rcx     ; ... same for end ...
; eco.string.width: third forwarding check + tag range test
+352  mov ecx,DWORD PTR [r12] ; and ecx,0x1f ; cmp ecx,0x1b ; je ... ; add ecx,-23 ; cmp ecx,-2 ; setb cl
+700  call eco_utf8_strings_enabled        ; lea rax,[g_allocator_storage]; mov al,[rax+0x50]; ret
+709  cmp r10,0x80 ; jg +925               ; > 128 units -> rest_view
; eco.string.rest_view: 4th forwarding check, slice-of-slice test, bump-allocate 24 B
+929  mov ebx,DWORD PTR [r12] ; ... cmp r13d,0x1b ; je ... ; and ebx,0x1b ; cmp ebx,0x11
+991  mov rcx,0xffffffffffffff08 ; mov rcx,QWORD PTR fs:[rcx]   ; TLS nursery
+1002 mov r15,QWORD PTR [rcx] ; lea rdx,[r15+0x18] ; cmp rdx,QWORD PTR [rcx+0x8] ; ja <slow>
+1019 mov QWORD PTR [rcx],rdx              ; bump
+1022 mov edx,DWORD PTR [r12] ; ... cmp edx,0x1b ; je ...       ; 5th forwarding check, same object
+1070 shl r10,0x20 ; lea rcx,[r10+rdx*4] ; add rcx,0x11         ; header: len<<32 | Tag_StringUtf8View
+1082 mov QWORD PTR [r15],rcx ; mov QWORD PTR [r15+0x8],rsi ; mov QWORD PTR [r15+0x10],r11
; String.length of the new view: forwarding check on an object allocated 10 instructions ago
+428  mov edx,DWORD PTR [r15] ; and edx,0x1f ; cmp edx,0x1b ; je ... ; mov ebx,DWORD PTR [rcx+0x4]
; papExtend singleton_fast of the firstCode closure: forwarding check on the closure, then a direct call
+482  mov ecx,DWORD PTR [r9] ; and ecx,0x1f ; cmp ecx,0x1b ; je ...
+503  mov [rbp-0x60],r13 ; mov [rbp-0x68],r8 ; mov [rbp-0x58],r9 ; mov [rbp-0x50],r12   ; GC-root spills
+522  call Bench_lambda_2259
```

Reading: the slice itself is cheap and allocation-light (one inline 24-byte bump), but it is
wrapped in five header loads + forwarding checks on two objects, an out-of-line getter call, and
spills around the call. The parent length is reloaded each iteration because the loop contains
statepoint calls (RS4GC relocation), so it cannot be hoisted.

#### `Bench_lambda_2259` (firstCode): intern + `String.left 1` + `String.foldl`

```
+0    push rbp ; mov rbp,rsp ; push r15 ; push r14 ; push r13 ; push r12 ; push rbx ; sub rsp,0x38
+17   mov [rbp-0x38],rdi
+21   lea rdi,[__eco_evaldesc___closure_wrapper_typed_Bench_lambda_2260_ri] ; mov edx,0x7401000 ; mov esi,2
+38   call eco_intern_closure0       ; 44 instructions: 6 pushes, TLS literal table, heapGeneration
                                     ; epoch check, 512-entry direct-mapped cache probe, 6 pops; RESULT UNUSED
; String.left 1 = slice 0 1: forwarding checks, length, "whole?" test, width test
+63   mov ecx,DWORD PTR [rdi] ; and edx,0x1f ; cmp edx,0x1b ; je ...   (x2 on the same header)
+209  call eco_utf8_strings_enabled
; eco.span.alloc small_u8 of 1 unit: bump 16 B
+218  mov rax,0xffffffffffffff08 ; mov rax,QWORD PTR fs:[rax] ; mov r15,[rax] ; lea rcx,[r15+0x10]
+236  cmp rcx,[rax+0x8] ; ja <slow> ; mov [rax],rcx
+252  mov eax,0xfca02400 ; add rax,0x435fdc16 ; mov [r15],rax ; mov QWORD PTR [r15+0x8],0
; eco.span.cursor of the source view: shape dispatch through a jump table
+293  and edx,0x1f ; add edx,-3 ; cmp edx,0x13 ; ja ... ; lea rsi,[table] ; movsxd rdx,[rsi+rdx*4] ; add rdx,rsi ; jmp rdx
+580  mov rcx,[rax+0x8] (view.base) ; mov ebx,[rax+0x10] (offset) ; fwd check on base ; cmp 0xe / 0x14 (large byte body)
+719  mov al,0x2b ; bzhi rax,QWORD PTR [rcx+0x8],rax ; test edx,0x10000 ; add rax,rbx     ; decode body pointer
+1235 fwd check ; movzx eax,BYTE PTR [rax] ; mov BYTE PTR [r15+0x8],al                     ; copy 1 byte
; String.foldl over the new 1-char leaf: shape dispatch again (second jump table), loop setup
+1608 test r15b,0x4 ; ... fwd check ; lea ecx,[rax-0x15] ; cmp ecx,2 ; sbb ; cmp eax,0x10 ...
+1710 mov r10d,1 ; mov QWORD PTR [rbp-0x48],0 ; mov QWORD PTR [rbp-0x50],0 ; mov r12,-1 ; ...
+1951 fwd check ; and edx,0x1f ; add edx,-3 ; cmp edx,0x13 ; ... jmp rdx                ; jump table #2
+2400 fwd check ; mov edx,DWORD PTR [r14+0x4] (len) ; mov rsi,rdx ; and rsi,7 ; je ...
+2464 mov rdi,r12 ; movzx r12d,BYTE PTR [rcx] ; inc rcx ; test rdi,rdi ; cmovns r12,rdi ; dec rsi ; jne   ; 1 iteration
+2486 cmp edx,8 ; jb ...                                                        ; 8-wide main loop skipped
+3105 mov rax,r12 ; add rsp,0x38 ; pop rbx ; pop r12 ; pop r13 ; pop r14 ; pop r15 ; pop rbp ; ret
```

Why the code has this shape (MLIR `bench.native.txt.mlir:117699` and `:135226`, LLVM `bench.ll`):
- `eco.papCreate` of the 0-capture lambda `@Bench_lambda_2260` at the top of `Bench_lambda_2259`
  feeds `eco.string.foldl`, which has a static `callee = @Bench_lambda_2260` and does not use the
  closure. LLVM keeps the call because `eco_intern_closure0` is a GC statepoint (not
  `readnone`/removable): `bench.ll` shows `%statepoint_token = call ... @eco_intern_closure0`
  with no `gc.result` use.
- `eco.string.utf8_enabled` lowers to a call of the runtime's
  `extern "C" uint8_t eco_utf8_strings_enabled()` (`runtime/src/allocator/RuntimeExports.cpp:5130`),
  a 3-instruction getter of a global config byte that is not inlined into Elm code.
- Every inline heap read goes through `__eco_resolve_fwd` (`runtime/src/codegen/Passes/EcoToLLVMHeap.cpp:27-31`):
  a header load + `and 0x1f; cmp 27; je`. HEAP_006 says forwarding headers exist only inside GC
  pauses, yet the check is emitted on every read, including on an object allocated a few
  instructions earlier.
- The string ops are span templates (`EcoSpanTemplate.cpp`) generic over the four String shapes
  (flat / UTF-16 large / UTF-8 view / UTF-8 leaf / rope / slice), so each use dispatches through
  a jump table on the tag; nothing carries the fact that `t` is a view of an ASCII large body.
- There is no 1-char ASCII string cache in the native runtime (grep for one found nothing), so
  `String.left 1` allocates and copies.

#### GC evidence (native exit statistics, size 26,000, 1+5 runs)

Minor GCs: 65, total 38.5 ms (avg 0.59 ms) for ~1.5 s of benchmark: **~2.6 % of wall**; no major
GC; 3,949.5 MB reclaimed (39.6 B/slice = the two allocations above). Survival is tiny. GC is not
where the gap is.

### 3. JVM side

#### What gets compiled and inlined

`-XX:+PrintCompilation` (warmup 20, runs 15): C2 (tier 4) compiles `String::slice`, `EStrs::slice`,
`EStrs::sub/share/copyRange`, `Bench_lambda_2259`, `Bench_lambda_2260`, then
`P15::_tail_mono_inline_4405_95864$cap` (OSR @32, then normal). In a long run (`jvm-perf.sh`) the
compile root becomes `P13::_tail_go_37922$cap` (95.3 % of samples) with everything inlined into it.

PrintInlining for the loop (final C2 compile, `$O/jinl.txt`): everything is inlined:
`Rt::getTag`, `String::slice` -> `EStrs::slice` -> `sub` -> `subFlat` -> `share` -> `EStr::<init>`,
`Rt::stringLength`, `Bench_lambda_2259` -> `String::slice` (the `left 1`) -> `copyRange`,
`StringLoops::flat/length`, `EStr::codePointAt/unitAt`, `Bench_lambda_2260`. (The first C2 compile
had "callee uses too much stack" / "too large" for `String::slice` and `Bench_lambda_2259`; the
recompiles inline them as "hot".)

eco-jvmc already dropped the dead closure: `javap -c` of `P13.Bench_lambda_2259` shows no closure
creation at all; the foldl is an inline loop with `invokestatic P15.Bench_lambda_2260`.

#### The hot code (PrintAssembly of `_tail_go_37922$cap`, perf % per instruction, same process; `$O/jp2.asm.txt`)

```
; list cell: class-pointer checks of the speculated shapes (GenericCustom / Custom / NullCons / Empty / ConsJ)
  3.50% +0x0100  add r9, r13
  2.00% +0x0103  mov r11d, dword ptr [r11 + 8]
        +0x0111  mov r8, qword ptr [r15 + 48]  ; test dword ptr [r8], eax   {poll}   ; safepoint poll
        +0x012b  mov r8d, dword ptr [r12 + 8*r10 + 4] ; shr r8d, 10 ; cmp r8d, 16916 {GenericCustom} ; je ...
  2.74% +0x014e  mov r11, qword ptr [r11 + 56]
  3.36% +0x0152  movabs r9, {metadata('eco/runtime/Custom')} ; cmp r11, r9 ; je ...
        +0x0165  cmp r8d, 17109 {NullCons} ; je ... ; cmp r10d, {Empty} ; je ... ; cmp r8d, 16914 {ConsJ} ; jne <trap>
; EStrs.slice clamping on the parent (parent known to be an EStr: checked once, before the loop)
        +0x0190  mov r8d, dword ptr [r14 + 12]          ; parent.len
  1.61% +0x0194  mov rbx, qword ptr [r11 + 16]          ; start (unboxed long in ConsJ)
        +0x019b  add rcx, qword ptr [rsp + 40]          ; end = start + 600
        +0x01a0  test rbx,rbx ; jl ; test rcx,rcx ; jl ; cmp rbx,r10 ; jg ; cmp rcx,r10 ; jg ; cmp rbx,rcx ; jge
        +0x01d6  test r9d,r9d ; jl ; cmp r9d,r10d ; jg ; cmp r10d,r8d ; jg     ; Objects.checkFromToIndex
        +0x01fa  sub r10d, r9d ; cmp r10d, r8d ; je ...                     ; whole string?
        +0x0206  mov edi, r9d ; add edi, dword ptr [r14 + 8]    ; off = parent.off + from
        +0x020d  mov ecx, dword ptr [r14 + 20]                  ; parent.a (byte[])
        +0x0211  cmp r10d, 128 ; jle ...                        ; > SLICE_COPY_MAX -> share()
; share(): new EStr(a, off, 600) -- SCALAR-REPLACED: its three fields live in xmm5/xmm4/xmm7
  0.91% +0x0222  lea r9, [r12 + 8*rcx]
  1.19% +0x0226  vmovd xmm5, r10d          ; view.len
  1.22% +0x022b  vmovd xmm4, edi           ; view.off
  0.60% +0x022f  vmovd xmm7, ecx           ; view.a
; String.length t + String.left 1 t: copyRange k==1 -> ASCII1[b[off]] (cached 1-char EStr, no allocation)
  1.85% +0x02b3  add r13, rdx                            ; acc += length
        +0x02d3  mov r10d, dword ptr [r12 + 8*rcx + 8] ; cmp edi, r10d ; jae <trap>   ; bounds check
  1.98% +0x02e5  movsx r10d, byte ptr [r10 + rdi + 12]  ; b[off]
  3.92% +0x02eb  cmp r10d, 128 ; jae ...
        +0x02f8  movabs r8, {oop(EStr[128] ASCII1)} ; mov edi, dword ptr [r8 + 4*r10 + 12]   ; ASCII1[c]
; String.foldl over that 1-char EStr: load its len/off/a, bounds checks, strip-mined loop (<=1000/chunk)
  1.69% +0x0307  mov ecx, dword ptr [r12 + 8*rdi + 12]  ; len
  6.89% +0x030c  test ecx, ecx ; jle ...
  1.42% +0x0314  mov r9d, dword ptr [r12 + 8*rdi + 20]  ; a
        +0x0319  mov r8d, dword ptr [r12 + 8*r9 + 8]    ; a.length
 19.94% +0x031e  mov r10d, dword ptr [r12 + 8*rdi + 8]  ; off   (samples pile up on the load chain)
        +0x0323  cmp r10d, r8d ; jae ... ; ... lea rbx,[rbx+rdx-1] ; cmp rbx,r8 ; jae ...  ; range checks hoisted
  5.31% +0x0364  cmp esi, 1000 ; mov r10d,1000 ; cmova esi,r10d                 ; strip mining
        +0x037c  movsx r10d, byte ptr [r8 + r10 + 12]                            ; the char
  6.06% +0x0382  inc ebx ; test r9,r9 ; jge ... ; mov r9d,r10d ; cmp ebx,esi ; jl
        +0x0394  mov r10, qword ptr [r15 + 48] ; test dword ptr [r10], eax {poll}
```

Counts: the hot region (+0x0100..+0x03a4) is 158 static instructions with **no calls** (the only
`call`s in the method go to `UncommonTrapBlob`), **no allocation** (the only `[r15+...]` accesses
are the two safepoint polls), no `ymm`/`zmm` (no vectorisation; none needed), 2 safepoint polls.
Marginal measured: 133 instructions, 31 branches, 20 L1d loads per slice.

What happened to:
- **the slice view**: scalar-replaced. `new EStr(a, off, 600)` never exists; its fields are kept
  in xmm registers and the subsequent `String.length t` and `String.left 1 t` read them directly.
  Confirmed by GC counts: 9 young GCs with default flags vs 33 with `-XX:-EliminateAllocations`.
- **`String.left 1`**: no allocation by design: `EStrs.copyRange` returns `ASCII1[b[o]]` for k==1
  (`runtime/jvm/src/eco/runtime/EStrs.java:68`, `:880`). This is a kernel algorithm, not a JIT
  trick.
- **the closure for the foldl lambda**: never created (eco-jvmc lowering), `Bench_lambda_2260` inlined.
- **type dispatch**: one class-pointer compare per object, with uncommon traps for the other
  shapes (the parent is checked to be `EStr` once outside the loop: `cmp r11d, {EStr}` at +0x00e2);
  versus native's two jump tables + range tests per slice.
- **bounds checks**: present but cheap (`Objects.checkFromToIndex` intrinsified to compares; the
  foldl's range checks are hoisted to one check per loop entry).
- **GC**: `-Xlog:gc`: 9 young pauses of 3-4 ms over the whole 35-run process (~3.5 s), all from
  the setup / list building, none attributable to slices.

### 4. Attribution by experiment

#### JVM ablations (size 26,000, warmup 20, runs 15, one process each; `$O/abl-*.gc`)

| flags | median ms | young GCs | vs default |
|---|---:|---:|---:|
| default | 97 | 9 | 1.00 |
| `-XX:-DoEscapeAnalysis` | 104 | 33 | 1.07 |
| `-XX:-EliminateAllocations` | 105 | 33 | 1.08 |
| `-XX:CompileCommand=dontinline,eco.kernel.elm.String::slice` | 154 | 33 | 1.59 |
| `-XX:CompileCommand=dontinline,eco.program.P13::Bench_lambda_2259` | 127 | 33 | 1.31 |
| `-XX:-Inline` | 510 | 64 | 5.26 |
| `-XX:TieredStopAtLevel=1` (C1 only) | 484 | 64 | 4.99 |
| `-XX:-UseTLAB -XX:-DoEscapeAnalysis` | 498 | 64 | 5.13 |
| `-XX:+UseSerialGC` | 92 | 42 | 0.95 |

Reading:
- **Escape analysis is worth only ~7 %** here: when the 24-byte view is really allocated, TLAB
  bump allocation + young GC of dead objects costs ~0.4 ns/slice. So "the JVM elides the slice"
  is true but is *not* the explanation of the gap.
- **Inlining is the big lever**: with the kernel calls not inlined (-Inline) the JVM is 2x slower
  than native. Not inlining only `String.slice` costs +59 %; not inlining only `firstCode` +31 %.
  Inlining matters because, once inlined, C2 sees one concrete `EStr` with known fields and drops
  the generic shape handling, and it lets scalar replacement and register allocation work across
  the former call boundaries.
- Allocation done without a TLAB is very costly (5.1x), so the inline bump allocation (which
  native also has) is essential for whoever allocates; native does have it.

#### Native: perf-attributed costs (no re-lowering was done; numbers from the cycle profile and the exact instruction trace)

| component | cycles share | instr/slice |
|---|---:|---:|
| `eco_intern_closure0` (dead closure) + call setup | ~12 % | 48 |
| `eco_utf8_strings_enabled` x2 + call overhead | ~3-4 % | ~12 |
| minor GC | ~2.6 % of wall | - |
| `String.left 1` as an allocate+copy instead of a cached 1-char string | (inside lambda_2259) | ~86 (JVM ~10) |
| `String.foldl` template over a 1-char string (2nd jump table, loop setup) | (inside lambda_2259) | ~84 (JVM ~25) |
| 15 forwarding checks (header load + and + cmp + je) | spread | ~65 |
| `Bench_lambda_2259` not inlined: prologue/epilogue/root spills | spread | ~30 |

#### Decomposition of the 2.57x (native 14.3 ns -> JVM 5.6 ns; 392 vs 133 instructions)

- **~15-17 % of native time (about 0.4 of the 2.57x)**: things that are plainly wasted: the
  dead `eco_intern_closure0` call (11 % self + call setup) and the two out-of-line
  `eco_utf8_strings_enabled` calls (3 %). Removing them alone would take native to ~12 ns.
- **~2.6 %**: GC of the 40 B/slice that native allocates (JVM: 0 B/slice). Small.
- **~45-50 % of native time (the bulk of the remaining ~2.1x)**: code shape inside the slice /
  left / foldl path: native executes ~170 instructions for `String.left 1` + `String.foldl` on a
  1-char string (allocate leaf, decode body pointer, copy, then two generic shape dispatches)
  where the JVM executes ~35 (cached `ASCII1` entry, loop over its fields, monomorphic). Roughly
  half of this is the **algorithm** (`ASCII1` cache vs allocate + copy, bucket b) and half the
  **generic multi-shape template + forwarding checks** that C2 avoids by speculating on `EStr`
  (buckets a, d).
- **The rest (~15-20 %)**: forwarding checks and spills in the tail loop and around the
  non-inlined `firstCode` call (bucket d).
- Escape analysis / scalar replacement of the 600-unit view: **~7 % of JVM time**, i.e. a minor
  part of the gap (measured by `-XX:-EliminateAllocations`).

These fractions for native are perf/trace attributions, not ablations: the shared native binary
was not re-lowered with any part removed.

### 5. Classification of the causes

| cause | bucket |
|---|---|
| `String.left 1` returns a cached 1-char `EStr` on the JVM (`EStrs.ASCII1`), native allocates a 16-B leaf and copies 1 byte | **(b)** algorithm/representation, portable |
| Dead `eco.papCreate` of a 0-capture closure in `firstCode`: native calls `eco_intern_closure0` (48 instr, 11 % cycles) every slice; eco-jvmc never emits it | **(d)** native codegen overhead (statepoint call not removable as dead) |
| `eco.string.utf8_enabled` lowered to an out-of-line runtime call (twice per slice) | **(d)** non-inlined tiny runtime helper |
| Forwarding check on every heap read (15 per slice), including fresh objects, though HEAP_006 says forwards exist only during GC | **(d)** (and **(c)**: a GC-design cost the JVM's moving collector does not put on mutator reads) |
| Generic multi-shape String templates (jump-table dispatch per op, twice per slice) vs C2's single class check with uncommon traps | **(a)** speculative type narrowing; partly **(d)** (the shape of `t` is statically "view of ASCII large body" here, an AOT pass could propagate it) |
| Kernel `String.slice`/`left`/`foldl` inlined into the loop on the JVM (C2 inlining across the kernel boundary, Java kernels are bytecode); native inlines the slice op (MLIR op), but `firstCode` stays an out-of-line call | **(a)** inlining; **(d)** LLVM did not inline the 3 KB `Bench_lambda_2259` |
| View object scalar-replaced on the JVM (0 B/slice), native allocates 24 B + 16 B per slice | **(a)** escape analysis (worth ~7 % JVM-side) + **(c)** 2.6 % native GC |
| Timer resolution at size 2,600 (10-26 ms vs 1 ms clock); the ratio is the same at 10x | **(e)**, not material |

### 6. What eco native would need (ranked by estimated payoff for this workload)

1. **A cached 1-char ASCII string table for `String.left/slice/fromChar` of 1 unit** (like
   `EStrs.ASCII1`): removes the 16-B allocation and ~50-60 instructions; with item 3 the foldl
   over a known 1-char leaf also becomes trivial. Cheap AOT/runtime change (bucket b). Est. 10-20 %.
2. **Drop dead `eco.papCreate` of capture-free closures** (or make `eco_intern_closure0` a
   gc-leaf, `readonly`/`willreturn` call that LLVM may delete, or intern 0-capture closures as
   static constants at compile time): the closure feeding `eco.string.foldl` with a static
   `callee` is unused. Est. ~12 % (measured self time 11.1 %). Cheap AOT change.
3. **Inline `eco_utf8_strings_enabled`** (load the config byte directly, or fold it to a
   link-time constant, or hoist it out of the loop): ~3-4 %. Trivial.
4. **Stop emitting forwarding checks on mutator reads where HEAP_006 guarantees no forwarding
   word can exist** (at minimum on freshly allocated objects and objects already checked since
   the last statepoint): ~65 instructions/slice, perhaps 10-15 %. AOT change, but needs a GC
   design argument (why the check exists at all outside pauses) — check the invariants first.
5. **Shape propagation for span templates**: the result of `rest_view` / a 1-unit `span.alloc
   small_u8` has a statically known tag; feeding that to the next `eco.string.*` template would
   remove both jump tables and the multi-shape setup. AOT-able (no profile needed here, since
   the shape is known from the producing op); a general solution across function boundaries
   would want either inlining of `firstCode` or profile-guided speculation (JIT-like).
6. **Inline `firstCode` into the loop** (LLVM inline threshold / `alwaysinline` for
   `singleton_fast` callees of a single call site): saves ~30 instructions of prologue/spills and
   enables 5. Cheap.
7. GC/nursery tuning: not worth it (2.6 %).

Items 1-4 together would plausibly bring native to roughly 8-9 ns/slice (from 14.3); reaching
the JVM's 5.6 ns needs 5-6 as well. None of these requires a JIT: the JVM's real JIT advantages
here (speculating `EStr`, scalar replacement) are worth less than the plain overheads listed.

### 7. Confidence and open points

Verified by experiment/measurement: the times and the ratio at 1x and 10x; per-slice
instruction/cycle/branch/load counts on both sides (perf stat at two sizes); the native per-slice
instruction count by exact single-stepping (391 = 392); every claim about what the native path
executes (gdb trace); allocation bytes per slice (GC stats); that the JVM hot loop has no calls
and no allocation (PrintAssembly + perf in the same process) and that the view is scalar-replaced
(GC counts with `-EliminateAllocations`); all JVM ablation numbers (single process each, but
large and consistent effects).

Inferred, not ablated: the native decomposition percentages (from perf self-time and the
instruction trace; no re-lowered native variant was built), and the estimated gains of the
proposed fixes. The JVM instruction split by phase (~10 / ~25 per operation) is read off the asm,
not measured separately. The reason for the forwarding checks on mutator reads (given HEAP_006)
was not investigated.

The report's hypothesis "a sub-range view / `Arrays.copyOfRange` on the JVM" is **half right**:
the JVM does make a sub-range view (no `copyOfRange`: 600 > `SLICE_COPY_MAX` = 128), and C2 even
scalar-replaces it, but native also makes a view (24-byte `ElmStringUtf8View`), and the view
elision is worth only ~7 %. The gap is mostly instruction count around the slice: a dead
closure-intern call, out-of-line config getter calls, forwarding checks, and an allocate+copy
plus generic templated fold for the `String.left 1` / `String.foldl` that the benchmark's
self-check does per slice.

Files: `$O/np.*` (native perf), `$O/ninst.*` (instruction sampling), `$O/g3.trace`/`g3.short`
(native single-step trace), `$O/jp2.*` (JVM perf + asm), `$O/jinl.txt` (inlining),
`$O/jpc.txt` (PrintCompilation), `$O/abl-*.gc` (ablation GC logs).

---

## Appendix: levenshtein


Workload `levenshtein=70`. W = `/tmp/claude-1000/s/242787809827/scratchpad/jvmfast`, my scratch
dir = `$W/work/levenshtein/`. All timed/profiled runs used `flock $W/heavy.lock`. The /work tree was
not modified.

### TL;DR

* The hypothesis from the report ("per-cell minimum carried along Lists of short-lived cons cells
  and tuples: TLAB bump allocation plus escape analysis beat the native allocator/minor GC") is
  **mostly wrong**. Native allocation of the cons cell and the tuple is already an inline bump. Native
  minor GC takes 2.5 % of the wall time. Escape analysis is worth only ~15 % on the JVM.
* **The dominant cause is a data representation that only native uses: chunked lists.**
  Natively, `List.reverse` (the `eco.list.reverse` span template) always returns a *chunk chain*: a
  `ListBacking` array plus `ConsChunk` views. `++` (`__eco_list_append_k3`) produces chunks too. The
  user-written `go` loop pattern-matches `up :: restPrev` and `cb :: restB` on such lists. In a module
  with `eco.list_chunks`, each `eco.project.list_tail` becomes `eco_list_tail_hybrid` →
  `alloc::listTailOf`, and for a chunk view that **allocates a fresh 32-byte `ConsChunk` view per
  element**, through the out-of-line allocator (`eco_alloc_with_roots` → `NurserySpace::allocate` →
  `initHeaderForTagSlow` → `Allocator::wrap`). The JVM backend has no chunked lists. Its tail is a
  `getfield`.
* Measured by re-lowering the same MLIR with only the list representation changed:
  **163 ms → 112 ms** (the previous row `prev` is plain cons) **→ 68 ms** (`b` is plain cons too).
  So ~95 of the 119 ms gap (~80 %) is chunk-view allocation on list traversal. The remaining
  68 vs 44 ms has three parts: a dead tuple allocation per cell that native does not remove, two
  out-of-line head-reader calls per cell, and GC.
* Why the JVM peaks at 1.8-2.4 GiB RSS: **G1's adaptive young-generation sizing, not allocation
  volume.** The JVM allocates *less* than native: 292 MB/run against 656 MB/run. The live set is about
  1 MB. G1 pays ~1.5-2.5 ms fixed per young pause, and to meet its GC-time goal it grows eden to about
  1.16 GB (heap committed 1944 MB). `-Xmx512m` gives 39 ms at 394 MiB RSS, and `-XX:+UseParallelGC`
  gives 43 ms at 747 MiB.

### 1. The workload

`/work/examples/benchmarks/src/Levenshtein.elm`. Bench table: `Bench.elm:200`
(`Workload "levenshtein" … Levenshtein.bench 70 70`).

Hot path, `distance` (lines 88-125):

```elm
step ca ( i, previous ) =                         -- List.foldl step (0, firstRow) a : once per row
    let
        go bs prev left diagonal acc =            -- once per DP cell
            case ( bs, prev ) of
                ( cb :: restB, up :: restPrev ) ->
                    let cost = if ca == cb then 0 else 1
                        cell = min (min (up + 1) (left + 1)) (diagonal + cost)
                    in  go restB restPrev cell up (cell :: acc)
                _ -> List.reverse acc
    in case previous of
        first :: rest -> ( i + 1, go b rest (i + 1) first [ i + 1 ] )
        [] -> ( i + 1, previous )
```

Each cell does two list pattern matches (`b : List Char`, `prev : List Int`), one Char compare, two
`min`, and one cons (`cell :: acc`). Each row does one `List.reverse` (of about 300 Ints) and one
tuple. I counted the cells exactly with a Python port (`$W/work/levenshtein/py/cells.py`; its sum of
distances, 3382, matches `known`): **6,084,286 cells and 21,015 rows per run**. Strings are 200-349
characters long.

Both backends compile the same MLIR shape: `List_foldl_$_5508` → `eco.list.foldl` with the callee
`Bench_lambda_4487$cap` (step, a direct call on both sides), and `go` → `_tail_go_96671$cap` (native)
or `_tail_go_87643$cap` (JVM), an `scf.while` loop. In the MLIR the loop body starts with
`eco.construct.tuple2 %bs, %prev` (the `case (bs, prev)` scrutinee) and then reads it back with
`eco.project.tuple2`.

Times on this machine (median/fastest ms, fresh processes; native warmup 3 runs 11, JVM warmup 20
runs 15):

| | runs | ms | ns/cell | peak RSS |
|---|---|---|---|---|
| native `bench` | 3 processes | 163/162, 164/162, 162/161 | 26.8 | 235 MiB |
| JVM default (G1) | 3 processes | 45/44, 44/43, 45/44 | 7.2 | 1.82 GiB |

### 2. Native side

#### 2.1 Where the cycles go

`flock … tools/native-perf.sh $L/nperf levenshtein=70 3 11` (flat, cycles):

```
18.75%  _tail_go_96671$cap          (the go loop)
12.91%  Elm::alloc::listTailOf       <- tail of a chunk view
10.64%  List_reverse_$_39            (eco.list.reverse template: builds backing + view)
10.10%  eco_alloc_with_roots         <- view allocation
 8.50%  eco_cons_head_i64            <- out-of-line head read (prev)
 7.00%  Elm::initHeaderForTagSlow    <- view allocation
 6.87%  Elm::NurserySpace::allocate  <- view allocation
 5.56%  Elm::Allocator::wrap         <- view allocation
 4.63%  eco_cons_head_char           <- out-of-line head read (b)
 3.02%  Elm::initHeaderForTag        <- view allocation
 2.60%  __eco_list_append_k3         (pair generation, ++)
 1.50%  eco_list_tail_hybrid
```

The DWARF call graph (`native-perf.sh … 1 4 dwarf`, children view) shows
`_tail_go_96671$cap` at 87.8 % inclusive. Below it, `Elm::alloc::listTailOf` is **43.96 %
inclusive**, of which `consChunkView (inlined)` accounts for **35.3 %** and
`eco_alloc_with_roots` for 23.9 %. The head readers take 13.3 % and `List_reverse_$_39` 9.7 %.
Allocation plus tail-of-chunk-view therefore costs **~44 % of all cycles**. GC worker threads are
under 1 %.

Instruction samples (`perf record -e instructions:u -c 1000003`, warmup 0 runs 11; this mode
measured the 12.0 G-instruction calibration spin loop exactly): **1,626 M instructions/run = 267
instructions per cell.** By symbol: go loop 23 % (~62 per cell), the chunk-tail and allocation chain
46.6 % (~124 per cell), head readers 16.7 % (~45 per cell), reverse template 11.4 % (~30 per cell).
(`perf stat -e instructions:u` gave about 2.4x more, an implausible IPC of 6. I believe it also
counted the spinning GC helper threads, so I don't use it.)

#### 2.2 The hot loop, annotated (`$L/nperf.annotate.txt`, `perf annotate -M intel`)

Loop head. This is the dead tuple `(bs, prev)` allocated inline every iteration, followed by the
`get_tag` of `bs`:

```
  0.00 : 695c00: mov    rcx,QWORD PTR fs:[rdi]          ; TLS -> nursery bump state
  0.48 : 695c04: mov    rax,QWORD PTR [rcx]             ; bump ptr
  7.80 : 695c07: lea    rdx,[rax+0x18]                  ; +24 B  (Tuple2)
  0.53 : 695c0b: cmp    rdx,QWORD PTR [rcx+0x8]         ; limit
  0.00 : 695c0f: ja     695e2f                          ; -> eco_alloc_inline_slow
  1.22 : 695c15: mov    QWORD PTR [rcx],rdx
  1.97 : 695c18: mov    QWORD PTR [rax],rsi             ; header 0x1800000004 (Tuple2)
  1.43 : 695c1b: mov    QWORD PTR [rax+0x8],r12         ; bs
  0.20 : 695c1f: mov    QWORD PTR [rax+0x10],r15        ; prev   -- never read back: projections use r12/r15
  0.00 : 695c23: test   r12b,0x4                        ; embedded constant ([])?
  0.04 : 695c29: mov    ecx,DWORD PTR [r12]             ; header of bs
  2.32 : 695c2d: mov    edx,ecx
  0.00 : 695c2f: and    edx,0x1f
  0.57 : 695c35: cmp    edx,0x1b                        ; forwarded? -> eco_follow_forward
  0.97 : 695c3e: and    ecx,0x1f
  0.61 : 695c41: cmp    ecx,0x7                         ; Custom?
  0.16 : 695ca0: cmp    ecx,0x6                         ; Tag_Cons
  0.08 : 695ca6: cmp    ecx,0x17                        ; Tag_ConsChunk
  2.07 : 695ca9: sete   cl
  0.32 : 695cac: or     cl,al                           ; "is a cons-like node" -> tag 1
  ...   (the same 20-instruction sequence again for prev at 695cba..695d54)
```

Head and tail reads. The heads always go through a call; the tails go to the chunk path:

```
  0.85 : 695d5a: mov    rdi,r12
  0.54 : 695d5d: call   eco_cons_head_char              ; ca == cb operand, ALWAYS a call
  0.04 : 695d65: mov    ecx,DWORD PTR [r12]             ; re-read header of bs for the tail
  3.26 : 695d7a: and    ecx,0x1f
  0.20 : 695d7d: cmp    ecx,0x6                         ; plain cons?
  0.00 : 695d84: jne    695e77                          ;   no (chunk view) -> slow tail
  0.00 : 695d8a: mov    r12,QWORD PTR [rax+0x10]        ;   yes: inline tail load
  0.04 : 695d92: mov    rdi,r15
  0.00 : 695d95: call   eco_cons_head_i64               ; up, ALWAYS a call
  4.14 : 695da8: cmp    edx,0x1b
  0.04 : 695db4: cmp    ecx,0x6
  0.00 : 695dc8: jne    695eba                          ; chunk view -> slow tail
...
  3.58 : 695e87: mov    QWORD PTR [rbp-0x50],r15        ; spills around the call
  0.04 : 695e8b: mov    rdi,r12
  0.00 : 695e8e: call   eco_list_tail_hybrid            ; restB: ALLOCATES a 32 B ConsChunk view
  3.66 : 695e96: mov    r15,QWORD PTR [rbp-0x48]
...
  0.04 : 695ecd: call   eco_list_tail_hybrid            ; restPrev: ALLOCATES a 32 B ConsChunk view
  4.76 : 695eee: mov    rbx,QWORD PTR [rbp-0x48]
```

The arithmetic, then the inline cons `cell :: acc`:

```
  0.53 : 695dd7: cmp    DWORD PTR [rbp-0x54],ecx        ; ca == cb
  0.12 : 695dda: setne  al                              ; cost
  1.83 : 695ddd: lea    rcx,[r13+0x1]                   ; up+1
  4.82 : 695de1: inc    r14                             ; left+1
  0.04 : 695dea: cmovl  rdx,rcx                         ; min
  2.03 : 695dee: mov    r14,QWORD PTR [rbp-0x60]        ; diagonal (spilled)
  0.00 : 695df2: add    r14,rax                         ; diagonal+cost
  0.97 : 695df8: cmovl  r14,rdx                         ; min
  2.28 : 695dfc: mov    rcx,QWORD PTR fs:[rdi]          ; inline bump for Cons (24 B)
  3.39 : 695e00: mov    rax,QWORD PTR [rcx]
  1.10 : 695e03: lea    rdx,[rax+0x18]
  0.20 : 695e07: cmp    rdx,QWORD PTR [rcx+0x8]
  0.56 : 695e11: mov    QWORD PTR [rcx],rdx
  1.79 : 695e1b: mov    QWORD PTR [rax],rcx             ; Cons header, head unboxed
  3.38 : 695e1e: mov    QWORD PTR [rax+0x8],r14         ; head = cell (unboxed Int)
  3.30 : 695e22: mov    QWORD PTR [rax+0x10],rbx        ; tail = acc
  0.49 : 695e2a: jmp    695c00
```

My reading:

* There are **no closure calls** in the loop, and no boxing: Int and Char are unboxed in the cons
  head, `min` is `cmov`, and Char equality is one `cmp`. This part is as good as C2's.
* **There are two inline bump allocations per cell.** One is the Cons, which the program needs. The
  other is the Tuple2 `(bs, prev)`, which is dead: its fields are never loaded. It survives because the
  MLIR keeps `eco.construct.tuple2` (its only uses are `eco.project.tuple2`, which got forwarded) and
  LLVM cannot delete stores into the GC heap through the TLS bump pointer.
* **There are four out-of-line calls per cell**: `eco_cons_head_char`, `eco_cons_head_i64` and twice
  `eco_list_tail_hybrid`. Each tail call allocates a view in the common case (see 2.3). The head
  readers are calls because `ListHeadOpLowering` (`runtime/src/codegen/Passes/EcoToLLVMHeap.cpp`,
  around line 510) always lowers a primitive `eco.project.list_head` to `eco_cons_head_{i64,f64,char}`.
  Only boxed heads get the inline cons/chunk marker. `eco_cons_head_i64` itself (RuntimeExports.cpp:4899
  → `primitiveListHead` → `resolveFast` + `listFirstElem`) is about 25 instructions with a tag dispatch
  and push/pop.
* There are about 4 tag tests per list per cell: once for the `case`, and again inside each helper.
  Each test includes the forwarding check (`cmp …,0x1b`) and the embedded-constant check
  (`test r12b,4`). Values live across the calls are spilled to `[rbp-…]`.
* Root maintenance: no shadow-stack pushes appear in the loop, because statepoint stack maps are used.
  There are only spills.

#### 2.3 Why the tail of a chunk view allocates

`runtime/src/allocator/HeapHelpers.hpp:668`:

```cpp
inline HPointer listTailOf(HPointer list) {
    ...
    if (hdr->tag == Tag_ConsChunk) {
        ...
        if (run <= 1) return cv->next;
        return consChunkView(cv->backing, cv->offset + 1, cv->len - 1,
                             cv->next, static_cast<u8>(hdr->unboxed & 0x3));   // new 32 B view
```

`consChunkView` → `eco_alloc_with_roots(Tag_ConsChunk, 32, roots, 2, 0x3)`
(RuntimeExports.cpp:253) runs `getCurrentThreadHeap` → `allocateFast` (`NurserySpace::allocate`, not
inlined, 6.9 %) → `initHeaderForTag`, which takes the fast path only for UTF-8 leaves, so it calls
`initHeaderForTagSlow` (7 %). Then `Allocator::wrap` (5.6 %) turns the pointer back into an HPointer.
That is **about 5 calls and ~120 instructions per element per list**, to walk a list one element
forward. The view is garbage by the next iteration.

Where the chunks come from:

* `prev`: every row is `List.reverse acc`. `List_reverse_$_39` is `eco.list.reverse <kind = 1>`.
  `EcoSpanTemplate.cpp:1678` lowers that template to "segments counted ahead, each backing filled back
  to front, each chunk pointing at the one before". It **always** builds a chunk chain, whatever the
  length or the consumer. So every cell of every row except the first walks a chunk view.
* `b`: the edited strings come from `before ++ letter :: after` (`__eco_list_append_k3`), and the
  random strings come from `String.toList c ++ acc`. Both build chunk segments (with
  `eco_g_list_chunks`). In the annotation both slow-tail sites are hot (3.6 % each at 695e87 and
  695ec2).
* The JVM profile sets `list.chunks: true` too, but the JVM runtime has no chunk representation:
  `ListOps.reverse` is `r = c.withTail(r)` over plain `ConsJ` cells, and `listAppend` copies cells.

#### 2.4 Allocation volume and GC (the runtime's exit statistics, `$L/nat1.out`)

Over 14 runs (3 warmup and 11 timed):

```
Objects allocated: 149,712,681   (out-of-line allocations only; inline bumps are not counted)
Minor GC cycles: 151   Bytes reclaimed: 9177.95 MB   Objects promoted: 1078 (0.0 %)
Minor GC total: 57.78 ms (avg 383 µs)   Major GC: 0
Nursery alloc in mutator: 17.81 µs   True mutator: 2.27 s (97.5 % of 2.32 s wall)
eden 64 MB (max nursery 128 MB), parallel minor (8 workers)
```

Per run that is **656 MB allocated (108 B/cell)**, 10.7 M out-of-line objects (1.76 per cell, which
are the chunk views plus the reverse backings), 10.8 minor collections, and **4.1 ms of GC (2.5 %)**.
Bytes per cell check: Tuple2 24 + Cons 24 + `prev` view 32 + `b` view 32 × ~0.75 + backing 8 ≈ 112.
The allocation-census run (`ECO_ALLOC_CENSUS=1`, one run) gave the same 10,694,259 objects and
326.5 MB of out-of-line allocation.

So the native cost is not minor GC. It is the **mutator-side allocation slow path** (views via
`eco_alloc_with_roots`), ~32 % of cycles, plus the `listTailOf` logic, ~13 %.

### 3. JVM side

#### 3.1 Compilation (PrintCompilation + PrintInlining, warmup 20 runs 15; `$L/jvm/pcpi.log`)

* `eco.program.P15::_tail_go_87643$cap` (468 bytes): OSR C2 at 193 ms, then normal C2 (id 858).
  Inlined: `Tuple2OO::<init>`, `Rt::getTag` ×2, `ConsJ::<init>` (with `Cons::<init>` and
  `Object::<init>`), and `List_reverse_$_39`. `ListOps::reverse` is not inlined ("low call site
  frequency": once per row).
* `eco.runtime.ListOps::reverse`: C2 (id 856). The virtual `c.withTail(r)` is devirtualised and
  inlined to `ConsJ::withTail` → `ConsJ::<init>` (profile: monomorphic ConsJ).
* `Bench_lambda_4487$cap` (step) is inlined into `List_foldl_$_5508`. `_tail_go_87643$cap` is *not*
  inlined into the step ("hot method too big"), so the step → go call is an ordinary static call once
  per row.

The bytecode (javap) of the loop reads tails with `checkcast eco/runtime/Cons; getfield
Cons.tail` and heads with `checkcast ConsC; getfield head:I` / `checkcast ConsJ; getfield head:J`.
**There are no chunk views and no helper calls.**

#### 3.2 Profile (`tools/jvm-perf.sh $L/jvm/perf levenshtein=70 6`, long run, PrintAssembly in the same process)

```
48.00%  eco.program.P15._tail_go_87643$cap
29.87%  eco.runtime.ListOps.reverse
 5.52%  eco.program.P9.Levenshtein_edit_$_5512     (pair generation)
 4.03%  [kernel]
 1.69%  G1HeapRegionClaimer::claim_region  (+ ~1.5 % other G1 symbols)
```

#### 3.3 The C2 loop (`$L/jvm/go.asm.txt`, sample % from the same process)

The loop occupies `+0x3d … +0x1f9`: **92 instructions, 30 with a memory operand, 0 calls**.

```
        +0x01c6  mov  r8d, dword ptr [rbx + 4]      ; narrow klass of bs (compact headers)
  4.39% +0x01ca  shr  r8d, 10
  2.04% +0x01ce  cmp  r8d, 16916                    ; GenericCustom?   (Rt.getTag inlined:
        +0x01e8  mov  r11, qword ptr [r11 + 56]     ;  klass->super     a chain of klass compares)
  4.53% +0x01ec  movabs r9, …{metadata('eco/runtime/Custom')}
        +0x01f9  jne  -450                          ; -> +0x3d
  1.47% +0x003d  cmp  r8d, 17109                    ; NullCons?
        +0x004a  movabs r9, …{oop Empty}            ; == Empty?
        +0x005d  cmp  r8d, 1668                     ; Boolean?
        +0x006a  movabs r9, …{metadata('eco/runtime/Cons')}
        +0x0074  cmp  r11, r9                       ; instanceof Cons -> tag 1
        ...      (the same for prev, +0x80..+0xc8)
        +0x00ce  cmp  ecx, 16914                    ; checkcast ConsJ (exact klass)
        +0x00da  mov  rcx, qword ptr [r11 + 16]     ; up = ConsJ.head        (inline)
        +0x00de  cmp  r8d, 16947                    ; checkcast ConsC
        +0x00eb  mov  r8d, dword ptr [r11 + 8]      ; restPrev = Cons.tail  (inline getfield)
        +0x00ef  mov  ebx, dword ptr [r10 + 8]      ; restB    = Cons.tail
        +0x00f3  mov  r11d, dword ptr [r10 + 12]    ; cb = ConsC.head
  1.34% +0x00fb  xor  edi, edi
        +0x0103  cmp  edx, r11d                     ; ca == cb
        +0x0106  cmovne rdi, r10                    ; cost
        +0x010a  add  rdi, qword ptr [rsp + 8]      ; diagonal + cost
        +0x010f  mov  r9, qword ptr [r15 + 432]     ; TLAB top
        +0x011a  inc  r10                           ; left+1
        +0x0120  add  r11, 24                       ; +24 B (ConsJ)
        +0x0124  lea  rdx, [rcx + 1]                ; up+1
        +0x012b  cmovl rdx, r10                     ; min
        +0x0132  cmovl rdi, rdx                     ; min
        +0x0136  cmp  r11, qword ptr [r15 + 448]    ; TLAB end
        +0x013d  jae  …                             ; -> runtime new (rare)
        +0x0143  mov  qword ptr [r15 + 432], r11    ; bump
  1.31% +0x014a  movabs r10, 74388558688813057      ; compact header word (mark + klass ConsJ)
        +0x0154  mov  qword ptr [r9], r10
        +0x0157  prefetchw byte ptr [r9 + 216]      ; allocation prefetch
  0.86% +0x015f  mov  dword ptr [r9 + 12], r12d     ; zero the gap
        +0x016a  vpxord zmm0, zmm0, zmm0
        +0x0170  vmovq qword ptr [r11], xmm0        ; pre-zero the head
        +0x0181  mov  dword ptr [r9 + 8], r11d      ; tail = acc (narrow oop)
        +0x0185  mov  qword ptr [r9 + 16], rdi      ; head = cell
  1.59% +0x01a5  test dword ptr [rdx], eax          ; safepoint poll (loop back-edge)
```

What the JVM does here:

* **The `(bs, prev)` tuple is scalar-replaced.** `Tuple2OO::<init>` is inlined and no allocation of
  it remains: only one TLAB bump per iteration. Escape analysis removes exactly the allocation that
  native keeps.
* **The cons cell is a TLAB bump inline**: ~14 instructions, with a compact 8-byte header written as
  one immediate, `prefetchw` 216 bytes ahead, and no GC write barrier (a store into a just-allocated
  young object needs none in G1).
* **Head and tail are `getfield` after an exact-klass `checkcast`**: one compare plus one load each.
  Tag dispatch (`Rt.getTag`) is a chain of klass compares. It is not cheaper than eco's tag test, but
  it involves no calls.
* There are no closure calls (as on native), no boxing, no bounds checks, and no unrolling or
  vectorisation (the zmm use is just zeroing), and no intrinsics.

`ListOps.reverse` (`$L/jvm/rev.asm.txt`) is a ~35-instruction loop per element: it checks for a
ConsJ, bumps the TLAB, writes the header, copies head and tail, polls for a safepoint, and tests
`instanceof Cons` through `klass->super`.

Per cell: **~92 (go) + ~35 (reverse) ≈ 127 instructions, 2 inline TLAB allocations (both ConsJ,
24 B), 0 calls.** Native has **~267 instructions per cell, 2 inline bumps plus ~1.75 out-of-line view
allocations, and 4 calls.**

#### 3.4 GC on the JVM (`-Xlog:gc`, `$L/jvm/base1.gc.log`)

```
GC(6)  Pause Young (Normal) (G1 Evacuation Pause) 13M->1M(72M)   1.343ms
GC(20) Pause Young (Normal) (G1 Evacuation Pause) 1165M->1M(1944M) 2.278ms
GC(24) Pause Young (Normal) (G1 Evacuation Pause) 1165M->1M(1944M) 1.452ms
```

There are 25 pauses for the whole process (35 runs), 62 ms in total, so about 1.8 ms per run (4 %).
The live set stays at 1-2 MB. Epsilon GC shows 10,220 MB allocated over 35 runs = **292 MB/run = 48
B/cell**: exactly the two ConsJ per cell (the loop's `cell :: acc` and the reverse's copy). The tuple
contributes nothing.

**Why 1.8-2.4 GiB RSS:** a G1 young pause costs ~1.5-2.5 ms even when almost nothing survives
(18 parallel GC threads, region claiming, code roots). With `-Xmn16m` that turns into 730 pauses and
1.23 s. G1's young sizing grows eden until GC time fits its target, here to about 1.16 GB of eden.
Each new eden region is touched once, so RSS follows eden size. The memory is not needed: `-Xmx512m`
is *faster* (39 ms, 394 MiB).

### 4. Attribution by experiment

#### 4.1 Native: same MLIR, only the list representation changed

`eco-boot-native` (the frozen copy, default flags) re-lowered my edited copies of
`bench.native.txt.mlir`. A control re-lowering of the unedited text MLIR (`bench-ctl`) reproduced 163
ms exactly. The edits:

* `revcons.mlir`: the body of `List_reverse_$_39` (`eco.list.reverse`) is replaced by a recursive
  `lev_rev_go` that builds plain `eco.construct.list` cons cells. The result is identical (`ok: true`).
* `allcons.mlir`: the same, plus `Levenshtein_distance_$_5496` first copies `a` and `b` through
  two recursive char reversals, so `b` is plain cons too.
* (Removing the `eco.list_chunks` module attribute altogether crashes at startup in
  `List_reverse_$_43` / `Path_unsnoc`: the reverse template still builds chunks, but the readers then
  assume plain cons. So chunks cannot simply be switched off.)

| native variant | median/fastest ms | out-of-line objs/run | bytes/run (reclaimed) | minors/run | GC ms/run |
|---|---|---|---|---|---|
| `bench` (as built) | 163/162 (×3) | 10.69 M | 656 MB | 10.8 | 4.1 |
| control re-lower | 163/162 (×2) | 10.69 M | 656 MB | 10.8 | 4.2 |
| `prev` plain cons (revcons) | **112/111** (×2) | 4.63 M | 564 MB | 9.3 | 3.5 |
| `prev` + `b` plain cons (allcons) | **68/67** (×2) | 0.04 M | 425 MB | 7.0 | 2.7 |

Instruction samples per cell: 267 → 184 → 120.

Profile of allcons (`$L/ac.data`): go loop 35 %, `lev_rev_go` (my non-tail-recursive reverse) 25 %,
`eco_cons_head_i64` 12.8 %, `eco_cons_head_char` 7.4 %, `__eco_list_append_k3` 5.9 %, GC under 2 %.
Inside the loop, the dead Tuple2 bump at the top takes about 20 % of the loop's samples, and the Cons
bump limit compare (`cmp rdx,[rcx+0x8]`) takes 14 %.

#### 4.2 JVM ablations (one fresh process each, warmup 20 runs 15; `$L/jvm/abl.sh`)

| flags | median/fastest ms | RSS MiB | young pauses | note |
|---|---|---|---|---|
| default G1 (×3) | 45/44, 44/43, 45/44 | 1821 | 25 | |
| report's settings (`-Xmx7350m`, 10/3/4 threads) | 44/43 | 2679 | 22 | the larger max heap gives a larger eden and more RSS |
| `-XX:-DoEscapeAnalysis` | 52/51 | 1821 | 28 | the tuple is now allocated |
| `-XX:-EliminateAllocations` | 54/49 | 1821 | 28 | same |
| `-XX:-Inline` | 112/110 | 1812 | 28 | getTag, `<init>`s, withTail become calls |
| `-XX:TieredStopAtLevel=1` (C1) | 156/154 | 643 | 48 | about native speed |
| `-XX:-UseTLAB` | 323/321 | 647 | 40 | every `new` goes to the shared-eden slow path |
| `-XX:+UseParallelGC` | 43/43 | 747 | 37 | |
| `-XX:+UseSerialGC` | 68/57 | **63** | 4675 | heap stays 7 MB: 441 ms of pauses in total |
| `-Xmn16m` (G1) | 81/68 | 352 | 730 | 1.7 ms per G1 pause → 1.23 s in total |
| `-Xmn64m` (G1) | 45/42 | 838 | 164 | |
| `-Xmx512m` (G1) | **39/38** | 394 | 61 | faster than the default |
| Epsilon, `-Xmx12g` | 148/144 | 10275 | 0 | no reuse: every allocation touches fresh pages |

What these say:

* Escape analysis (the tuple) is worth 7-10 ms of the JVM's 44 (~15-20 %).
* Inlining is worth 2.5x, but what it inlines is small accessors and constructors. On native these
  correspond to code that is already inline (tag test, bump), except the head readers and
  `listTailOf`.
* The TLAB inline bump is essential (7x without it). Native already has an equivalent for Cons and
  Tuple2, but not for the views made inside `listTailOf`, which take the out-of-line
  `eco_alloc_with_roots` path. In effect native runs its per-element view allocation in "-UseTLAB"
  style.
* GC policy matters only at the extremes: a tiny young generation costs 13-37 ms per run on the JVM.
  With a sensible young generation the JVM's GC is under 2 ms per run, about the same as native's 2.7-4
  ms per run.

#### 4.3 Decomposition of the 163 → 44 ms gap (119 ms)

| cause | ms | share | evidence |
|---|---|---|---|
| chunk-view allocation on `prev` tails (reverse template output) | ~51 | 43 % | 163 → 112 with plain-cons reverse |
| chunk-view allocation on `b` tails (`++` output) | ~44 | 37 % | 112 → 68 with plain-cons `b` |
| dead `(bs, prev)` Tuple2 bump per cell (24 B/cell, ~10 instr) | ~7-9 | ~7 % | ~20 % of allcons loop samples; JVM `-EliminateAllocations` +7-10 ms |
| 2 out-of-line head readers per cell (`eco_cons_head_i64/char`, ~45 instr + spills) | ~10-14 | ~10 % | 20 % of allcons cycles |
| remaining (native GC 2.7 vs JVM ~1.8 ms/run, tag re-tests, reverse quality) | ~2-5 | small | GC stats, -Xlog:gc |

Summary: **~80 % of the gap comes from the native chunked-list representation**: every list step
allocates a view out of line. That is not a JVM technique. **~10 % is non-inlined primitive head
readers**, and **~7 % is the tuple the JVM scalar-replaces**. The JIT-only techniques (escape
analysis, profile-guided devirtualisation of `withTail`) are a small part. TLAB bump allocation
matters only in that native's equivalent inline bump is not used on the view path.

### 5. Classification of causes

| cause | bucket |
|---|---|
| `List.reverse` (span template) and `++` always produce chunk chains; walking them with ordinary pattern matching allocates one `ConsChunk` view per element (`listTailOf` → `consChunkView`). The JVM runtime uses plain cons cells everywhere | **(b)** representation/algorithm difference (portable: on the JVM there is no such representation), and **(d)** the codegen of `eco.project.list_tail` in chunk mode |
| The view allocation goes out of line through ~5 calls (`eco_alloc_with_roots`, `NurserySpace::allocate`, `initHeaderForTagSlow`, `Allocator::wrap`) instead of an inline bump | **(c)** allocation path cost, **(d)** non-inlined runtime helpers |
| Primitive list heads are always read with `eco_cons_head_{i64,char}` calls, even for a plain cons | **(d)** non-inlined tiny runtime helper |
| `case (a, b) of` tuple constructed and stored every iteration although only projected; the JVM's EA removes it | **(a)** escape analysis / scalar replacement. An AOT MLIR fold would do the same (construct only used by projections) |
| Repeated tag tests including forwarding/constant checks, spills around helper calls | **(d)** |
| GC: native 2.5 % (4.1 ms/run), JVM ~4 % (1.8 ms/run). Not a material difference | (c), minor |
| JVM peak RSS 1.8-2.4 GiB: G1 adaptive eden sizing (fixed ~2 ms pause cost, GC-time goal), not allocation volume (the JVM allocates 292 vs native 656 MB/run) | (e) configuration/ergonomics; irrelevant to speed (`-Xmx512m` is faster) |
| Report's JVM 39 ms vs 44 ms here | (e) machine difference (RECIPE §6) |

### 6. What eco native would need, ranked by payoff for this workload

1. **Stop allocating on list traversal of chunk chains** (worth ~95 ms of 119). Options, from
   cheapest:
   a. Make `eco.list.reverse` (and the `++` builders) produce **plain cons cells** when the result is
      short or will be consumed by pattern matching. Or produce cons cells whenever the element is
      primitive: a cons cell is 24 B against 8 B/elem backing + views, but the views are re-made per
      step anyway. This is a cheap AOT change. Evidence: the revcons variant, 163 → 112.
   b. Make the chunk view's tail cheap: a **cursor representation in the loop**, so that
      `scf.while` loops whose list-typed iteration arguments are only `list_head`/`list_tail`-ed
      carry `(view, idx)` in SSA and allocate nothing. The `expandListCursorMarker` / span-cursor
      machinery already does this for kernel loops (`RootedListCursor`); extending it to
      user-written recursive loops (`_tail_*` loops) is an AOT compiler change.
   c. At minimum, inline the allocation in `consChunkView` (a TLS bump like the Cons bump at
      695dfc) and give `Tag_ConsChunk` an inline `initHeaderForTag` path. That would turn ~120
      instructions and 5 calls per step into ~25. The `listTailOf` fast path could also be emitted
      inline by `__eco_list_tail_inline` expansion.
2. **Inline the primitive head read** (`ListHeadOpLowering`): emit `tag==Cons ? load [p+8] :
   call eco_cons_head_*` as the boxed-head marker already does. That would save ~45 instructions and
   2 calls per cell, about 10-14 ms. Cheap AOT change.
3. **Fold `eco.construct.tuple2` whose only uses are `eco.project.tuple2`** (and the `case (x, y) of`
   scrutinee in tail loops) in MLIR before lowering. That removes a 24 B bump per cell, about 7-9 ms
   and 30 % less nursery traffic. Cheap AOT change; it does not need a JIT. This is the one place where
   the JVM's escape analysis matters, and a local rewrite covers it.
4. (Minor) Avoid re-testing the tag inside the helpers after the `case` has established "is a list
   node", and keep `diagonal` in a register. A few percent.

None of these needs profile feedback. The JVM-only techniques at work here (EA of the tuple,
devirtualised `withTail`, compact headers + `prefetchw`) are either reproducible AOT (1-3) or
irrelevant to this gap.

### 7. Confidence and open points

* **Verified by experiment:** native timings; GC share (exit statistics); chunk-view cost (two
  re-lowered variants: 163 → 112 → 68 ms, objects 10.69 M → 4.63 M → 0.04 M per run, and a control
  re-lowering reproducing 163); JVM per-cell allocation (Epsilon: 48 B/cell = 2 ConsJ); tuple
  scalar-replaced (absent from the asm; ±EA ablation +7-10 ms); JVM RSS caused by G1 eden sizing
  (`-Xmx512m`, ParallelGC, Serial, `-Xmn` runs).
* **Inferred:** the split of the last 24 ms (68 vs 44) between the head-reader calls and the dead
  tuple comes from sample shares, not from a separate re-lowering. My plain-cons reverse
  (`lev_rev_go`, non-tail recursive) is slower than the JVM's loop (25 % of allcons cycles), so 68 ms
  is not the best a cons-producing native reverse would do.
* **PMU caveat:** `perf stat -e instructions:u` on the multi-threaded native process reported
  ~2.4x more instructions than sampled `perf record -e instructions:u -c …`. The sampled count
  matched a calibration loop exactly (12.0 G), so I quote the sampled figures. JVM per-cell
  instruction counts are static counts from the C2 listing.
* The `b` list's chunk share (~75 % of cells) is inferred from the object counts, not measured
  directly.

Files: `$L/nperf.*` (native flat profile + annotation), `$L/nperfg.*` (DWARF call graph),
`$L/pi1.*.data` (instruction samples), `$L/{revcons,allcons}.mlir` + `bench-{revcons,allcons,ctl}`
(variants), `$L/jvm/` (ablation outputs, gc logs, `pcpi.log`, `perf.*`, `go.asm.txt`,
`rev.asm.txt`), `$L/py/cells.py`.

---

## Appendix: fasta


W = /tmp/claude-1000/s/242787809827/scratchpad/jvmfast, F = $W/work/fasta. All timed or profiled
runs were under `flock $W/heavy.lock`.

### TL;DR

**The string-building hypothesis is wrong.** Strings cost about the same on both backends:
under 10 % of samples natively, about 10 % on the JVM. The whole gap comes from one Elm
function, `Fasta.pick`, which walks a 4- or 15-entry `List (Char, Float)` once per output
character.

- **Native.** That list is a *chunked list*: one `ConsChunk` view over a `ListBacking`, built by
  the inline `List.reverse` template. `EcoListCursor` rejects `pick`'s loop because the tail is
  used twice (the `[ (c, _) ]` lookahead tests it for `[]`, and the recursion passes it on). So
  every `list_tail` goes through `eco_list_tail_hybrid` → `alloc::listTailOf`, which allocates a
  new 32-byte view. That is two allocations per list node visited: **16.36 M views per run
  (499 MiB, 98.9 % of all runtime allocations)**. Each costs about 230 instructions and about
  37 cycles (9 ns), on an out-of-line path: `eco_alloc_with_roots` → `NurserySpace::allocate` →
  `initHeaderForTagSlow` → `Allocator::wrap`.
- **JVM.** Lists are plain `Cons` (the JVM lowering drops `eco.list_chunks`), so the tail is one
  field load.

With the table built as plain cons cells, eco native runs in **93 ms against the JVM's 91-95 ms:
the gap is gone.** No JIT technique is needed to explain it.

| configuration (fresh process each; median / fastest ms) | native | JVM |
|---|---:|---:|
| original `fasta=350000` (native 3/11, JVM 20/15) | 248-251 / 247-250 | 96-137 / 94-96 (bimodal, see §3.4) |
| JVM with `-XX:+AlwaysPreTouch` (removes the bimodality) | | 94-95 / 93-94 |
| variant `fasta-pick1`: `pick` takes the tail once (chunks still on) | 176 / 175 | 93 / 92 |
| variant `fasta-cons`: table built with `::` (but see below: still chunked) | 254 / 253 | |
| `fasta-cons` / `fasta-both` with chunks disabled at run time (plain-cons table) | **94 / 93**, **93 / 92** | 91 / 90 |

### 1. The workload

`Bench.elm:183`: `Workload "fasta" ... Fasta.bench 350000 350000`. Source:
/work/examples/benchmarks/src/Fasta.elm.

- `output n` (Fasta.elm:150) builds three blocks:
  - `repeatFasta alu (2n)` (Fasta.elm:55): `String.slice` lines, cheap.
  - `randomFasta (cumulative iub) (3n)` and `randomFasta (cumulative homoSapiens) (5n)`
    (Fasta.elm:126). Per line of 60, `randomLine` (Fasta.elm:112) runs once per character:
    `nextRandom` (`modBy 139968 (seed*3877+29573)`), `toFloat s / 139968`, `pick r table`, and
    `::` onto an accumulator. At the end of the line: `String.fromList (List.reverse acc)`.
- `pick` (Fasta.elm:97-109) is a linear scan of the cumulative table:

  ```elm
  pick r table = case table of
      [ ( c, _ ) ] -> c
      ( c, p ) :: rest -> if p > r then c else pick r rest
      [] -> ' '
  ```

- `cumulative` (Fasta.elm:71) is `List.foldl ... |> Tuple.first |> List.reverse`, so its result
  comes out of `eco.list.reverse`.
- Then `String.join "\n"` over about 58 k lines, `++ "\n"`, `String.length`, and
  `Output.checksum` (Output.elm:11): `String.foldl` with a `modBy 1000000007` per character.

Per run that is 2.8 M random characters plus 0.7 M repeated ones, 3.56 M characters of output.
Expected nodes visited per random character: 4.15 for iub, 2.50 for homoSapiens, so about
8.7 M `pick` node visits per run.

Per output character: native 72 ns. JVM 27 ns (pretouched) to 37 ns (the bimodal median).
Native with a plain-cons table: 26 ns.

### 2. Native side

#### 2.1 Profile (perf, `tools/native-perf.sh F/nperf fasta=350000`, and `F/ndw` with DWARF call graphs)

Flat self-time:
```
17.53%  Fasta_pick_$_6066          13.47%  Elm::alloc::listTailOf     10.10%  eco_alloc_with_roots
 8.96%  Fasta_randomLine_$_6064$sret  6.63%  Elm::NurserySpace::allocate  6.52%  Elm::initHeaderForTagSlow
 5.65%  Output_checksum_$_4409      5.54%  eco_list_head_hybrid        4.94%  Elm::Allocator::wrap
 3.68%  List_reverse_$_2471         2.98%  Elm::initHeaderForTag       2.73%  Elm::Kernel::String::fromList
 1.89%  eco_list_tail_hybrid        0.45%  StringOps::buildBalancedRope 0.28%  StringOps::join
```

Inclusive time (DWARF): `Fasta_pick` 69.4 %, `listTailOf` 40.1 % (of which `consChunkView`,
inlined, 33.7 %), `eco_alloc_with_roots` 24.5 %. Every `listTailOf` /
`eco_alloc_with_roots` / `initHeaderForTagSlow` / `NurserySpace::allocate` sample has the call
chain `... randomLine → Fasta_pick_$_6066 → listTailOf → consChunkView`.

Out of about 250 ms, about 175 ms is inside `pick`, and about 100 ms of that is spent making
chunk views. Strings (fromList, join, rope, leaves) are about 5 %, `checksum` about 6 %,
`List.reverse` of the line about 4 %.

#### 2.2 Allocation census (`ECO_ALLOC_CENSUS=1 ./bench --warmup 0 --runs 1 fasta=350000`, F/census.out)

```
Mutator Allocations by Object Kind:
  ConsChunk         : 16359134 (98.9%, 499 MiB total, 32.0 B avg)
  StringRope        :   116673 (0.7%)    StringUtf8Leaf : 59123 (0.4%)    ListBacking : 15
```

The 2.8 M `Cons` cells of the accumulator are allocated inline, so the census does not count
them. 16.36 M views ≈ 2 × the node visits: **two views per visited node.** Default run, 14
iterations: 231 M objects, 7.1 GB.

#### 2.3 Why: the MLIR (bench.native.txt.mlir:92152)

```
%4  = eco.project.list_tail %arg3            // for the [ (c,_) ] test
%5  = eco.get_tag %4  ; cmpi eq 65533 (Nil)
...  (else branch)
%8  = eco.project.list_head %arg3 ; %10 = eco.project.tuple2 %8[1] : f64
%11 = eco.project.list_tail %arg3            // the recursion argument, again
```

- The table is a `ConsChunk` (tag 0x17). In gdb at the first `pick` call:
  `0x17 | backing | offset 0, len 15`.
- It comes from `List_reverse_$_6069`. That is the inline `eco.list.reverse` template, which
  allocates a `ListBacking` + view in compiled code (bench.ll:1559956: `eco_alloc_inline_slow`
  + memset).
- On a chunk, `eco.project.list_tail` lowers to `eco_list_tail_hybrid(list)` →
  `alloc::listTailOf` (runtime/src/allocator/HeapHelpers.hpp:668). For a run longer than 1,
  that returns `consChunkView(backing, offset+1, len-1, next)`, a new 32-byte heap object
  (HeapHelpers.hpp:644).
- `EcoListCursor` (runtime/src/codegen/Passes/EcoListCursor.cpp) exists precisely to turn such
  walks into allocation-free (node, idx) cursors. Its step-tree rule (`walkStep`, line 250)
  accepts a `__eco_list_tail_inline` leaf only if `call.getResult().hasOneUse()`. In `pick` the
  tail is also tag-tested (the lookahead), so the loop is rejected. Run on the mini build with
  `ECO_LIST_CURSOR_DEBUG=1`: `whiles=274 rewritten=8 ... badUse=3 treeFail=642`.
- The two projections `%4` and `%11` of the same `%arg3` are not CSE'd, so a non-final node
  allocates two views.

#### 2.4 The asm of the hot loop (perf annotate -M intel, `Fasta_pick_$_6066`, F/nperf.annotate.txt)

The step that does one tail projection:
```
  2.49 : b2f4a1: mov    ecx,DWORD PTR [rdi]          ; header of node (again)
  8.18 : b2f4a3: mov    esi,ecx
         b2f4a5: and    esi,0x1f
  1.61 : b2f4a8: mov    rax,rdi
         b2f4ab: cmp    esi,0x1b                    ; forwarded? -> eco_follow_forward
         b2f4ae: je     b2f51f
  3.30 : b2f4b0: and    ecx,0x1f
         b2f4b3: cmp    ecx,0x6                     ; Cons? else hybrid head call
         b2f4b6: jne    b2f546
 ...
  0.23 : b2f546: mov    QWORD PTR [rbp-0x8],rdi     ; ConsChunk path: spill, call
  1.34 : b2f54e: vmovsd QWORD PTR [rbp-0x10],xmm0
  1.12 : b2f553: call   3f64a0 <eco_list_head_hybrid>   ; head of a chunk: out of line
  7.01 : b2f569: jmp    b2f4c0
  1.38 : b2f4c0: mov    esi,DWORD PTR [rcx]          ; head tuple header
 12.17 : b2f4c2: mov    r8d,esi                     ; (load-use stall on the tuple)
         b2f4cc: cmp    r8d,0x1b                    ; forwarded?
  2.24 : b2f4e5: vmovsd xmm1,QWORD PTR [rcx+0x10]   ; p
  ...                                               ; re-load node header, cmp 0x1b, cmp 0x6
  2.09 : b2f606: vmovsd QWORD PTR [rbp-0x10],xmm0
  2.24 : b2f610: call   3f6560 <eco_list_tail_hybrid>   ; 2nd tail: allocates a view
  3.96 : b2f62a: vucomisd xmm1,xmm0                ; p > r ?
  0.29 : b2f62e: jbe    b2f360                      ; loop
```

The first tail (for the `[x]` test, b2f45b-b2f464) is a second `call eco_list_tail_hybrid` with
the same spills.

What one loop iteration over a chunk node executes:

| | count |
|---|---|
| header loads of the same node | 5-6, each with its own forward check `cmp 0x1b` |
| out-of-line calls | 3 (`eco_list_tail_hybrid` ×2, `eco_list_head_hybrid` ×1) |
| spill/reload pairs of `r` (xmm0) and the node around the calls | 3 |
| instructions in `pick` itself | about 70 |

Each `eco_list_tail_hybrid` then runs `listTailOf` (F/ndw: annotate):
`resolveFast` on the node and on the backing, computing the run, then:
```
   1.23 : 3f6604: add    r14d,0x1                 ; offset+1
   0.48 : 3f6608: add    ebp,0xffffffff           ; len-1
   9.26 : 3f660f: mov    rcx,QWORD PTR [rbx+0x18] ; next
          3f661c: mov    QWORD PTR [rsp],rax      ; roots[] on the stack
  11.12 : 3f6633: mov    edi,0x17                 ; Tag_ConsChunk
          3f663d: call   3e6f00 <eco_alloc_with_roots>
          ... 6 stores into the new view ...
  14.90 : 3f665d: mov    DWORD PTR [rax+0x10],r14d
          3f6677: call   40b550 <Elm::Allocator::wrap(void*)>   ; pointer -> HPointer, out of line
```

`eco_alloc_with_roots` (runtime/src/allocator/RuntimeExports.cpp:253) does the following, all
out of line:
- checks the large-object threshold;
- calls `Allocator::instance().getCurrentThreadHeap()` (a TLS lookup);
- calls `NurserySpace::allocate` (a call, not an inline bump);
- calls `initHeaderForTag` → `initHeaderForTagSlow` (ThreadLocalHeap.cpp:112), which does
  `zeroNewObject`, a tag switch, and the stats record.

Measured cost per view (`perf stat -e instructions:u,cycles:u`, 6 runs minus 1 run):

| variant | instructions/run | cycles/run |
|---|---:|---:|
| `fasta` (16.36 M views) | 5.38 G | 1.024 G |
| `fasta-pick1` (8.18 M views) | 3.49 G | 0.719 G |
| `fasta-both`, plain cons (0 views) | 1.233 G | 0.380 G |

That gives **231 instructions and 37 cycles (~9.3 ns) per view**. Views account for 3.9 G
instructions per run, 76 % of all instructions. Branch misses (2.8-2.9 M/run) and L1 misses
(0.7 M/run) barely change: this is pure path length, not memory stalls.

#### 2.5 The same loop over a plain-cons table (mini build, `FastaBoth_pick_$_242` on mini-nochunks)

There are no calls on the path. Every step still re-loads the node header 5 times, each time
with the `cmp 0x1b` forward check and the `cmp 6` / `cmp 0x17` Cons-or-Chunk dispatch. That is
about 63 instructions per node, 0 calls, 0 allocations, about 8 loads.

perf of this variant (F/mini/nb.perf.data):

| symbol | samples |
|---|---:|
| `pick` | 30.7 % |
| `randomLine` | 21.8 % |
| `Output_checksum` | 14.9 % |
| `List_reverse` | 9.4 % |
| `String::fromList` | 6.8 % |
| all GC | < 2 % |

`randomLine`'s per-character body (objdump, `Fasta_randomLine_$_6064$sret`):
- `modBy` is done as `imul` by a magic constant, `sar`, `imul`, `sub` and `cmovns`;
- then `vcvtsi2sd` and `vdivsd` (a real divide, as on the JVM);
- `call pick`, with 3 spills and 3 reloads around it;
- an inline bump allocation of the 24-byte `Cons` (`mov rdx, fs:[r13]`, `lea r9,[r8+0x18]`,
  `cmp`, `ja slow`, 3 stores).

That is about 35 instructions per character outside `pick`.

#### 2.6 GC (default run, 14 iterations; F/n1.out)

- 138 minors, 78.3 ms in total (5.6 ms/run, 2.2 % of wall).
- 2 majors, 0.7 ms.
- "True mutator 97.8 %".
- Survival is 0.5 %; nursery eden 64 MB.

So GC pauses are not the problem. The cost of the 500 MB/run of views is on the allocation path
itself (§2.4), and GC adds only about 5 ms/run on top.

### 3. JVM side

#### 3.1 What C2 compiles (`-XX:+PrintCompilation`, F/pc1.out)

- `Fasta_pick_$_6066`: C2 at 181 ms. It is then inlined everywhere it matters.
- `Fasta_randomLine_$_6064`: OSR @36, then C2, one uncommon-trap recompile at 320 ms.
- `_tail_go_77431$cap` (randomFasta's `go`): OSR and normal C2.
- `Output_checksum_$_4409`: OSR and normal C2.
- `List_reverse_$_2471` → `ListOps.reverse`; `String.fromList`, `EStrBuilder`, `EStrs.*`.

No JIT events at all between 1.94 s and 4.1 s (relevant to §3.4).

#### 3.2 Profile (`tools/jvm-perf.sh F/jperf fasta=350000 6 -- -XX:+AlwaysPreTouch ...print...`, F/jperf.top.txt; all threads)

```
55.97%  P10.Fasta_randomLine_$_6064   (pick, List.reverse and the ConsC allocations inlined)
12.60%  G1ParScanThreadState::steal_and_trim_queue   (GC worker threads, not the main thread)
 9.81%  P7.Output_checksum_$_4409
 3.82%  EStrs.concatArray   3.12% ListOps.reverse   2.54% EStrs.merge   (String.join / ++)
 0.88%  jbyte_disjoint_arraycopy_stub   0.67% Arrays.copyOf
```

On the main thread the shares are the same as native-without-views: the per-character loop
dominates, then the checksum, then strings.

#### 3.3 The asm of the hot loop (C2, `Fasta_randomLine_$_6064`, F/jperf.rl.asm.txt, perf % beside)

`pick` is inlined into `randomLine` (scope comments `Fasta_pick_$_6066@226`,
`Fasta_randomLine_$_6064@139`). One node step:
```
  1.93% +0x054a  mov  r8, qword ptr [r15 + 48]        ; safepoint poll (loop back edge)
        +0x054e  test dword ptr [r8], eax             ;   {poll}
        +0x055a  mov  r8d, dword ptr [r10 + 4]        ; klass of node (Rt.getTag inlined)
        +0x055e  shr  r8d, 10
        +0x0562  cmp  r8d, 16916                      ; GenericCustom?
        +0x0575..0x058d  super-check vs Custom        ; (abstract base: supertype display load)
        +0x0593  cmp  r8d, 17109                      ; NullCons?
  1.56% +0x05aa  cmp  r10, r11                        ; == Empty.INSTANCE?
        +0x05b3  cmp  r8d, 17445                      ; ConsO (checkcast)
        +0x05ba  jne  <uncommon trap>
        +0x05c0  mov  r11d, dword ptr [r10 + 8]       ; tail (narrow oop) — a field load
        +0x05c4  mov  ecx, dword ptr [r12+8*r11+4]    ; klass of tail: getTag(tail) == Nil? same chain
        ... GenericCustom / Custom / NullCons / Empty compares on the tail ...
        +0x05fe  mov  r9d, dword ptr [r10 + 12]       ; head (Tuple2CD)
        +0x061b  mov  r8d, dword ptr [r12+8*r9+4]     ; klass of head
        +0x0624  cmp  r8d, 17524                      ; Tuple2CD checkcast
        +0x0635  vmovsd xmm1, qword ptr [r8 + 8]      ; p
        +0x063b  vucomisd xmm1, xmm0                  ; p > r ?
        +0x063f  jbe  -277                            ; next node (tail already in r11)
```

Per node: about 40 instructions, about 7 loads, 0 calls, 0 allocations. The second
`Cons.tail` getfield is the same load (C2 GVN), so the tail is read once. Type checks are
compressed-klass compares, with uncommon traps for the shapes never seen.

Per character, around it (+0x04ba..+0x0529):
- `imul` / `sar` / `sub` for `modBy` (the `Rt.intModBy` → `Math.floorMod` intrinsic path);
- `vcvtsi2sd` and `vdivsd` (the hottest instruction, 6.7 % on the following `dec`);
- after the line, `ListOps.reverse` inlined with inline TLAB bumps
  (`mov r8,[r15+432]; add r10,16; cmp r10,[r15+448]; jae slow; mov [r15+432],r10`), plus a
  `prefetchw`, for the 16-byte `ConsC` (int head plus narrow tail).

No ymm/zmm vector work besides a `vpxord zmm0` used for zeroing a fresh object.

#### 3.4 GC and the bimodal medians (F/jgc*.log, F/seq.out)

Default flags, 5 fresh processes: medians 137, 135, 136, 129 and 96 ms; fastest 94-95 in every
one.

One process running 40 single runs in sequence (`fasta=350000` ×40, `--warmup 0 --runs 1`):
```
208 158 122 107 104 125 124 129 112 98 96 102 98 119 99 97 | 128 134 128 142 148 147 148 148 147 139 | 98 97 99 ...
```

- The slow plateau covers runs 17-26, from about 2.16 s to 3.42 s. That is exactly the window
  after G1 grows the heap from 648 MB to 1944 MB at GC(18): `407M->14M(1944M)`. The next
  collection, GC(19) at 3.42 s, is the first one after eden was filled once (1.2 GB).
- With `-XX:+AlwaysPreTouch` the plateau is gone: `... 100 100 190 103 103 102 101 ...`
  (one 190 = a GC pause), and with `-Xms2g` added it is gone as well.
- So the bad medians are first-touch page faults on freshly committed eden. That is about 1 µs
  of kernel zeroing per 4 KiB, for about 130 MB/run of JVM allocation, which is +40-50 ms/run.
  They are not code and not GC pauses.
- In the 20+15 protocol the timed runs 21-35 overlap the window in most processes, hence the
  125-137 medians.
- G1 young pauses are 4-30 ms each, about 1 per 9 runs at the 1.2 GB eden size.

#### 3.5 JVM ablations (20/15, fresh process each; F/ablate.txt)

| flags | median / fastest ms |
|---|---:|
| default | 122 / 96 |
| `-XX:+AlwaysPreTouch` (baseline below) | 95 / 94 |
| + `-XX:-DoEscapeAnalysis` | 94 / 93 |
| + `-XX:-EliminateAllocations` | 94 / 94 |
| + `-XX:+UseSerialGC` | 99 / 93 |
| + `-XX:+UseParallelGC` | 95 / 94 |
| `-Xmn64m` + pretouch (native-sized young gen) | 139 / 125 |
| + `-XX:-Inline` | 142 / 140 |
| + `-XX:TieredStopAtLevel=1` (C1 only) | 237 / 235 |
| + `-XX:-UseTLAB` | 254 / 249 |
| report thread counts + `-Xmx7350m` | 126 / 94 |

- Escape analysis and scalar replacement contribute nothing here. Nothing in the hot loop is
  scalar-replaceable: the per-character Cons escapes into the line.
- The JVM *does* depend on inlining (+48 ms without it), C2 (C1 is 2.5x slower) and inline
  TLAB allocation (+160 ms without it).
- **But native already has the equivalent of all three for the plain-cons code.** AOT
  inlining, LLVM -O2, and inline bump allocation of the `Cons` (§2.5) are why native reaches
  93 ms once the views are gone.
- The `-XX:-UseTLAB` figure (254 ms) is, incidentally, what an out-of-line allocation per
  object costs. It is the JVM analogue of what native pays for the views.

### 4. Attribution by experiment

Mini project: F/mini (a copy of the benchmark sources, `Bench.elm` cut to four workloads). It
was built with the frozen tools exactly as in RECIPE §1 (`eco-js.sh make`, then
`eco-boot-native`, and `eco-js.sh make --output=.jar`). It has three variants of Fasta.elm:

- `fasta-pick1`: `pick` matches `(c,p) :: rest` once and tests `rest` for `[]`. Semantics are
  unchanged; the checksum check passes.
- `fasta-cons`: `cumulative` is a hand-written `::` recursion.
- `fasta-both`: both changes.

`mini-nochunks` and `F/bench-nochunks` are byte-patched copies of the binaries:
`eco_enable_list_chunks` → `ret`, so `eco_g_list_chunks` stays false.

Surprise: `fasta-cons` is *still* chunked (254 ms, 16.36 M views). Its `::` recursion is
compiled into a scratch builder (`eco_scratch_mark` / `eco_scratch_push_boxed` /
`eco_scratch_finish_fwd`), whose finish makes a chunk when `eco_g_list_chunks` is set. The
other way round, the original `fasta` on `bench-nochunks` is unchanged (250 ms). The inline
`List.reverse` template builds a chunk *regardless* of `eco_g_list_chunks`.

| step | native ms | views/run | JVM ms |
|---|---:|---:|---:|
| original | 249 | 16.36 M | 94 (pretouch) |
| take the tail once in `pick` | 176 (−73) | 8.18 M | 93 |
| plain-cons table (chunks off at run time) | 93 (−83) | 0 | 91 |

**Decomposition of the 249 → 94 ms gap (2.65x):**
- **~100 % (≈155 ms)** is chunk-view allocation inside `pick`, about 9.3 ns × 16.4 M views:
  - half (73 ms) from the duplicated tail projection;
  - half (83 ms) from walking a chunk at all, because the cursor pass rejects the loop.
- **≈0** is left between "native, plain cons" (93) and the JVM (91-95).
- GC proper is about 5 ms/run of the 155: native minors at 0.57 ms × ~10 per run.

The JVM's own medians (96-137) carry a separate **+30-45 ms artefact** from first-touch page
faults after G1 heap expansion (§3.4).

### 5. Classification

1. **(b) data representation.** Natively, `List.reverse` (inline template) and the scratch
   list builders produce a `ConsChunk` + `ListBacking` even for a 4- or 15-element table.
   Elementwise access to that form, through `eco_list_tail_hybrid` / `listTailOf`, allocates a
   view per step. The JVM profile uses plain `Cons` (EcoToJvmModule.cpp:27 drops
   `eco.list_chunks`; EcoToJvmList.cpp header), where the tail is one getfield. This is not the
   JVM's doing.
2. **(d) codegen limitation.** `EcoListCursor` rejects the walk because the tail result has
   two uses (a lookahead tag test plus the step), the `hasOneUse` check in `walkStep`. The two
   identical `eco.project.list_tail %arg3` ops are not CSE'd, so the allocation happens twice.
   The lookahead pattern `[ x ] -> ...; x :: rest -> ...` is idiomatic Elm.
3. **(c) allocation path.** The view allocation is entirely out of line:
   `eco_alloc_with_roots` → TLS heap lookup → `NurserySpace::allocate` →
   `initHeaderForTagSlow` (generic switch plus `zeroNewObject`) → `Allocator::wrap`. That is
   about 230 instructions per 32-byte object, against about 10 for compiled code's inline bump
   and the JVM's TLAB bump. It multiplies the cost of cause 2.
4. **(d) minor.** In the plain-cons loop native still re-loads the node header 5-6 times, each
   with a forwarding check (`cmp 0x1b`) and a Cons/Chunk dispatch: about 63 instructions per
   node against the JVM's about 40. Wall time is still equal, because the loop is bound by load
   latency (pointer chasing) and `vdivsd`, not instruction count.
5. **(e) measurement.** The JVM's bimodal medians are G1 eden first-touch page faults after heap
   growth; `-XX:+AlwaysPreTouch` fixes them. The JVM's 1.2-1.9 GB heap against native's 64 MB
   eden also makes JVM RSS 1.8 GB.
6. **(a) JIT techniques.** None explains the gap. C2 inlining, TLAB bump and checkcast
   speculation are needed for the JVM's 94 ms, but eco's AOT output already gets the same
   94 ms once the views are gone. EA and scalar replacement do nothing here (ablation: 94).

The report's hypothesis ("String building is in-place growth of byte arrays on the JVM;
natively more copying through the String builders") is **refuted**. Native string work is
about 10 ms/run, and `String.fromList` is a two-pass, exact-size UTF-8 fill
(elm-kernel/src/core/String.cpp:50).

### 6. What eco native would need (ranked by payoff for this workload)

1. **Let `EcoListCursor` accept a lookahead on the stepped tail.** That is: a tail result with
   additional uses that are only tag tests / element reads (`__eco_list_cur_tag_inline` on
   (node, idx+1) normalized). Alternatively, CSE duplicate `eco.project.list_tail` of one value
   before the pass and allow `get_tag` on the leaf.
   - Payoff: 249 → ~93 ms (measured, via the plain-cons proxy).
   - Cheap, AOT; it generalises to every `[x]` / `x :: y :: _` pattern over chunked lists.
2. **CSE identical `eco.project.list_tail` / `list_head` in one region** (MLIR CSE does not
   apply, because the op is GC-point-ish when it can allocate).
   - Payoff: 249 → 176 ms (measured with the source-level equivalent).
   - Trivial AOT.
3. **Don't chunk short lists, and make the inline `List.reverse` template honour
   `eco_g_list_chunks`.**
   - Chunks pay off for long bulk lists. A 4- or 15-element table gains nothing and is walked
     millions of times; a threshold of 4 (`n >= 4`, HeapHelpers.hpp:1139, ListOps.cpp:39) is
     very low.
   - Payoff: 249 → 93 ms for this program (measured with chunks off).
   - Cheap; it needs a measurement on the list-heavy benchmarks.
4. **Make the view allocation in `listTailOf` cheap:** an inline nursery bump for
   `consChunkView` (the same HEAP_034 path compiled code uses), a ConsChunk fast case in
   `initHeaderForTag`, and an inline `Allocator::wrap`.
   - Estimate: 37 → ~8 cycles per view, so 249 → ~125 ms even if 1-3 are not done.
   - Cheap AOT (link-time / header inlining).
5. **Fewer redundant header loads and forward checks per list step:** resolve forwarding once
   per node, not once per projection. Small (about 20 instructions per node) and not
   wall-visible here.

None of these needs profile feedback or a JIT.

### 7. Confidence and open points

**Verified by experiment:**
- view counts (census);
- the call chain (DWARF perf);
- cost per view (perf stat differences);
- that removing the views closes the gap completely (mini variants and the byte-patched
  binary; native 93-94 against JVM 91-95);
- the JVM ablation table;
- the JVM bimodality cause (pretouch removes the plateau; the plateau timing matches the heap
  expansion in the GC log).

**Read from source / inferred:**
- the exact cursor-pass rejection reason (`hasOneUse`; the debug counters are aggregate, not
  per function);
- that the inline reverse template ignores `eco_g_list_chunks` (inferred from the patched
  binary still producing views, and from `eco_alloc_inline_slow` + memset in
  `List_reverse_$_6069`);
- the page-fault cost per MB (not measured with perf).

**Open:**
- whether the native `List.reverse` template's unconditional chunking is intended;
- whether a JVM run with `-Xmn64m` (139 ms) suggests the JVM's speed partly rides on its huge
  eden. Native uses a 64 MB eden and spends only 5.6 ms/run in minors, so this does not affect
  the comparison.

Artifacts:
- F/nperf.* and F/ndw.* (native perf), F/census.out, F/n1.out (GC stats);
- F/mini/ (variant project; build/mini, build/mini-nochunks, build/mini.jar,
  build/cursor-debug.txt, nb.perf.data);
- F/jperf.* (JVM perf + asm), F/pc*.out (PrintCompilation / PrintInlining), F/seq*.out,
  F/jgc*.log, F/ablate.txt.

---

## Appendix: list-fold


Scratch: `W=/tmp/claude-1000/s/242787809827/scratchpad/jvmfast/work/list-fold`. Every timed run was under `flock $W/../heavy.lock`.

**Short answer.** The fold loop is **not** faster on the JVM. The gap comes from three things on the native side:

1. **GC policy (bucket c), about 3.5x of the 6.5x.** Eco's young generation is 64-96 MiB. The 105 MB list does not fit in it, so 2 minor collections run inside every timed run, copy the live list, and promote half of it into an old generation that is never collected. G1's eden here is 0.6-2 GiB, so a run usually sees no collection at all.
2. **The size-dependent list builder (buckets b, d), about 1.6x.** A lowering pass, EcoListTemplate, turns `rangeHelp`'s inline-bump cons loop into "push each element to a C++ scratch vector, then build at the end". When the list does not fit a chunk chain (more than 1/4 of eden), the end step builds cons cells one at a time with out-of-line `eco_alloc_with_roots` calls. Per element that is about 3-4 out-of-line calls, against 0 on the JVM.
3. **Residual (c/e), about 1.15x:** kernel page clearing, and cell layout after copying.

Fix (1) and (2) and native runs in **28 ms against the JVM's 24 ms**, with the same generated code. The report's hypothesis ("C2 scalar-replaces the fold's boxes") is **wrong**: there are no boxes on either side, and `-XX:-DoEscapeAnalysis` changes nothing.

### 1. The workload

`/work/examples/benchmarks/src/ListFold.elm:20-25`, registered at `Bench.elm:172` (native size 4,400,000):

```elm
bench n =
    (List.range 1 n
        |> List.foldl (\x a -> modBy 1000000007 (a + x)) 0
    )
        == modBy 1000000007 (triangle n)
```

`List.range` goes through `rangeHelp lo hi list = if lo <= hi then rangeHelp lo (hi-1) (cons hi list) else list` (elm/core `List.elm:89`), so it allocates 4.4 M cons cells from the back. `foldl` is turned into a loop with the lambda inlined (MLIR `_tail_mono_inline_3483_29891`). Per element it does: tag check, head load, tail load, `add`, and `modBy` by a constant (magic multiply). The self-check (`triangle`) is O(1), so it costs nothing.

Same MLIR on both sides. `List_rangeHelp_$_340` is an `scf.while` with `eco.construct.list %hi, %acc <head_unboxed, head_kind=1>`, and the fold is identical. **Ints are unboxed on both sides:**

| | cell | size |
|---|---|---|
| native | `Cons` = 8 B header + 8 B unboxed i64 head + 8 B tail | 24 B |
| JVM | `eco.runtime.shape.ConsJ extends Cons` (`public final long head`, `Object tail`): 12 B header (compressed klass) + 4 B compressed oop + 8 B long | 24 B |

So each run allocates 105.6 MB on both sides.

**Times on this machine**

Command: `bench --json --warmup 3 --runs 11`; JVM per-run times come from `$W/jper.sh`, which runs `--warmup 0 --runs 1` with the workload repeated 35-40 times in one process. Each cell is median / fastest in ms.

| size | native (default heap) | JVM default (last 15 of 35 runs, AlwaysPreTouch) |
|---|---|---|
| 1.1 M | 12 / 10 | 6 / 6 |
| 2.0 M | 20 / 18 | |
| 2.2 M | **47 / 45** | 12 / 11 |
| 3.0 M | 30 / 29 | |
| 3.3 M | **73 / 71** | |
| 4.4 M | **157-170 / 149-158** | 24 / 23 |
| 8.8 M | **397 / 365** | 50 / 46 |

The JVM scales linearly, about 5.5 ns per element. Native jumps in steps: non-monotone, 3.0 M is faster than 2.2 M. Section 2.3 explains why.

### 2. Native side

#### 2.1 Where the time goes (4.4 M, default heap)

Commands: `tools/native-perf.sh $W/np1 list-fold=4400000` (`perf record -F 4999`). Main Elm thread only (tid filter, 14,274 samples ≈ wall), grouped by `$W/cat.py`:

| category | % of main-thread wall | ≈ ms per run of 157 |
|---|---|---|
| minor GC done by the mutator thread (`NurserySpace::spineRunR` 12.8 %, `copyClaimedR` 6.5 %, list-scratch root scanner `listScratchRegistered()::$_22` 1.9 %, `getObjectSizeFromHeader`, `labAllocate`, `grantTenure`) | **39.7 %** | ~62 |
| range build: `eco_scratch_finish` 6.3, `Allocator::wrap` 4.6, `eco_scratch_push_scalar` 3.7, `eco_alloc_with_roots` 2.8, `NurserySpace::allocate` 2.5, `vector<u8>::emplace_back` 1.95, `initHeaderForTagSlow` 1.6, `List_rangeHelp_$_340` 1.2, `initHeaderForTag` 0.85 | **38.7 %** | ~61 |
| fold (`ListFold_bench_$_2086`, the fold is inlined into it) | **13.1 %** | ~21 |
| kernel / unresolved (page clearing, libc) | 8.3 % | ~13 |

Eight other threads also burn CPU: `eco-mark-1..7` (parallel minor workers, about 2.7k samples each), `eco-tenure-0` (3.9k) and `eco-cmark-*`.

The runtime's own exit statistics (stdout after the JSON, `$W/n1.out`) agree:

```
Objects allocated: 61600912   Bytes allocated: 1409.94 MB      (14 runs x 4.4 M x 24 B)
Minor GC cycles: 29   Objects survived: 55946048 (90.8%)   Objects promoted: 29940351 (48.6%)
Minor GC Timing: Total time: 1.03 s  Average 35.61 ms  Max 68.76 ms
Major GC cycles: 0  Concurrent marks: 0  Mark-sweeps completed: 0  Garbage-frac triggers: 1
Old-gen in-use peak: 723.50 MB (3.5% of cap)   cap 20480.00 MB
Retention: Cons 29940141 (100.0% of promo, 685 MiB, 24.0 B avg)
nursery RSS estimate 487.4 MB (eden 96.0 + survivor high-water 247.4 + shadow 144.0)
True mutator (wall - sum): 1.51 s (59.3% of 2.54 s wall)
```

That is 1.03 s / 14 runs ≈ **72 ms of minor-GC pause per 157 ms run**, about 2 minors per run. 4.0 M cells are copied per run, 2.1 M of them are promoted, and the tenure thread then copies them again.

Notes on the evidence:

- The `ECO_GC_EVENT_LOG` file has only `job:populate` rows. Per-minor rows need `ECO_GC_PHASE_TIMERS=ON`, which is OFF in this build (`build/CMakeCache.txt`), so `ECO_GC_PHASE_PROFILE` prints nothing either.
- **sudo strips environment variables.** Any perf run with `ECO_HEAP_CONFIG` must use `sudo -n env ECO_HEAP_CONFIG=... perf record`. My first attempt silently used the default heap.

#### 2.2 What the 1.4 GiB peak RSS is

- **~724 MB of old generation holding dead lists.** Because of `promotion_age = 1` on the region nursery, a cell that lives through 2 minors is tenured. A list being built spans 2 minors, so about half of every run's list (685 MiB over 14 runs, all `Cons`) is tenured, and it dies right after the fold. **No major GC ever runs.** The occupancy trigger compares against *committed* old-gen bytes, which grow with each promotion. The global-pressure trigger compares against a 20 GiB cap. The one garbage-fraction trigger started a concurrent mark that never completed. So old-gen RSS grows by about 50 MB per run without bound: the 8.8 M run peaks at 2.39 GB old gen and 3.0 GB RSS.
- **~487 MB of region nursery**: eden 96 + survivor high-water 247 + shadow map 144.
- **~40 MB of scratch stack**: `std::vector<uint64_t>` bits plus `std::vector<u8>` kinds, 4.4 M entries, kept at capacity.

The previous run's list is *not* live during the next run. `ListFold_bench` keeps only the cursor in a register, and the fold loop does not allocate. It is retained only because it was promoted.

#### 2.3 How a `List Int` is represented natively, and the size steps

With `list.chunks` on (native default), the **EcoListTemplate** pass (`runtime/src/codegen/Passes/EcoListTemplate.cpp`, Phase 1) rewrites `rangeHelp`'s cons accumulator into this:

```
5f93d4: call eco_scratch_mark
5f9400: lea  r12,[rdi-0x1]          ; loop, per element:
5f9404: mov  esi,0x1                ;   kind = Int
5f9409: call eco_scratch_push_scalar
5f940e: mov  rdi,r12
5f9411: cmp  r15,r12
5f9414: jle  5f9400
5f9421: call eco_scratch_finish     ; build the list at the end
```

`eco_scratch_finish` (`runtime/src/allocator/RuntimeExports.cpp:5440`) does one of two things:

- If `alloc::chunkChainFits(n)` holds, i.e. `n*8 + overhead <= nursery capacity / 4` (`HeapHelpers.hpp:907`), it builds a **chunk chain**: `ListBacking` arrays of 8-byte slots just under the 8 KiB large-object threshold, plus `ConsChunk` views. These are "builders", which a minor neither ages nor promotes.
- Otherwise it builds **4.4 M separate cons cells**, each through `alloc::cons`, which calls `eco_alloc_with_roots` with a 2-slot root array, then `Allocator::wrap` (all out of line).

Eden capacity is 64 MiB at start and 96 MiB after the one growth (max 384 blocks of 512 KiB). So:

| n | list shape | why |
|---|---|---|
| ≤ ~2.0 M | chunked | fits a quarter of 64 MiB |
| 2.2 M | cons cells | the default nursery had not grown in that process: 13 minors, 0 promoted |
| 3.0 M | mostly chunked | after growth to 96 MiB eden |
| 3.3-4.4 M+ | cons cells | does not fit; above ~4 M the live list (105 MB) also exceeds eden, so cells survive 2 minors and are promoted |

Size sweep (`$W/sz-*.out`), shown as median ms / objects allocated / minors / promoted:

```
1.1M  12   31,096       1   0
2.0M  20   55,764       3   115
2.2M  47   30,800,912  13   142
3.0M  30   3,077,326    6   131
3.3M  73   46,200,912  14   146
4.4M 157   61,600,912  29   29,940,351
8.8M 397  123,200,912  59   92,623,235
```

These are the "steps" the README mentions. They are representation switches (chunk chain vs cons) plus a promotion cliff, not a single "GC step inside the timed run".

#### 2.4 Hot loops, native x86 (`objdump -M intel` of `suite/build/bench`)

**Per-element range cost.** `eco_scratch_push_scalar` costs per element:

- prologue of 6 pushes
- TLS load `fs:0`, then the `registered` flag check
- `vector<u64>::push_back` inline: `mov [rbx],r14; add rbx,8; mov [r13+8],rbx`
- then **a second out-of-line call** `std::vector<unsigned char>::emplace_back` (7 pushes of its own) for the kind byte
- 6 pops

Then `eco_scratch_finish` loops over the entries. In the cons case that is `alloc::cons` → `eco_alloc_with_roots` → `NurserySpace::allocate` → `initHeaderForTag(Slow)` → `Allocator::wrap`. In the chunk case it is an out-of-line `ListChainWriter::put` per element (5 pushes and 5 pops for one store `mov [r15+rax*8+0x10],r14`).

Total: about **100+ instructions, 3 out-of-line calls (chunk) or about 6 (cons), and about 30 stack push/pop per element**. On top of that, every minor runs the list-scratch root scanner over all pending scratch entries (`_M_invoke` 1.9 %).

**What eco emits without the template.** I hid the prepend from the pass by moving `eco.construct.list` into a one-op function `@LF_mycons` (`$W/consloop.mlir`, lowered with the frozen `eco-boot-native` to `$W/bench-consloop`; LLVM inlines it back). `List_rangeHelp_$_340` becomes an inline bump loop:

```
abb600: mov  r9,QWORD PTR fs:[rcx]        ; thread heap
abb604: mov  rax,QWORD PTR [r9]           ; bump ptr
abb607: lea  r10,[rax+0x18]
abb60b: cmp  r10,QWORD PTR [r9+0x8]       ; limit
abb60f: ja   abb630                       ; -> eco_ensure_nursery_slow (cold)
abb611: lea  r10,[rax+0x18]
abb615: mov  QWORD PTR [r9],r10           ; publish bump
abb618: mov  QWORD PTR [rax],r8           ; header 0x1800000406
abb61b: mov  QWORD PTR [rax+0x8],rsi      ; head (unboxed i64)
abb61f: dec  rsi
abb622: mov  QWORD PTR [rax+0x10],rdx     ; tail
abb626: mov  rdx,rax
abb629: cmp  rdi,rsi
abb62c: jle  abb600
```

That is **15 instructions, 4 stores, 3 loads, 0 calls, no write barrier, no safepoint poll** per element: tighter than C2's loop (§3.2).

Removing `eco.list_chunks` from `@main` instead (`$W/nochunks.mlir`) gives the same loop, but that program segfaults in `List_reverse_$_43` at startup. Other code assumes chunks, so I did not pursue it.

**Fold (`ListFold_bench_$_2086`, cons-cell path):**

```
819740: mov  rsi,QWORD PTR [rax+0x8]      ; head
819744: mov  ecx,0x10
819749: mov  rcx,QWORD PTR [rax+rcx*1]    ; tail
81974d: xor  r10d,r10d
819750: add  rsi,r9                       ; a + x
819753: mov  rax,rsi
819756: imul r8                           ; magic 0x89705f3112a28fe5
819759: add  rdx,rsi
81975c: mov  rax,rdx
81975f: shr  rax,0x3f
819763: sar  rdx,0x1d
819767: add  rdx,rax
81976a: imul rax,rdx,0x3b9aca07
819771: sub  rsi,rax                      ; remainder
819774: lea  r9,[rsi+0x3b9aca07]
81977b: test rsi,rsi
81977e: cmovns r9,rsi                     ; floor-mod fixup
819782: test cl,0x4                       ; Nil constant?
819785: jne  819851
81978b: mov  edx,DWORD PTR [rcx]          ; header
81978d: mov  esi,edx
81978f: and  esi,0x1f
819792: mov  rax,rcx
819795: cmp  esi,0x1b                     ; Forward? -> eco_follow_forward (cold)
819798: je   8197e3
81979a: and  edx,0x1f
81979d: cmp  edx,0x6                      ; Tag_Cons -> loop
8197a0: je   819740
8197a2: ...                               ; ConsChunk path: offset/backing/len loads, idx++
```

That is **28 instructions, 3 loads (head, tail, header), 0 stores, 0 calls** per element. The chunk path is about 36 instructions with 7 loads per element: it re-reads the view header, backing pointer, backing header (forward check), offset and len every element instead of hoisting them.

`perf annotate` puts the samples on the `modBy` dependency chain:

- cons case (`np1`): `sub rsi,rax` 15.6 %, `add rdx,rsi` 15.3 %, plus 13.7 % on the instruction after the head load (cache misses on cells scattered by parallel copying)
- chunk case (`np2`): `sub rsi,rax` 33.6 %

The loop is latency-bound on `add → imul(3) → add/shr/sar → imul(3) → sub → cmov`, about 10-12 cycles per element.

#### 2.5 Native knobs (`ECO_HEAP_CONFIG` = JSON file with `nursery_block_count` = `nursery_max_block_count` = N blocks of 512 KiB)

Command: `$W/nrun.sh`, 3 warmups and 11 runs. Each cell is median / fastest ms, then extra stats.

| variant | 4.4 M | notes |
|---|---|---|
| default (384 max, 96 MiB eden) | 157 / 149 | cons cells, 29 minors, 30 M promoted, RSS 1.39 GB |
| N=512 | 103 / 100 | cons, 13 minors, 142 promoted |
| N=1024 | **45 / 42** | chunk chain, 1 minor, RSS 464 MB |
| N=2048 | 49 / 47 | chunk chain, 0 minors |
| cons-loop variant, default heap | 123 / 112 | inline bump; GC still 0.98 s / 29 minors |
| cons-loop, N=1024 | **28 / 27** | 6 minors in the whole process |
| cons-loop, N=2048 | **28 / 28** (8.8 M: 55 / 54) | 3 minors; RSS 994 MB |

Perf of cons-loop with N=2048 (`$W/np3`):

| symbol | share |
|---|---|
| fold `ListFold_bench` | 32.9 % |
| kernel `0xffffffffb149cbdb` (page clearing) | 16.7 % |
| `rangeHelp` | 14.9 % |
| minor GC (`spineRunR` + `copyClaimedR`) | 17.5 % |

So the fold costs about 10 ms per run on fresh, sequential cells. The cons-loop variant at small sizes is also faster than the default: 1.1 M takes 7 ms against 12, and 2.2 M takes 19 against 47.

### 3. JVM side

#### 3.1 The bimodality is first-touch page faults, not code

Per-run series, default flags (`$W/jper-per.out`, 40 runs in one process):

```
197 175 118 41 124 25 29 44 45 48 23 23 22 149 23 22 23 176 60 60 61 60 59 60 60 59 59 59 59 190 26 25 25 ...
```

The GC log (`$W/jgc-per.log`) brackets the 60 ms plateau: `GC(20) ... 658M->282M(2086M)` at 1.458 s expands the heap from 810 MB to 2086 MB, and the plateau lasts until `GC(21) 1470M->308M` at 2.320 s.

During the plateau the program allocates into **freshly committed eden that has never been touched**, so each run pays about 35 ms of kernel page clearing for 105 MB (THP is `always`). After GC(21) the regions are recycled, and runs go back to 25 ms.

Proof that this is page faults:

- `-XX:+AlwaysPreTouch` removes the plateau: the last 15 runs are 24 / 23 in two processes.
- The report's flags (`-Xmx7350m -XX:ParallelGCThreads=10 -XX:ConcGCThreads=3 -XX:CICompilerCount=4`) make the plateau *longer*: a bigger expansion means more fresh pages. The last 15 have median 60, min 27.

Whether the 15 timed runs after 20 warmups land in a plateau decides between "60" and "25". This explains the 26-61 ms spread across processes. CICompilerCount and the 3.9 vs 7.35 GiB heap matter only through where the expansions fall.

#### 3.2 Where C2 time goes, steady state

Command: `tools/jvm-perf.sh $W/jp1 list-fold=4400000 6` with print flags.

- **Main thread (`eco-main`, 17,025 samples):** fold `_tail_mono_inline_3462_25935` 59.6 %, `List_rangeHelp_$_340` 33.9 %, kernel 5.4 %. At about 24.5 ms per run that is **fold ≈ 15 ms, range ≈ 8 ms, kernel ≈ 1.3 ms**.
- **GC:** in the long run, G1 eden is about 2.1 GB, and a young GC comes every ~0.67 s (about 20 runs). Each takes 21-56 ms (`2327M->211M`), and it does copy the in-flight list. Amortised, that is 1-3 ms per run.
- **Early in a process** the young GCs take 100-125 ms, each landing inside one run (the 149/176/190 ms outliers).

**Range loop (C2, `List_rangeHelp_$_340`, PrintAssembly, Intel syntax, perf %):**

```
+0x0030 mov  qword ptr [r15+432], r10        ; TLAB top = top+24
+0x0037 movabs r10, 74388558688813057
+0x0041 mov  qword ptr [rax], r10            ; mark word
+0x0044 mov  r10, rax                  1.91%
+0x0047 add  r10, 16
+0x004b mov  dword ptr [rax+12], r12d        ; zero gap
+0x004f prefetchw byte ptr [rax+216]         ; allocation prefetch
+0x0056 vpxord zmm0, zmm0, zmm0        5.65%
+0x005c vmovq qword ptr [r10], xmm0          ; zero head
+0x0061 mov  r10, qword ptr [rsp]            ; old acc (spilled)
+0x0065 shr  r10, 3                          ; compress oop
+0x0069 mov  dword ptr [rax+8], r10d         ; tail
+0x006d mov  r10, qword ptr [rsp+8]    2.59%
+0x0072 mov  qword ptr [rax+16], r10         ; head = hi
...
+0x0082 mov  r8, qword ptr [r15+48]          ; safepoint poll
+0x0086 test dword ptr [r8], eax
+0x0092 mov  qword ptr [rsp], rax            ; spill acc
+0x0096 cmp  rsi, qword ptr [rsp+8]          ; lo <= hi
+0x009d mov  rax, qword ptr [r15+432]  4.57% ; TLAB top
+0x00a7 add  r10, 24
+0x00b0 dec  r9
+0x00b3 cmp  r10, qword ptr [r15+448]        ; TLAB end
+0x00ba jb   -144                            ; slow path: call new_instance_blob
```

This is about 30 instructions per element, with about 9 stores (TLAB top, mark, klass-gap, zeroed head, tail, head, 2-3 spills) and about 6 loads. There are **0 calls, no card-mark barrier** (an initializing store into a new object needs none) and 1 safepoint poll. The allocation is not scalar-replaced, because the list escapes. It is **TLAB bump allocation inlined at the site**, the same technique as eco's inline bump, which the template pass throws away here.

**Fold loop (C2, `_tail_mono_inline_3462_25935`):**

```
+0x0050 mov  rdi, qword ptr [r15+48]         ; safepoint poll
+0x0054 test dword ptr [rdi], eax
+0x0065 mov  r10d, dword ptr [rdx+4]         ; narrow klass (implicit null check)
+0x0069 shr  r10d, 10              10.23%    ; <- cache miss on the cell
+0x006d cmp  r10d, 16916                     ; GenericCustom?   (Rt.getTag inlined)
+0x0080 add  r11, r10 / shl r11,10
+0x0087 mov  r11, qword ptr [r11+56]         ; Custom instanceof: super display load
+0x008b cmp  r11, r8
+0x0094 cmp  r10d, 17109                     ; NullCons?
+0x00a1 cmp  rdx, rcx                        ; Empty?
+0x00aa cmp  r10d, 16914                     ; ConsJ? else uncommon trap
+0x00b7 add  rsi, qword ptr [rbx+16]         ; a + head
+0x00bb movabs rax, -8543223828751151131
+0x00c5 imul rsi                    3.67%
+0x00c8 add  rdx, rsi               8.68%
+0x00d5 sar  rdx, 29
+0x00dc sar  r11, 63 / sub rdx, r11
+0x00e3 imul r11, rdx, 1000000007
+0x00ea sub  rsi, r11               8.17%
+0x00ed test r10, r10 / jge -182             ; floorMod sign fixup speculated away
+0x0040 mov  r11d, dword ptr [rbx+8]         ; tail (compressed) ; shl 3
```

This is about 35 instructions per element, with **5 loads** (poll, klass, klass+56, head, tail), 0 stores and 0 calls. `Rt.getTag`'s `instanceof` chain and `Math.floorMod` are inlined. The negative-remainder branch of `floorMod` is an uncommon trap. This is speculative narrowing, but native's `cmovns` costs about the same.

**It is the same magic-multiply `modBy` as native, and more work per element than native's 28-instruction cons path.** C2's fold (≈15 ms) is not faster than native's fold on chunked or fresh cells (≈15 / ≈10 ms). Native's fold is slower only on GC-scattered cons cells (≈21 ms).

No vectorisation applies (it is a pointer chase). Nothing is boxed: `ConsJ.head` is a primitive `long`.

#### 3.3 JVM ablations (4.4 M, `-XX:+AlwaysPreTouch` unless noted, last 15 of 35 runs, median / min ms; `$W/jgc-*.log`)

| flags | ms | reading |
|---|---|---|
| default + AlwaysPreTouch | **24 / 23** | baseline |
| `-XX:-DoEscapeAnalysis` | 23 / 23 | **no effect**: nothing is scalar-replaced |
| `-XX:-Inline` | 50 / 48 | `getTag`, `intModBy`/`floorMod` and the `ConsJ.<init>` chain become calls |
| `-XX:TieredStopAtLevel=1` (C1) | 49 / 48 | weaker code, still inline TLAB |
| `-XX:-UseTLAB` (no AlwaysPreTouch: 128 / 126) | 120 / 120 | every `new` goes through the shared slow path, like eco's out-of-line `eco_alloc_with_roots` |
| `-XX:+UseSerialGC` (no pretouch) | 25 / 23 | GC algorithm does not matter with a big young generation |
| `-XX:+UseParallelGC` (no pretouch) | 24 / 22 | same |
| **`-Xmn64m`** (eco's default eden size) | **152 / 106** | 63 GCs; JVM is now as slow as native |
| `-Xmn96m` (eco's grown eden) | 118 / 54 | |
| `-Xmn192m` | 63 / 25 | |
| `-Xmn1g` | 24 / 23 | 3 GCs in the process |
| `-Xmn64m -XX:+UseSerialGC` | 103 / 90 | |
| `-Xmn64m -XX:+UseParallelGC` | 234 / 231 | 140 GCs |
| size 1.1 M / 2.2 M / 8.8 M | 6 / 12 / 50 | linear |

### 4. Attribution

Native 157 ms → JVM 24 ms, a 6.5x gap.

| step | native ms | factor | evidence |
|---|---|---|---|
| default | 157 | | |
| nursery 1024 blocks (eden 256 MiB): the list fits, becomes a chunk chain, no promotion | 45 | **3.5x: GC policy and size-dependent representation (c)** | §2.5 |
| plus the plain inline-bump cons loop instead of scratch + `ListChainWriter::put` | 28 | **1.6x: out-of-line builder protocol (b/d)** | `bench-consloop`, N=1024 or 2048 |
| JVM | 24 | **1.15x residual** | kernel page clearing 16.7 % in `np3`; G1 pre-faulted / recycled eden; minor GCs every few runs |

Cross-check from the JVM direction: give the JVM eco's 64 MiB young generation (`-Xmn64m`) and it takes 106-152 ms, the native range. Code-generation ablations (`-Inline`, C1) cost the JVM only about 2x, and EA costs nothing.

Inside native's 157 ms: about 72 ms is minor-GC pause (GCStats), about 61 ms is range building with out-of-line allocation, about 21 ms is the fold, and about 13 ms is kernel. On the JVM: about 15 ms fold, 8 ms range, about 1.3 ms kernel, and 1-3 ms of amortised GC.

**The fold loop is not faster on the JVM.** Everything is allocation and GC.

### 5. Classification

| cause | bucket |
|---|---|
| Young generation 64-96 MiB < 105 MB live list: 2 minors per run copying about 4 M cells, `promotion_age = 1` tenures about 2.1 M per run, a second copy by the tenure thread, a list-scratch root scan per minor, ~72 ms per run. G1's adaptive eden (0.6-2.1 GB) absorbs a whole run. Eco's own allocator has the knob (`nursery_max_block_count`); it is capped at 384 blocks by policy. | **(c)** |
| No major GC ever reclaims the promoted dead lists. Triggers are relative to committed bytes or a 20 GiB cap; the one concurrent mark did not finish. Old gen grows about 50 MB per run, which is the 1.4 GiB RSS (2.4 GB old gen at 8.8 M). It is not on the timing path, but it explains the memory. | **(c)** |
| `chunkChainFits` (≤ 1/4 eden) silently switches the representation from chunk chain to cons cells, with a 3x cost cliff. This is the README's "steps". | **(b/c)** |
| EcoListTemplate rewrites an inline-bump cons loop (15 instructions, 0 calls) into `eco_scratch_push_scalar` (out of line, TLS + registration check + a second out-of-line `vector<u8>::emplace_back`) plus a finish that, when chunks do not fit, calls `alloc::cons` → `eco_alloc_with_roots` → `NurserySpace::allocate` → `initHeaderForTagSlow` → `Allocator::wrap` per element. Even when chunks fit, `ListChainWriter::put` is a non-inlined call per element. This is a pessimisation against what eco itself emits without the pass. | **(d)**, and **(b)** since the JVM has no such pass |
| C2 inlines TLAB bump allocation at the site. | **(a)** nominally, but eco has the same thing (`ECO_INLINE_ALLOC`, default on); it is just bypassed here |
| JVM bimodality (25 vs 60 ms between processes) comes from first-touch page faults after heap expansion; `AlwaysPreTouch` fixes it. The report's 22 ms is the "recycled eden" mode. | **(e)** |
| Fold: same `modBy` magic multiply on both sides; C2 adds the inlined `getTag` instanceof chain and a safepoint poll. Native is slightly slower only on GC-scattered cells (locality after parallel copying). | (c) minor; no (a) |
| Report hypothesis "C2 scalar-replaces the fold's boxes": **refuted**. No boxes exist (`ConsJ.head` is a `long`; native heads are unboxed) and `-DoEscapeAnalysis` gives 23 ms. "Natively a GC step inside the timed run, G1's large young gen absorbs it": **confirmed**, but it is only half the story; the builder protocol is the other half. | |

### 6. What eco native would need (ranked by payoff for this workload)

1. **Size the nursery to the allocation rate / live set, G1-style adaptive eden**, or at least raise `nursery_max_block_count` to 1024-2048 (256-512 MiB eden). Measured: 157 → 45 ms with the template still on, and 123 → 28 ms with the inline cons loop. This is a cheap policy change, but there is an RSS and pause-time trade-off; the 384 cap was set for self-compile pause p99.
2. **Do not let EcoListTemplate turn inline-bump cons loops into scratch pushes when the result will be cons cells anyway.** Better: make the scratch path cheap by inlining `eco_scratch_push_scalar` into generated code (one bump into a pre-reserved TLS buffer; put the kind in the finish call, since it is uniform per loop and the pass knows it is 1 here), inlining `ListChainWriter::put` into `eco_scratch_finish`, and building the cons fallback with a bulk nursery reservation instead of `eco_alloc_with_roots` per cell. Measured: 45 → 28 ms (big nursery); 2.2 M 47 → 19 ms and 1.1 M 12 → 7 ms on the default heap. This is a cheap AOT change in lowering and runtime and needs no profile feedback.
3. **Remove the chunk/cons cliff.** When the batch exceeds ¼ eden, allocate the chunk chain's backings in the old generation or the LOS directly (pretenure) instead of falling back to cells. This is a runtime-only change.
4. **Make the old generation reclaim dead promoted lists**: a major trigger on promoted-bytes growth since the last major. This fixes the 1.4 GiB RSS, not the time.
5. Minor: hoist the chunk view's backing / offset / len loads out of the per-element fold path. The fold is already at parity, so the payoff is small.

None of these needs a JIT or profile feedback. The JVM's advantage here is GC sizing (ergonomics) plus not taking a detour through out-of-line C++ for list construction.

### 7. Confidence and open points

**Verified by experiment:**

- the native nursery knob effect (45 / 28 ms)
- the template's cost, via the `bench-consloop` variant built from hand-edited MLIR. It passed the self-check: `ok: true` in all runs, because the harness exits 1 on a failed check.
- the JVM `-Xmn`, TLAB, Inline, C1 and EA ablations
- the page-fault explanation of the JVM bimodality (`AlwaysPreTouch`)
- the GC counts, promotion and old-gen numbers (GCStats)

**Inferred:**

- The per-category ms split comes from perf sample proportions, not from timers (phase timers are compiled out).
- That the native fold's extra 6 ms on cons cells is locality after parallel copying: deduced from the annotated stalls after the head and header loads; not measured with cache counters.
- That kernel `0xffffffffb149cbdb` is huge-page clearing: kernel symbols are hidden, so I inferred it from context.

**Not done:**

- the native build with `list.chunks` fully off (it crashes in `List_reverse` at startup)
- Epsilon GC (skipped: needs a >10 GiB pre-touched heap on a shared 15 GiB box)

---

## Appendix: dc-array-map-boxed


Scratch: `W=/tmp/claude-1000/s/242787809827/scratchpad/jvmfast/work/dc-array-map-boxed`. The run
helpers are `$W/jrun.sh TAG [java opts]` (JVM: warmup 20, runs 15) and `$W/nrun.sh TAG [ENV=..]`
(native: warmup 3, runs 11). Both run one fresh process under `flock heavy.lock` and write
`$W/abl/TAG.{out,time,gc,err}`. Every number below comes from those files unless noted.

### TL;DR

**The JVM is not faster at the work. It is faster because its young generation is 20x larger than
eco's nursery.** On this machine G1's eden settles at about 1.95 GB. eco's eden is 96 MiB (192 MiB
nursery cap). One run allocates about 240 MB natively (about 167 MB on the JVM), and nearly every
record survives to the end of the run. The results:

- **Native.** Every run triggers about 4.5 minor GCs. Together they copy ~95 % of all records once
  into survivor space and ~68 % a second time into the old generation. That is 41 ms/run of minor
  pause, plus page faults from an old generation that grows to 1.9 GB of tenured garbage (the cause
  of the 2.5 GiB peak RSS).
- **JVM.** A young GC happens about once every 11 runs. In the median run, no GC happens at all.

**Give the native nursery 512 MiB** (`ECO_HEAP_CONFIG` with `nursery_block_count` =
`nursery_max_block_count` = 1024) **and native runs in 47 ms median (46 fastest), equal to the JVM.**
It then uses 55 ms CPU/run and 454 MB RSS. The compiled per-element code is equivalent on both sides.
The remaining sub-10 % differences are object size (JVM compact headers: 24-byte records versus 32)
and the JVM's measurement protocol (median of 15 hides the GC-paying runs).

The report's hypothesis ("allocation-bound, cheap on the JVM's TLABs") is **wrong as stated**:
- Allocation itself is an inline bump on both sides. Native's sequence is just as cheap, with no call.
- `-XX:AllocatePrefetchStyle=0` changes nothing (48 vs 47 ms).
- The cost is **copying survivors through a too-small nursery**, not allocating.

The JVM's GC is actually *worse* at this workload:
- At an equal ~96 MiB young size, G1 with 1 thread takes 176 ms/run and with 8 threads 591 ms/run,
  against native's 104 ms.
- Default G1 (18 threads) has 400-900 ms young pauses whenever it has to evacuate the live structure.

### 1. The workload

`/work/examples/benchmarks/src/DirectCallKernels.elm:140-158` (registered at `Bench.elm:291`, native
size 1,400,000):

```elm
benchArrayMapBoxed size =
    let arr     = Array.initialize size (\i -> { x = i, y = 2 * i })
        mapped  = Array.map (\p -> { p | y = p.y + p.x }) arr
        indexed = Array.indexedMap (\i p -> { x = p.x - i, y = p.y }) mapped
        ys = List.foldl (\p acc -> acc + p.y) 0 (Array.toList mapped)
        xs = List.foldl (\p acc -> acc + p.x) 0 (Array.toList indexed)
    in (ys == 3 * triangle size) && (xs == 0)
```

One run builds three 1.4 M-element Arrays of 2-Int records. elm/core `Array` is a 32-way trie: leaves
are `Leaf (JsArray a)` of 32 elements, so there are 43,750 leaves per array. The run then builds two
1.4 M-element `Array.toList` cons lists and folds them. The implementations come from elm/core
`Array.elm` (`$W/../../eco-home/0.2.0/packages/elm/core/1.0.5/src/Array.elm`):
- `initialize` uses `initializeHelp`, which builds a `List (Node a)` of leaves and then
  `builderToArray`.
- `map` maps the tree (`JsArray.map helper`) and each leaf (`JsArray.map func`).
- `indexedMap` runs `JsArray.foldl` over the tree into a builder record
  `{tail, nodeList = Leaf (JsArray.indexedMap f offset leaf) :: nodeList, nodeListSize}`, then
  `builderToArray`.
- `toList` is `foldr (::) []`.

Allocation per run: 4.2 M records, 2.8 M cons cells, 131 k leaf arrays plus `Leaf` wrappers, and a
few small builder lists.

| object | native size | JVM size (JDK 27, `UseCompactObjectHeaders=true` by default, compressed oops) |
|---|---:|---:|
| record `{x:Int,y:Int}` | 32 B (8 header + 8 kind word + 2×8; `Heap.hpp:771`) | 24 B `RecordJ2` (8 + 2 longs) |
| cons | 24 B | 16 B `ConsO` |
| `Leaf`/`SubTree` (1-field Custom) | 24 B | 16 B `CustomO` |
| leaf JsArray, 32 elements | 272 B `ElmArray` | 144 B `Object[32]` |
| **per run** | **≈ 240 MB** | **≈ 167 MB** |

The JVM figure matches the GC log: about 1.95 GB of eden per young GC, every ~11-12 runs.

#### Measured times (this machine, fresh process each)

| config | median / fastest ms | process user+sys CPU | peak RSS |
|---|---|---|---|
| native default (`n_def`, `n_def2`) | 103/98, 107/101 | 6.8 s (1.79 s wall) | 2.59 GB |
| JVM default G1 (`def1`..`def4`) | 48/46, **912**/53, 50/49, 52/48, 46/44 | 44-180 s | 2.7-4.0 GB |
| JVM report flags (`rep`, `rep2`; `-Xmx7350m -XX:ParallelGCThreads=10 -XX:ConcGCThreads=3 -XX:CICompilerCount=4`) | 74/46, 54/46, 56/46 | 70-85 s | 2.8-3.4 GB |
| JVM `-XX:+UseSerialGC` (`serial`, `s_base`) | 46/45, 47/46 | 4.1 s | 1.8 GB |
| JVM `-XX:ParallelGCThreads=1` (`pgc1`) | 48/46 | 4.3 s | 2.9 GB |
| **native nursery 512 MiB** (`n_n512`, `n_n512b`) | **47/46, 48/48** | **0.9 s** | **0.45 GB** |
| native nursery 2 GiB (`n_big`, `n_big2`) | 53/51, 53/50 | 1.1 s | 1.29 GB |

**Steady-state CPU per run.** I computed this as (process CPU at 41 or 45 runs minus at 11 or 15)
divided by 30:

| config | CPU per run | vs. wall per run |
|---|---:|---|
| native default | 368 ms | 3.6x its 103 ms wall |
| native 2 GiB nursery | 68 ms | |
| native 512 MiB nursery | 55 ms | |
| JVM SerialGC | 66 ms | |
| JVM G1, 1 GC thread | 57 ms | |
| JVM default G1 | 35-210 CPU-s per process | unusable as a per-run figure (pathological, §3.4) |

On total CPU, default native is the worst. The JVM's GC CPU is wildly variable. With sensible GC
settings both sides use about 55-65 ms CPU per run.

**Why the JVM is slower here (46-50 ms) than in the report (31 ms).** It is not GC sizing:
- With the report's flags I get median 54-74 and fastest 46. The *fastest* run is always 44-46 ms
  under every GC, so that is the compute floor on this CPU.
- Serial, Parallel, 1-thread G1 and `-Xmn2g` all land at 44-48 fastest.

The remaining 31 → 46 difference is therefore the CPU itself (Xeon 6521P under KVM, shared with
nine other agents; this workload is memory-latency bound, §2.2) and is not explained by flags. The
report-flag runs are also *noisier* (median 54-74), because the bigger heap means fewer but larger
G1 evacuations, each as pathological as in §3.4.

### 2. Native side

#### 2.1 Where the cycles go (default config)

`tools/native-perf.sh $W/nperf dc-array-map-boxed=1400000` (4999 Hz, all threads). By thread
(`perf report --sort comm`):
- main thread `bench`: 26 %
- 7 parallel-minor workers `eco-mark-1..7`: 8.3 % each, **58 % together**
- tenure collector `eco-tenure-0`: 8.7 %
- page-populate helper `eco-gc-0`: 6.1 %

So about 74 % of all CPU is GC or heap-supply threads.

Main thread only, by category (`$W/main-syms.txt`):

| share of main-thread samples | what |
|---:|---|
| **46 %** | GC runtime on the mutator thread: `TenureParEnv::tenure` (helping a late tenure job), `copyClaimedR`, `grantTenure`, `mergeJob` |
| **23 %** | kernel: page faults, from 1.9 GB of freshly committed old gen (`fresh commit: 1889 MB`) and nursery first touch; 464 k minor faults; sys 1.2 s |
| 27 % | compiled Elm: `benchArrayMapBoxed` (fold loops inlined) 3.2 %, `Bench_lambda_2050$cap` (indexedMap leaf) 2.1 %, `Bench_lambda_2058$cap` (map leaf) 1.9 %, `Bench_lambda_2056$cap` (toList cons) 1.9 %, `Array_initializeHelp` 0.5 % (all % of total) |
| 4 % | `eco_array_builder_alloc`, libc |

Exit statistics (`$W/n1.out`, 14 runs):

| statistic | value |
|---|---|
| Minor GC | 63 cycles, **579.8 ms total (9.2 ms average, 34 ms max)**, i.e. **41 ms/run** |
| Parallel minors | 57, mean 8 workers |
| Tenure "help" in pauses | 0.244 s; "late minors 42" |
| Records | 58.8 M allocated; **copied in nursery 55.98 M (95 %)**; **promoted (copied again, into old gen) 40.06 M (68 %)** |
| Cons cells | copied 11.5 M, promoted 2 (the toList lists die young) |
| Arrays (leaves) | copied 1.8 M, promoted 1.28 M (332 MiB) |
| Major GC | 1 (15 ms) |
| Old-gen in-use peak | **1904 MB** of tenured records that are already garbage. The occupancy trigger is relative to a 20 GiB cap, so no major runs again. **This, plus the 445 MB nursery RSS estimate, is the 2.5 GiB peak.** |
| Runtime's own accounting | "True mutator 1.12 s (65.3 % of 1.72 s wall)" |

So each record is copied about 1.6 times on average: once into the survivor extent and, for two in
three, again into the old generation, because `promotion_age` = 1 tenures at the next minor. Every
run copies about 6.9 M records (≈ 220 MB) plus leaves. The default parallel minor GC spreads this
over 8 threads.
- With `gc_minor_threads` = 1 (`n_m1`) the minor total is 1.93 s and the run takes **245 ms**.
- With synchronous tenure (`tenure_mode` = 1, `n_t1`) it takes 194 ms.
- With `promotion_age` = 2 (`n_age2`) it takes 122/95 ms, RSS 1.45 GB.

(`ECO_GC_EVENT_LOG` produced only `job:populate` rows for this region-nursery run, no minor rows, so
per-minor detail comes from the exit statistics.)

#### 2.2 The hot loops: tight, fully inlined, memory-bound

The leaf loop of `Array.map`. `Bench_lambda_2058$cap` is the tree helper. Its Leaf branch is the span
template `eco.array.map` with `callee = @Bench_lambda_2045` (`EcoSpanTemplate.cpp` `mapLike`), and
LLVM inlined the record update into it. `perf annotate -M intel`, default config, `$W/ann2058.txt`:

```
  0.39 : 7e1740: mov    r13,QWORD PTR [rdi+rbx*8+0x10]   ; p = src.elements[i]
  8.38 : 7e1745: mov    rax,QWORD PTR fs:[r8]            ; TLS -> nursery state   (alloc check)
  0.91 : 7e1749: mov    rcx,QWORD PTR [rax]              ;   top
  1.87 : 7e174c: add    rcx,0x20                         ;   +32
  0.53 : 7e1750: cmp    rcx,QWORD PTR [rax+0x8]          ;   limit
         7e1754: ja     7e17d0                           ;   -> eco_ensure_nursery_slow
  0.52 : 7e1756: mov    ecx,DWORD PTR [r13+0x0]          ; header of p   <- cache miss on p
 50.29 : 7e175a: mov    edx,ecx
         7e175c: and    edx,0x1f ; cmp edx,0x1b ; je    ; forward check #1 (tag == Forward?)
  0.67 : 7e176b: mov    r14,QWORD PTR [rax+0x10]         ; p.x
 15.60 : 7e176f: mov    edx,ecx
         7e1771: and    edx,0x1f ; cmp edx,0x1b ; je    ; forward check #2 (same header)
  0.14 : 7e1780: mov    r15,QWORD PTR [rax+0x18]         ; p.y
         7e1784: and    ecx,0x1f ; cmp ecx,0x1b ; je    ; forward check #3 (same header)
  1.34 : 7e1790: add    r15,QWORD PTR [r13+0x10]         ; y + x
  0.92 : 7e1794: mov    rax,QWORD PTR fs:[r8]            ; TLS again   (bump)
  0.27 : 7e1798: mov    rcx,QWORD PTR [rax]
  0.53 : 7e179b: lea    rdx,[rcx+0x20]
  0.40 : 7e179f: mov    QWORD PTR [rax],rdx              ; top += 32
  1.33 : 7e17a2: mov    QWORD PTR [rcx],r9               ; header 0x200000008
  0.67 : 7e17a5: mov    QWORD PTR [rcx+0x8],0x5          ; kind word (both fields Int)
  0.27 : 7e17ad: mov    QWORD PTR [rcx+0x10],r14         ; x
  1.07 : 7e17b1: mov    QWORD PTR [rcx+0x18],r15         ; y
  0.67 : 7e17b5: mov    QWORD PTR [r12+rbx*8+0x10],rcx   ; out.elements[i] = r   (no barrier)
  0.27 : 7e17ba: inc    rbx
  0.13 : 7e17bd: mov    DWORD PTR [r12+0x8],ebx          ; builder length = i+1  (SPAN_005/D2)
  0.27 : 7e17c2: cmp    rsi,rbx
         7e17c5: jne    7e1740
```

Per element:
- **36 instructions, 0 calls.**
- About 11 loads: element, 2 TLS, top ×2, limit, header, x, y, x again.
- 7 stores: top, header, kind word, x, y, slot, length.
- 3 identical forward-tag checks on the same header.
- 2 TLS round-trips (the ensure and the bump are separate).
- A per-element builder-length store.

The 66 % of samples on the two instructions after `mov ecx,[r13]` show this is **memory-latency
bound on the source record**. In the default config those records were just copied by the minor GC
into survivor/old space (LIFO depth-first order), so they are cold.

The indexedMap leaf loop (`Bench_lambda_2050$cap`, `$W/ann-Bench_lambda_2050.txt`, 9e9b40-9e9bb7)
has the same shape: 32 instructions/element, 0 calls, and 66 % of samples on the header-load
shadow. The toList cons loop (`Bench_lambda_2056$cap`, a94ca0-a94d03) is unrolled 2x: 29
instructions per 2 elements, and each 24-byte cons does a TLS load, bump, limit check and 3 stores.
The fold loops in `benchArrayMapBoxed` (`ann-DirectCallKernels_...txt`, 6198f4) are a load, a
forward check and an add per element, again miss-bound (46 % on the forward-check instructions).

`eco_array_builder_alloc` (one call per leaf; `RuntimeExports.cpp:5680`) is an out-of-line C call.
With the 2 GiB nursery it is 7.5 % of main-thread samples, 90 % of them on the header re-load right
after writing it. That is a store miss into fresh nursery memory: native does no allocation
prefetch, so the first touch of each new line is a full miss.

#### 2.3 Native with the GC taken out

With the 2 GiB nursery (`$W/nbig.perf.data`, 31 runs), the main thread is 84 % of samples. The
profile:

| % of main-thread samples | symbol |
|---:|---|
| 16.2 | `benchArrayMapBoxed` (folds) |
| 15.8 | `2056$cap` (toList cons) |
| 13.3 | `2058$cap` (map) |
| 7.6 | `2050$cap` (indexedMap) |
| 7.5 | `eco_array_builder_alloc` |
| 6 | kernel |
| 3.8 | `initializeHelp` |
| 3.2 | `List_reverse` |
| 2.9 | `RootedListCursor::read` (inside `JsArray.initializeFromList` for `builderToArray`) |

There is almost no GC: 3 minors in 14 runs, 26 ms in total. This is the real native mutator: 51-53
ms in a 2 GiB nursery (fresh pages each run) and 46-48 ms in a 512 MiB nursery (pages stay warm).

### 3. JVM side

#### 3.1 What C2 compiles and inlines

From `-XX:+PrintCompilation` (`$W/pc.txt`): within 0.3 s, C2 compiles `RecordJ2::<init>`,
`Bench_lambda_2044/2045/2047`, `Bench_lambda_2058$cap`, `JsArray::mapImpl`, `mapElemO`,
`JsArray::foldO` (normal plus OSR), `Array_initializeHelp` (OSR @142 plus normal),
`JsArray::initializeFromListImpl` and `_tail_mono_inline_3876/3882` (the two folds).

The JVM lowering is the same Elm code:
- The map Leaf branch is an inline loop in `Bench_lambda_2058$cap` that calls `Bench_lambda_2045`
  statically (`javap -c` on P13).
- The SubTree branch calls the `JsArray.map` kernel with the closure.
- `toList` and the indexedMap tree walk go through the kernel `JsArray.foldO` with closures.

#### 3.2 Where the cycles go (long steady state)

`tools/jvm-perf.sh $W/jperf2 ... 6` (default G1, 6 s, all threads, `$W/jperf2.top.txt`):

| % of samples | where |
|---:|---|
| **38.8** | G1 young GC (`trim_queue_to_threshold` 20.8, **`steal_and_trim_queue` 17.9**) |
| 21.2 | `JsArray.foldO` (toList cons loop and indexedMap, both closures inlined) |
| 10.1 | `JsArray.mapImpl` (holds the inlined map leaf loop) |
| 7.0 + 5.9 | the two fold loops |
| 5.2 | `Array_initializeHelp` |
| 2.6 | `ListOps.reverse` |
| 2.6 | `Array_compressNodes` |

In that window the GC log (`$W/jperf2.gc`) shows a young GC every 0.57 s, `2076M->448M`, 22-28 ms
each. That is about 1 GC per 11 runs, roughly 2 ms/run of wall. The 38 % of CPU comes from 18 GC
threads, mostly *stealing*.

#### 3.3 The map leaf loop in C2

`mapImpl` → `mapElemO` → `Bench_lambda_2058$cap::call1` → `2058$cap` → `Bench_lambda_2045`, all
inlined. From `$W/j-mapImpl.asm.txt`, compile 2108, Intel syntax, with perf %:

```
  +0x0150: mov  r10d, dword ptr [rbx + 4*rcx + 12]     ; narrow oop src[i]
  +0x0155: mov  eax, dword ptr [r12 + 8*r10 + 4]       ; compact header klass bits   <- miss
4.15% +0x015a: shr  eax, 10
  +0x015d: cmp  eax, 16932  {metadata RecordJ2}        ; checkcast RecordJ2 (from the bytecode)
  +0x0163: jne  -> uncommon trap
  +0x0169: lea  r14, [r12 + 8*r10]
  +0x016d: mov  rax, qword ptr [r15 + 432]             ; TLAB top (thread register, no TLS load)
  +0x0174: mov  r13, qword ptr [r14 + 8]               ; f0
1.41% +0x0178: add  r13, qword ptr [r14 + 16]          ; + f1
  +0x017f: add  r10, 24 ; cmp r10, [r15 + 448] ; jae   ; TLAB end
  +0x0190: mov  qword ptr [r15 + 432], r10             ; bump
  +0x0197: movabs r10, 74467723526012929 ; mov [rax], r10   ; mark+klass in one word
  +0x01a4: prefetchw byte ptr [rax + 216]              ; allocation prefetch
  +0x01b2: vpxord zmm0,zmm0,zmm0 ; vmovdqu64 [rax+8], xmm0  ; zero the body (not elided)
  +0x01be: mov  qword ptr [rax + 16], r13              ; f1
  +0x01c2: mov  r10, [r14 + 8] ; mov [rax + 8], r10    ; f0 (re-loaded)
  +0x01cf: cmp  byte ptr [r15 + 72], 0 ; jne           ; G1 SATB pre-barrier: marking active?
  +0x01da: mov r13,rax ; shr r13,3 ; mov [rsi], r13d   ; aastore compressed
  +0x01e4: mov r10,rsi ; xor r10,rax ; shr r10,21 ; je ; G1 post-barrier: same region -> skip
  ...      card check (rare)
  +0x0205: inc ecx ; cmp ecx, r9d ; jl  +0x0150        ; strip-mined inner loop (1000), poll outside
```

Per element:
- **≈ 44 instructions, 0 calls.**
- About 9 loads (element, klass, f0, f1, TLAB top/end, f0 again, marking flag).
- 7 stores (top, header, 16-byte zero, f1, f0, slot), plus 1 `prefetchw`.
- A class check, the G1 SATB pre-barrier and a cross-region post-barrier.

This is **more** work per element than native's 36. Native has no class check, no barrier and no
zeroing, but does three redundant forward checks and two TLS loads. No allocation is
scalar-replaced: every record escapes into an array. EA off makes no difference (§4). No
vectorisation is possible (a pointer-chasing map).

The cons loop inside `foldO` (`$W/j-foldO.asm.txt` +0x6d0..+0x750):
- 27 instructions per 16-byte `ConsO`, with stack-spilled loop counters.
- TLAB bump, 1 header word store, `prefetchw [rax+208]`, two narrow-oop stores, no barriers.
- `foldO` is entered for two closure classes. C2 inlined both under klass guards
  (`cmp r10d,18222 {Bench_lambda_2050$cap}` / `cmp r8d,18216 {Bench_lambda_2056$cap}`): bimorphic,
  profile-guided inlining. Native reaches the same effect statically, because the template carries
  `callee`.

#### 3.4 GC on the JVM: big eden plus a parallel-evacuation pathology

GC events by configuration:

| config | GC events |
|---|---|
| default G1 | 37-59 pauses per process (`abl/def*.gc`). Steady state: ~1 young GC per 11 runs (eden 977 regions × 2 MB). Warm-up, while the heap grows: young pauses of **400-900 ms** with 18 workers |
| G1 `-Xmn96m`, 8 threads (`pgc8_xmn96`) | 591 ms |
| G1 `-Xmn96m`, default 18 threads (`xmn96`) | 701/154 |
| Serial `-Xmn192m` (`serial192`) | 120/42 (pause median 79 ms, max 116) |

One warm-up pause from `$W/gc-def2.log` GC(23): `Evacuate Collection Set: 818.67ms`,
`User=7.76s Sys=2.20s Real=0.82s`, about 90 MB evacuated.

Under the default 18-thread G1, the per-run median is bimodal: 46-52 in most processes, **912** in
`def2` and 130 in `def_r45`. That happens when a pathological evacuation lands in the timed runs.

Single-threaded GC is 5-13x cheaper in total:

| config | total pause | process CPU |
|---|---:|---:|
| `-XX:ParallelGCThreads=1` | 1.07 s | 4.3 s |
| SerialGC | 1.7-1.9 s | 4.1 s |
| default G1 | 5.4-16 s | 44-210 s |
| ParallelGC (18 threads) | 6.3 s | 66 s |

ParallelGC shows the same pathology, so it is HotSpot's work-stealing evacuation, not G1
specifically. Max pause: 1-thread 201 ms vs 18-thread 891 ms (`abl/pgc1.gc`, `abl/def3.gc`).

My reading, **inferred rather than proven**: the 1.4 M-long `toList` cons chains and leaf lists are a
single dependency chain. Each copied cell pushes one successor, which idle workers steal, so every
cell moves between cores (`steal_and_trim_queue` is 18 % of all samples even in the healthy steady
state). eco's minor GC has a dedicated DFS spine path for Cons lists (`use_hybrid_dfs`,
"spine splits 22481") and copes far better: 8 workers give 41 ms/run against G1-8's 591 ms at the
same young size.

At an equal young size, then, the JVM is slower than native, not faster:

| young size | JVM | native |
|---|---|---|
| ~96 MiB | 176 ms (best case, `pgc1_xmn96`) | 104 ms |
| 192 MiB, serial copying | 120 ms median (Serial) | 245 ms (1-thread minor) |

At 192 MiB with serial copying, Serial's single collector beats native's single-thread minor.
Native copies every record twice (age 1), and Serial copies only to survivor/old once.

### 4. Attribution by experiment

All rows are fresh processes. JVM rows are warmup 20 / runs 15; native rows are warmup 3 / runs 11.
Median/fastest in ms.

| # | experiment | result | reading |
|---|---|---|---|
| N0 | native default | 103/98, 107/101 | baseline |
| N1 | native nursery 512 MiB (`nursery_block_count`=`nursery_max_block_count`=1024) | **47/46, 48/48**; 41-run process 47/46 | the whole gap is nursery sizing |
| N2 | native nursery 2 GiB (4096 blocks) | 53/51, 53/50 | as N1, plus fresh-page faults (sys 0.31 s) |
| N3 | N2 + `gc_minor_threads`=1 | 53/51 | no GC in the runs, so threads are irrelevant |
| N4 | native `gc_minor_threads`=1 | 245/242 | serial copy of the survivors: 138 ms/run |
| N5 | native `tenure_mode`=1 (sync) | 194/172 | the concurrent tenure is what keeps N0 at 104 |
| N6 | native `promotion_age`=2 | 122/95, RSS 1.45 GB | fewer old-gen copies, more survivor copies |
| J0 | JVM default G1 | 48/46, 912/53, 50/49, 52/48, 46/44 | bimodal (§3.4) |
| J1 | `-XX:+UseSerialGC` | 46/45, 47/46, 45/43 (45 runs) | stable baseline for J2-J9 |
| J2 | Serial `-XX:-UseCompactObjectHeaders` | 56/54 | **+9 ms: object size** (records 24→32 B, cons 16→24 B, Object[32] 144→144+, i.e. 12-byte headers) |
| J3 | Serial `-XX:AllocatePrefetchStyle=0` | 48/45 | allocation prefetch ≈ 0 |
| J4 | J2 + J3 | 59/57 | |
| J5 | Serial `-XX:-DoEscapeAnalysis` | 47/44 | nothing is scalar-replaced; EA irrelevant |
| J6 | Serial `-XX:-Inline` | 70/65 | +23 ms: closure/constructor inlining (native gets this statically) |
| J7 | Serial `-XX:TieredStopAtLevel=1` (C1) | 63/61 | C2 vs C1 is +16 ms |
| J8 | Serial `-XX:-UseTLAB` | 218/210 | shared-eden CAS allocation is 4.6x slower; native's equivalent (inline bump) is already there |
| J9 | G1 `-Xmn96m` (default 18 threads) | 701/154 | small young gen: catastrophic |
| J10 | G1 `-Xmn96m -XX:ParallelGCThreads=1` | 176/148 | native at 96 MiB is 104 |
| J11 | G1 `-Xmn192m` | 878/49, 856/50 | |
| J12 | Serial `-Xmn192m` | 120/42 | |
| J13 | G1 `-XX:ParallelGCThreads=1` | 48/46 | |
| J14 | G1 1 thread `-Xmn2g` | 47/45, only 3 pauses, 191 ms total | |
| J15 | `-XX:+UseParallelGC` | 47/44, 46/44 | 6.3 s of pauses, outside the median |

**Decomposition of native 104 ms → JVM 47 ms (a factor of 2.2):**

| part of the 57 ms gap | share | mechanism | evidence |
|---|---:|---|---|
| ≈ 57 ms (all of it) | ~100 % | GC policy: a 96 MiB eden against a 240 MB/run allocation in which everything survives the run (≈ 4.5 minors/run, 41 ms of minor pauses, records copied 1.6 times each, plus page faults from 1.9 GB of old-gen growth and cold copied data for the mutator) | N0 → N1 |
| −9 ms | | object size: the JVM's compact headers make the same data 30 % smaller. Native at 512 MiB is already equal to the JVM *with* compact headers, so native's mutator is slightly faster per byte (JVM at native sizes, J2, is 56 ms) | J2 |
| ≈ 0 | | JIT techniques: devirtualised and inlined callbacks, TLAB inline bump, allocation prefetch, EA. Native has the same inlining statically (span templates plus LLVM) and the same inline bump | J3, J5; native asm §2.2 |
| (hidden) | | measurement: the JVM median of 15 excludes the 1-in-11 runs that pay a young GC; native's 4.5 minors fall in every run | GC log §3.2 |

In words: **of the 2.2x, essentially all is eco's nursery size (bucket c)**. Object-header size is
worth about 0.2x in the JVM's favour, and the JVM's per-element code is slightly worse than native
(barriers, class checks), which offsets it.

### 5. Classification

- **(c) GC/allocator, the dominant cause.**
  - `nursery_max_block_count` = 384 (192 MiB, 96 MiB eden; `docs/options.md`, tuned down from 1024
    on 2026-09-22/29 for minor pause length) and `promotion_age` = 1. For a workload whose live set
    per run exceeds eden, every survivor is copied into a survivor extent and then again into the old
    generation.
  - The old gen fills with tenured garbage (1.9 GB) because the major trigger is relative to a
    20 GiB cap. That gives the RSS and the page-fault cost (23 % of main-thread samples).
  - The parallel minor (8 workers) plus concurrent tenure keep the wall at 104 ms but burn 368 ms CPU
    per run.
  - G1's equivalent (an adaptive young size, up to 60 % of heap) simply avoids collecting.
- **(b) Representation.**
  - JDK 27's compact object headers make the JVM's records, cons, Customs and arrays 25-47 % smaller
    than eco's. That is worth 9 ms (J2).
  - eco's per-record 8-byte kind word (`Record.unboxed`) and the 16-byte `ElmArray` header are the
    native overhead.
- **(d) Native codegen, minor.**
  - Three identical forward-tag checks on the same header per element in every leaf loop.
  - Two `fs:` TLS loads per allocation (ensure, then bump).
  - A builder-length store per element.
  - `eco_array_builder_alloc` is out of line, once per leaf.
  - None of these show up as cost: the loops are miss-bound.
- **(a) JIT techniques: no measurable contribution here.** Bimorphic profile-guided inlining in
  `foldO` matches what eco's templates do statically. Allocation prefetch measured zero. Nothing is
  scalar-replaced.
- **(e) Measurement.**
  - The median-of-15 protocol hides the JVM's GC-paying runs; native pays GC in every run.
  - The JVM default is bimodal on this box (912 ms median in one process out of five).
  - The report's 31 ms is not reproducible with any flag set here (the fastest is always 44-46).

### 6. What eco native would need, ranked by payoff for this workload

1. **Grow the nursery adaptively toward the per-epoch live set, as G1 does.** Measured: 104 → 47 ms,
   368 → 55 ms CPU/run, 2.5 GiB → 0.45 GiB RSS with a fixed 512 MiB nursery (N1). This is a cheap
   AOT/runtime change: today's growth rule (grow past 20 % survivor occupancy, capped at 384 blocks)
   stops far too early for allocation-heavy, high-survival phases. The cap was set for pause length
   (p99 8 ms at 128 blocks, 65 ms at 1024); a policy that grows when survival is high and the copy
   volume per minor is large would win both throughput and RSS here.
2. **Do not copy survivors twice when they are clearly long-lived.** Options: pretenure or
   age-adaptive tenuring for sites whose objects survive (here the records stored into the
   `eco.array.*` template builders); age 2 alone gave 95 ms fastest and halved RSS (N6). Also start a
   major GC on old-gen growth rather than on a fraction of the 20 GiB cap, so tenured garbage does
   not reach 1.9 GB.
3. **Smaller objects.** The 8-byte record kind word could be dropped for records whose field kinds
   are static (both Int here, known from the type), giving 32 → 24 B, and similarly for the Custom
   kind word and `ElmArray` length/padding. JVM evidence says this is worth about 9 ms/run (J2) once
   GC is out of the way. A representation change (AOT).
4. **Leaf-loop codegen cleanups** (cheap, AOT, small payoff since the loops are miss-bound): CSE the
   three forward checks on one header, fuse the alloc ensure and bump into one TLS access, hoist the
   builder-length store out of the loop (store once at `span.finish` and on the GC-safepoint edge),
   and inline `eco_array_builder_alloc`. Adding a `prefetchw` ahead of the nursery top, as C2 does,
   is portable, but the JVM measurement (J3) says it is worth about 0 here.

None of this needs profile feedback or a JIT. The single thing the JVM "does" that matters is size
its young generation to the workload, which is a runtime policy.

### 7. Confidence and open points

**Verified by experiment:**
- The nursery-size result: N1 at 47 ms, twice in fresh processes plus one 41-run process.
- The per-config GC numbers and CPU per run.
- The JVM ablations J1-J15.
- The G1/Parallel multi-thread pathology versus 1 thread.
- The asm excerpts (same binaries and processes as the perf samples).

**Inferred:**
- That G1's bad pauses come from work-stealing ping-pong on long cons chains. Consistent with
  `steal_and_trim_queue`, 1 thread being far faster, and both collectors being affected, but I did
  not isolate it.
- That the main-thread kernel time is mostly page faults (kernel symbols are hidden; it matches 464 k
  minor faults and the 1.9 GB of fresh commits).
- That the 31 → 46 ms JVM difference from the report is CPU/box contention.

**Open:**
- `ECO_GC_EVENT_LOG` gave no per-minor rows for this config, so minor pause composition (copy vs
  tenure help vs merge) comes only from the aggregate exit stats (merge 0.254 s, help 0.244 s of
  0.58 s).
- N1's 47 ms partly benefits from eden (256 MiB) ≈ per-run allocation, so minors mostly land near run
  boundaries (only 230 k survivors per minor). The phase-independent figure is N2 (2 GiB, 51-53 ms).

---

## Appendix: ctor-tokens


Scratch data for every number here: `W=/tmp/claude-1000/s/242787809827/scratchpad/jvmfast/work/ctor-tokens/`
(`jvm-results.txt` and `diff-results.txt` are the result tables, `runs/` holds the raw outputs and GC logs,
`probe*.txt` are the native phase probes, `harness/Phases.java` is the JVM phase harness,
`jperf.*` is the JVM perf run with PrintAssembly, and `nperf.*`/`ann-*.txt` the native perf run).

### TL;DR

- **The JVM's 0.37 ratio mostly comes from the measurement, not from faster code.** G1 sizes eden at
  1-2.5 GB, so it collects only every few runs, with 50-600 ms pauses. The harness reports the median
  and the fastest of 15 runs, and those are runs with no GC. The native runtime runs about **2 minor
  GCs inside every run** (47.6 ms of its 86 ms). Measured as **mean cost per run** (wall-clock
  difference between a 75-run and a 15-run process), the JVM takes **61-85 ms per run** with default G1
  and **126 ms with the report's `-Xmx7350m`/thread flags**. Native takes **86.5 ms**. On this metric
  default G1 is about as fast as native, or slower.
- **The mutator (compiled code) is at parity.** GC-free time per phase: native range 12.0 / map 14.4 /
  fold 5.8 / check 1.1 ms, total about 33 ms. JVM range 4-4.7 / map 15-17.7 / fold 7.6-8.7 / check 3.0
  ms, total about 29-34 ms. The JVM wins `List.range` by 3x: an inline `ConsJ` bump against eco's
  out-of-line scratch-vector push. Native wins fold and check.
- **One native heap-config change closes the whole gap:** `nursery_block_count` 512 (one key in
  `ECO_HEAP_CONFIG`). Native then runs at **median 35 / fastest 34 ms, mean 33.0 ms per run, 46 ms CPU
  per run, RSS 405 MB**. The default gives 86 ms, 314 ms CPU per run and 707 MB. That is faster than
  the JVM on every metric except the JVM's fastest single run (28-32 ms).
- The report's hypothesis ("a class per constructor plus `instanceof` dispatch that C2 profiles
  well") is **wrong in its premise**. All four constructors share the generic class
  `eco.runtime.shape.CustomO` (an `int tag` field plus one `Object` field). `case` is
  `Rt.getTag` (inlined: a klass compare, then a primary-supers check, then a load of the tag field)
  followed by a compare chain. The native `repr.*` passes do apply (Word is the string pointer itself;
  Sym and Group are tagged pointers; the tag is read from pointer bits 43-52 with no load). They cut
  allocation from about 144 to about 104 MB per run. They cannot help with the dominant cost: the GC
  copies the 2 M-cell result spine (plus 1 M Group cells) about twice per run.

### 1. The workload

`/work/examples/benchmarks/src/CtorLoops.elm:292-295`:

```elm
benchTokens n =
    (List.range 0 (n - 1) |> List.map tokenFor |> List.foldl (\t acc -> acc + score t) 0)
        == tokensExpected n 0 0
```

`tokenFor` (`:225-243`) is `case modBy 4 i` → `Word ("alpha"|"be")`, `Sym "+"`,
`Group [ Word "a", Gap ]`, `Gap`. `score` (`:246-259`) is `case t` → `String.length s`, `1`,
`10 + List.length ts`, `0`. `tokensExpected` (`:262-289`) is the Int-only check. Per run: build 2 M
Ints, map them to 2 M tokens (0.5 M Groups each allocate a 2-element list), fold, then check.

Times on this machine. Every row is a fresh process under `flock`; JVM is `--warmup 20 --runs 15`,
native is `--warmup 3 --runs 11`.

| backend / config | median ms | fastest ms | mean ms per run (Δwall) | CPU ms per run | RSS |
|---|---:|---:|---:|---:|---:|
| native default (3 processes) | 85, 86, 87 | 83-84 | **86.5** (51 vs 11 runs) | 314 | 707 MB |
| native, `ECO_GC_MINOR_THREADS=1` | 95, 97 | 93-95 | — | ~95 | 704 MB |
| native, `nursery_block_count=512` | 35, 35 (33 at 51 runs) | 32-34 | **33.0** | 46 | 405 MB |
| native, `nursery_block_count=2048` | 36, 36, 37 | 33-34 | 40.3 | 68 | 892 MB |
| JVM default G1 (8 processes) | 75, 37, 37, 84, 68, 35, 36, 36 | 32-34 | **60.7, 84.5** (75 vs 15 runs) | 303, 564 | 2.6-3.9 GB |
| JVM `-Xmx7350m -XX:ParallelGCThreads=10 -XX:ConcGCThreads=3 -XX:CICompilerCount=4` | 92, 36, 36, 72, 78, 75, 67, 83 | 32-34 | **125.7** | 920 | 5.8 GB |
| JVM `-XX:+UseSerialGC` | 37, 30, 36 (30 at 75 runs) | 29 | **43.3** | 41 | 1.3-1.6 GB |
| JVM `-XX:+UseParallelGC` | 30, 30, 30 | 28-29 | **53.3** | 197 | 1.2-1.6 GB |
| JVM G1 `-XX:ParallelGCThreads=1` | 197, 196, 197 | 31 | 130 | 128 | 3 GB |
| JVM `-Xmn2g` | 34, 33, 33 | 30-31 | — | — | 3.5 GB |
| JVM `-Xmn256m` | 91, 95, 91 | 31-32 | — | — | 2.9 GB |

The "mean per run" column is (wall of the long run − wall of the short run) / extra runs, from
`/usr/bin/time` (`diffrun.sh`, `ndiff.sh`; results in `diff-results.txt`). The CPU column is the same
difference taken over user+sys. Two native defaults agree: median 86, mean 86.5. The JVM's median and
its mean differ by 25-90 ms.

**Bimodality explained (JVM).** It is not the code: the fastest run is 28-34 ms in every process and
every configuration except `-XX:-UseTLAB`, `-XX:-Inline` and C1. It is where G1's young pauses land.
Per-run totals from the phase harness (`harness/Phases.java`, default G1, 60 timed runs):
`31 35 36 429 85 88 114 33 41 78 129 42 33 ... 256 ... 472 ...` (median 34.5, mean 67.7). G1 grows
eden step by step from 8 MB to 1.4-2.5 GB during warm-up (see `runs/gclog.*.log`: 4M→1M(8M) … 1877M→919M(2390M)).
After that it collects every 5-10 runs with young pauses of 50-150 ms, and the Prepare-Mixed and
Mixed pauses reach 350-760 ms, because each run's list gets promoted and has to be cleaned out of
old regions. Whether 8 of the 15 timed runs contain a pause, which moves the median from about 35 to
about 75, depends on that phase. The report's flags (`-Xmx7350m`) make it worse: 5 of 8 processes
are slow and the mean is 126 ms, because a larger heap lets G1 keep more promoted lists before the
mixed collections. `-Xmn256m` forces a GC into almost every run (median 91-95). `-Xmn2g` gives
median 33, but in one harness run it fell into a mode where 22 consecutive runs took 85-87 ms.

### 2. Native side

#### 2.1 Where the time goes (per run, exact, from uprobes)

uprobes were placed at the benchTokens call sites and at entry/`ret` of `NurserySpace::minorGCRegion`
(`probe.txt`, `probe512.txt`, `phases.py`). Probe offsets are file offsets: vaddr − 0x1000.

| phase (median of 11 timed runs) | default | of which minor GC | `nursery_block_count=512` | of which GC |
|---|---:|---:|---:|---:|
| `List.range` (rangeHelp: scratch push + chunk build) | 11.9 | 0 | 12.0 | 0 |
| `List.map tokenFor` (incl. Group cells and result cons) | **62.5** | **47.6 (2 minors)** | 16.9 | 2.5 (1 minor) |
| `List.foldl score` | 10.3 | 0 | **5.8** | 0 |
| check (`tokensExpected`, inlined) | 1.2 | 0 | 1.1 | 0 |
| **total** | **85.6** | 47.6 | **35.3** | 2.5 |

Every minor GC falls in the map phase, because range allocates only 16 MB of chunk backings and fold
allocates nothing. Map without GC costs 14.9 ms with the default config and 14.4 ms with the large
one, so the compiled code is the same in both. **Fold takes 10.3 ms after the default parallel minors
against 5.8 ms when nothing was copied.** The default's 8-thread copy scatters the result spine over
per-worker LABs, so the fold's pointer chase misses cache much more often (the fold loop is the same
code in both).

GC statistics at exit (default, 14 runs, `runs/n-def.1.out`): 27 minors, **650 ms in minor GC
(46.6 % of 1.22 s wall)**, 38.9 M objects copied inside the nursery (1.44 M per minor), 4.70 M
promoted (116 MB, 99.9 % `Cons` at 24 B, never freed because no major runs). Eden is 96 MB, grows
once, and peaks at 192 MB. Parallel minors use 8 workers: "steals 718,865 (aborts 527,328), idle spins
264,982". With `ECO_GC_MINOR_THREADS=1` the minor time is 812 ms instead of 650 ms (+25 %), but process
CPU drops from 4.49 s to 1.34 s. **Eight GC threads buy 1.2x on the pause for 3.3x the CPU**, because a
cons list is a serial pointer chain (`spineRunR`, `runMarkerLoop`, `idleUntilWorkOrDone` dominate).
With `nursery_block_count=512`: 13 minors in 14 runs, **45 ms total** (3.5 ms each), 0.29 M survivors
per minor, 142 objects promoted.

perf, flat, all threads (`nperf.top.txt`, `native-perf.sh`): runMarkerLoop 31.2 %, takeOwn 12.8 %,
spineRunR 10.7 %, idleUntilWorkOrDone 7.4 %, copyClaimedR 4.2 %, evacuateR 4.1 % (about 75 % in GC
threads). Main thread only, by category (`main-syms.txt`): GC 49.6 %, map (List_map + tokenFor +
string literal) 13.1 %, kernel (page faults on fresh nursery/old-gen pages) 12.7 %, fold+check
11.7 %, range (rangeHelp + `eco_scratch_push_scalar` + `std::vector::emplace_back` +
`ListChainWriter::put` + `eco_scratch_finish`) 11.0 %.

#### 2.2 Representation (the repr.* passes at work)

MLIR (`bench.native.txt.mlir:53254-53313`): `tokenFor` yields `eco.string_literal` for Word (the
string *is* the token, tag 0), `eco.tag_word %s[1]` for Sym, `eco.tag_word %list[2]` for Group, and
`eco.constant.null_cons 3` for Gap. `score` is `eco.word_tag` followed by an `eco.case` on the
integer. Only the Group case allocates: two 24-byte cons cells, `[Word "a", Gap]`, built anew on
every call (neither backend hoists the constant list). The list cells are 24 B (8 B header + 8 B head
+ 8 B tail). Allocation per run is about 104 MB: range chunk backings 16 MB, map temporary backings
16 MB, result cons 48 MB, Group cons 24 MB.

#### 2.3 The loops (asm, `objdump -M intel` and `perf annotate`)

**`List.range`, `List_rangeHelp_$_340`.** The EcoListTemplate Phase-1 rewrite
(`runtime/src/codegen/Passes/EcoListTemplate.cpp:1-46`) turns the cons-accumulator loop into scratch
pushes. That costs one out-of-line call per element:

```
5f9400: lea    r12,[rdi-0x1]
5f9404: mov    esi,0x1
5f9409: call   3f9ce0 <eco_scratch_push_scalar>   ; per element: TLS listScratch(), bits.push_back, kinds.push_back
5f940e: mov    rdi,r12
5f9411: cmp    r15,r12
5f9414: jle    5f9400
5f9416: ... call eco_scratch_finish                ; then copy 2 M entries into 4 KiB ListBacking chunks (ListChainWriter::put)
```

`eco_scratch_push_scalar` is in `runtime/src/allocator/RuntimeExports.cpp:5383-5387`: two
`std::vector` `push_back`s, one into a separate `u8` kinds vector. So each element is written twice
(vector, then chunk). **12 ms, 6 ns per element. The JVM takes 4 ms (2 ns) for 2 M inline 24-byte
`ConsJ` allocations.**

**`List.map`, `List_map_$_3354`.** This is the EcoSpanTemplate `mapN` with `consOut`
(`EcoSpanTemplate.cpp:1078-1110, 1382-1403, 2033-2040`): walk the input chunks, call `tokenFor`
directly, store each result into a temporary 4 KiB backing, then link the cons cells from the last
element backwards. The per-element body, with samples:

```
 1.23 : 7924ce: mov    ecx,DWORD PTR [rax]          ; input chunk header: forwarded? (tag 0x1b)
 1.11 : 7924d0: and    ecx,0x1f
 1.34 : 7924d3: cmp    ecx,0x1b
 0.34 : 7924da: je     7927c1                       ;   -> eco_follow_forward
 0.67 : 7924e0: mov    rdi,QWORD PTR [rax+r14*8+0x10] ; element i
 7.04 : 7924e5: mov    rax,QWORD PTR [rbp-0x60]
 1.79 : 7924ed: mov    QWORD PTR [rbp-0x38],r8      ; --- 9 spills of live GC pointers/indices (statepoint)
 2.01 : 7924f5: mov    QWORD PTR [rbp-0x88],r11
 2.01 : 7924fc: mov    QWORD PTR [rbp-0xa0],rcx
 ...    (6 more stores to [rbp-0xb0], [rbp-0xd0], [rbp-0xc8], [rbp-0xd8] ...)
 1.66 : 792531: call   9a5ca0 <CtorLoops_tokenFor_$_3353>
 3.01 : 792536: mov    rcx,QWORD PTR [rbp-0xa0]     ; --- ~10 reloads after the call
 ...
 1.23 : 792554: inc    r14
 1.23 : 792557: cmp    r14,rbx
 ...
 0.56 : 79271a: mov    edx,DWORD PTR [r13+0x0]      ; output backing header: forwarded?
 1.12 : 792724: cmp    edx,0x1b
 1.34 : 792729: mov    QWORD PTR [rcx+r15*8+0x10],rax ; store token (no barrier: nursery backing)
```

That is about 45 instructions per element: 20 stack spill and reload moves around the call, two
forwarding checks (input chunk and output backing), and the direct call. `tokenFor` adds 10-35
instructions: a `jmp rax` jump table on `i & 3`, lazy-init string-literal loads, and two inline
24-byte bumps for Group.

The link loop (cons cells from the temporary backing, back to front):

```
 0.43 : 792c20: mov    edx,DWORD PTR [r14]          ; backing forwarded?
 2.28 : 792c23: and    edx,0x1f
 0.54 : 792c29: cmp    edx,0x1b
 1.07 : 792c32: mov    rcx,QWORD PTR [rcx+r15*8+0x8] ; element
17.69 : 792c37: mov    rdx,0xffffffffffffff08
 0.87 : 792c3e: mov    rdx,QWORD PTR fs:[rdx]       ; TLS -> allocation buffer, re-read every cell
 3.78 : 792c42: mov    rbx,QWORD PTR [rdx]          ; bump pointer
 6.86 : 792c45: lea    rsi,[rbx+0x18]
 1.62 : 792c49: cmp    rsi,QWORD PTR [rdx+0x8]      ; limit
 3.77 : 792c4f: mov    QWORD PTR [rdx],rsi          ; store bump pointer back (every cell)
 0.33 : 792c52: mov    QWORD PTR [rbx],r13          ; header
 0.21 : 792c55: mov    QWORD PTR [rbx+0x8],rcx      ; head
 0.85 : 792c59: mov    QWORD PTR [rbx+0x10],rax     ; tail
 0.97 : 792c63: dec    r15
        792c66: jne    792c20
```

That is 19 instructions per cell, including 4 loads and 1 store of allocator state through TLS, which
LLVM cannot hoist because the bump pointer lives in memory. The 17.7 % on the instruction after the
element load is skid from first-touch misses on fresh nursery lines and the backing read.

**`List.foldl` plus `score`.** `_tail_mono_inline_3753_32924` is inlined into
`CtorLoops_benchTokens_$_2275`; `score` is a call:

```
 1.11 : 5fe380: mov    rdi,QWORD PTR [rax+0x8]      ; head (token word)
23.05 : 5fe384: mov    ecx,0x10
 0.44 : 5fe389: mov    r14,QWORD PTR [rax+rcx*1]    ; tail
18.59 : 5fe38d: xor    r12d,r12d
 1.78 : 5fe390: call   6e90c0 <CtorLoops_score_$_3355>
 0.44 : 5fe395: add    r15,rax
 8.17 : 5fe398: test   r14b,0x4                     ; Nil (embedded constant)?
 0.44 : 5fe39e: mov    ecx,DWORD PTR [r14]          ; next cell header: forwarded? cons (6)?
17.42 : 5fe3a1: mov    edx,ecx                      ;   <- cache miss on the next cell
        5fe3a3: and    edx,0x1f
        5fe3a9: cmp    edx,0x1b
 3.77 : 5fe3b1: cmp    ecx,0x6
        5fe3b4: je     5fe380
; score:
6e90c4: mov rax,rdi / shr rax,0x2b / and eax,0x3ff   ; ctor tag from pointer bits, no load
6e90d0: cmp rax,2 / je Group / cmp eax,1 / je Sym(1) / test rax,rax / jne Gap(0)
6e90e6: movabs rax,0xffe007ffffffffff / and rdi,rax  ; untag
6e90f3: mov eax,[rdi] / and eax,0x1f / cmp eax,0x1b / je follow_forward
6e9101: mov eax,DWORD PTR [rdi+0x4] ; ret         ; String.length = header length field
```

The loop is 13 instructions plus about 10-20 in `score` (Group: an inline `List.length` loop over two
cells), with one call and one return. The heat is on the loads of the next cell (`[rax+0x8]`,
`[r14]`): the loop is memory-bound, which is why cell placement after a copy (10.3 against 5.8 ms)
matters more than instruction count.

### 3. JVM side

#### 3.1 Bytecode and classes

`javap -c -p` (`P5.javap`, `P14.javap`, `P0.javap`):

- `tokenFor` does `new CustomO(tag, f0)` for Word, Sym and Group. **CustomO is the single generic
  one-boxed-field class** (`runtime/jvm/src/eco/runtime/shape/CustomO.java`: `extends Custom { final
  Object f0; }`, tag in `Custom.tag`). Gap is `Rt.nullCons(3)`, an interned `NullCons`. Group is
  `new ConsO(Word"a", new ConsO(Gap, Empty))` wrapped in a CustomO. No class per constructor exists.
- `score` is `Rt.getTag(t)` then `tableswitch {0,1,2}`, then `checkcast CustomO; getfield f0`.
  `Rt.getTag` (`Rt.java:81-103`) is an `instanceof` chain: GenericCustom, Custom, NullCons, Empty,
  Boolean, Cons.
- `List.map` lowers to `ListBuilder.addO` per element and `ListBuilder.buildO` at the end
  (`EcoToJvmList.cpp`; `ListBuilder.java`): a doubling `Object[]`, then `Shapes.cons(Object,Object)` →
  `Families.cons`, which picks ConsJ, ConsD, ConsC or ConsO by `kindOf(head)`, an instanceof chain on
  Long, Double or ElmChar. This is the same algorithm as native (buffer, then link backwards).
- `List.range` is a plain loop of `new ConsJ(long, tail)`. The Int head is a primitive `long`.
- The fold is `_tail_mono_inline_3732_27913`: `Rt.getTag(list) == 65533` for the Nil test, then
  `checkcast ConsO; getfield head`, a call to `score`, and `getfield Cons.tail`.
- **Object sizes:** JDK 27 has `UseCompactObjectHeaders = true` (PrintFlagsFinal), so the header is
  8 B. ConsO is 16 B and CustomO is 16 B (the TLAB bump is `add r10, 16`), ConsJ is 24 B. Per run that
  is range 48 MB + `Object[]` growth about 16 MB + tokens 48 MB + result 32 MB ≈ 144 MB. That is
  **about 40 % more than native allocates**, but the cells are smaller (16 B against 24 B), which
  makes a copied spine cheaper.

#### 3.2 What C2 compiles (PrintCompilation, `jperf.stdout`)

Tier-4 compiles include `List_rangeHelp_$_340` (OSR, then normal), `ListBuilder::addO`,
`CtorLoops_tokenFor_$_3353`, `List_map_$_3354` (OSR @14, then normal), `Shapes::cons`,
`Families::cons`, `ListBuilder::buildO` (OSR), `Rt::getTag`, `CtorLoops_score_$_3355`,
`ListOps::length`, `_tail_mono_inline_3732_27913` (OSR @25, then normal), and `tokensExpected`.
Several OSR compiles are "made not entrant: uncommon trap" once and then recompiled. That is
speculative typing, invalidated by the first run's mix.

#### 3.3 The loops (PrintAssembly, Intel, same process as perf; `jasm-*.txt`)

**Fold, with `score`, `getTag` and `ListOps.length` all inlined** (`jasm-_tail_mono_inline_3732_27913.txt`):

```
+0x00c8 mov  r11d, dword ptr [rdx + 4]       ; cell klass (compact header)
+0x00cc shr  r11d, 10
+0x00d0 cmp  r11d, 16916   {GenericCustom}   ; getTag(list): not a GenericCustom
+0x00dd mov r10d,1179648 / add r10,r11 / shl r10,10
+0x00ea mov  r10, qword ptr [r10 + 56]       ; primary super at depth: is it a Custom?
+0x00ee cmp  r10, rdi       {Custom}
+0x00f1 jne  ...                             ; -> NullCons / Empty (== 65533 ⇒ end) / Cons
+0x010b cmp  r11d, 17445   {ConsO}           ; checkcast ConsO (profiled exact class)
+0x0118 mov  ecx, dword ptr [rdx + 12]       ; head (narrow oop)
+0x011b mov  r10d, dword ptr [r12+8*rcx+4]   ; head klass      <- 0.55 %, the miss on the token
+0x0124 cmp  r10d, 16916   {GenericCustom}
+0x0142 mov  r11, qword ptr [r11 + 56]       ; Custom?
+0x0152 mov  r11d, dword ptr [r11 + 8]       ; tag
+0x0156 cmp  r11d, 1 / jne / mov ecx,1        ; Sym -> 1; else cmp 0 / 2 (tableswitch became a compare chain)
+0x0175 cmp  r10d, 16922   {CustomO}         ; Word: checkcast, then f0
+0x0186 mov  r10d, dword ptr [r12+8*r11+4]
+0x018f cmp  r10d, 17014   {EStr}            ; inlined Rt.stringLength -> EStrs.length
+0x01a0 movsxd rcx, dword ptr [r10 + 12]      ; length field
+0x00a4 mov  r11d, dword ptr [rdx + 8]       ; tail
+0x00b5 mov  r11, qword ptr [r15 + 48]
+0x00b9 test dword ptr [r11], eax  {poll}    ; safepoint poll every iteration
```

That is about 35-45 instructions per element: about 8 loads (cell klass, head, head klass, super
display, tag, field, EStr length, tail), one safepoint poll, and no call. Every type check is a klass
compare that C2 has speculated on: `checkcast ConsO` is an exact compare and other classes hit an
uncommon trap. The native fold is about 25-35 instructions with one call, and it reads the tag from
pointer bits instead of loading it. Both are bound by misses on the next cell, so the instruction
count hardly matters: native 5.8 ms against JVM 7.6-8.7 ms when nothing has been copied.

**Map, with `tokenFor`, `intModBy` (`floorMod`), `ListBuilder.addO` and the CustomO/ConsO
constructors all inlined** (`jasm-List_map__3354.txt`). Per element:

```
+0x0106 mov  ecx, dword ptr [r12+8*r11+4]    ; input cell klass
+0x011a mov  rcx, qword ptr [rdi + 56] / cmp rcx, {Cons}   ; instanceof Cons
+0x013d cmp  r11d, 16914   {ConsJ}           ; checkcast ConsJ
+0x0153 mov  rcx, qword ptr [rdx + 16]       ; long head
+0x015c sar/shr/add/and/sub ...              ; Math.floorMod(i,4), floorMod(i,8) inline
+0x01ab mov  r11, qword ptr [r15 + 432]      ; TLAB top (thread register r15, no TLS lookup)
+0x01b5 add  r10, 16                         ; CustomO is 16 B
+0x01d4 cmp  r10, qword ptr [r15 + 448]      ; TLAB end
+0x01e5 mov  qword ptr [r15 + 432], r10
+0x01ec movabs r10, 74423743060901889 ; mov qword ptr [r11], r10   ; compact header (mark + klass)
+0x01f9 prefetchw byte ptr [r11 + 208]       ; allocation prefetch
+0x0208 vpxord zmm0,zmm0,zmm0 ; vmovq [r11+8], xmm0               ; zero the body
+0x022d mov  dword ptr [r9], r11d            ; f0 = string (narrow)
... (Group: 4 such bumps in a row: ConsO, CustomO "a", ConsO, CustomO)
+0x0079 mov r10d,[rsp+32] / cmp r10d,esi / je grow      ; ListBuilder: n == os.length?
+0x0096 cmp  r10d, r11d / jae  ...                       ; os[n] bounds check
+0x00a7 cmp  r9d, 1503  {Object[]}                       ; store check (array of Object)
+0x00cc cmp  byte ptr [r15 + 72], 0                      ; G1 SATB pre-barrier active?
+0x00de mov  dword ptr [rax], edx                        ; os[n++] = token
+0x00e3 xor rsi,rcx / shr rsi,21 / je                    ; G1 post-barrier: same region?
+0x00f4 shr rsi,9 / add rsi,[r15+80] / cmp byte [rsi],-1 / mov byte [rsi],0   ; card mark
+0x0104 test dword ptr [rdi], eax  {poll}
```

That is about 70-90 instructions per element, with **no call**: the TLAB bump is inline, there is a G1
pre- and post-write barrier on the `Object[]` store, a bounds check, an array store check, and a
safepoint poll. Native runs about 45 in the loop plus 10-35 in `tokenFor` behind a direct call, with
spills but no barrier. Native has no write barrier there because the backing is in the nursery. The
GC-free time is about the same: native 14.4 ms, JVM 15-17.7 ms.

**`buildO`** (`jasm-buildO.txt`) costs about 30 instructions per cell. It loads `os[i]`, then loads
**the token's klass** for `kindOf` (three compares: Long, Double, ElmChar), which is an extra cache
line per element that native never touches. Then a 16-byte inline TLAB bump plus `prefetchw`, header,
tail and head stores, and a safepoint poll. `rangeHelp` costs about 26 instructions per `ConsJ`,
24-byte inline bump (`jasm-List_rangeHelp__340.txt`).

Vectorisation: none in the loops. The only `zmm` use is `vpxord`/`vmovq` to zero fields of new
objects. No intrinsics on the hot path. Escape analysis has nothing to do: every object escapes into
the list.

#### 3.4 Where the JVM's cycles go (long steady run, `jperf.top.txt`, 8 s, all threads)

`G1ParScanThreadState::steal_and_trim_queue` 50.0 %, `trim_queue_to_threshold` 16.9 %, kernel 13.2 %,
`G1ScanCardClosure` 4.6 %, `oop_oop_iterate_backwards` 4.1 %. Then the Java code: `List_map` 2.4 %,
the fold 1.5 %, `rangeHelp` 0.7 %, `tokensExpected` 0.5 %. In that window (`jperf.gc`) **G1 pauses
covered 50.4 % of wall time** (4,287 ms of pauses in 8.5 s, 27 pauses). The parallel young copy of a
cons spine scales as badly in G1 as in eco: most of the 18 workers' time goes to stealing.

#### 3.5 JVM phase split (`harness/Phases.java`, calls the same static methods, 20 warm-up + 60 timed)

| phase | G1 median / mean | Serial median / mean | Parallel median / mean | native default / nb512 (median) |
|---|---|---|---|---|
| range | 4.7 / 13.3 | 3.9 / 7.1 | 3.7 / 7.0 | 11.9 / 12.0 |
| map | 17.7 / 42.5 | 14.9 / 29.1 | 14.6 / 30.3 | 62.5 / 16.9 |
| fold | 8.7 / 8.8 | 8.1 / 8.2 | 7.6 / 8.1 | 10.3 / 5.8 |
| check | 3.0 / 3.0 | 3.0 / 3.0 | 2.9 / 2.9 | 1.2 / 1.1 |
| total | **34.5 / 67.7** | **30.1 / 47.5** | **28.9 / 48.3** | **85.6 / 35.3** |

MXBean GC time: G1 27.6 ms per run, Serial 16.2, Parallel 16.5, all inside range and map. Each
JVM's median is a GC-free run, while its mean includes the GC.

### 4. Attribution by experiment

| experiment | median / fastest ms | reading |
|---|---|---|
| JVM default | 35-37 (or 68-84) / 32-34 | baseline. The median is usually GC-free |
| JVM mean per run (Δwall 75 against 15 runs) | **61-85** | the true cost per run under default G1 |
| `-XX:-DoEscapeAnalysis` | 63, 83 / 29, 31 | EA is irrelevant (fastest unchanged); the medians are GC luck |
| `-XX:-Inline` | 102, 102 / 75, 77 | inlining is worth 2.3x on the mutator (`tokenFor`, `addO`, `getTag`, `score` and constructors become calls) |
| `-XX:TieredStopAtLevel=1` (C1) | 81, 82 / 78, 79 | C2 is worth 2.4x on the mutator |
| `-XX:-UseTLAB` | 195, 222 / 192, 195 | inline TLAB bump is worth 6x: allocation is the core of the mutator |
| `-XX:+UseSerialGC` | 30-37 / 29 | mean 43 ms, CPU 41 ms per run: the cheapest JVM GC for this shape |
| `-XX:+UseParallelGC` | 30 / 28-29 | mean 53 ms, but 197 ms CPU per run |
| G1 `-XX:ParallelGCThreads=1` | 197 / 31 | 130 ms per run: single-threaded G1 young GC is slow; every run has a GC |
| `-Xmn256m` | 91-95 / 31-32 | forces a GC into most runs, so the median now shows GC |
| `-Xmx7350m` + report thread counts | 67-92 mostly / 32-34 | mean 126 ms: more bimodal, not faster |
| native `ECO_GC_MINOR_THREADS=1` | 95-97 / 93-95 | 8 minor threads save only 9 ms per run at 3.3x the CPU |
| native `nursery_block_count=128` | 173-175 / 141-143 | 70 minors: the cost scales with how many times the live list is copied |
| native `nursery_block_count=512` | **35 / 32-34**, mean 33.0 | 1 cheap minor per run (2.5-3 ms), no promotion, fold 5.8 ms |
| native `nursery_block_count=1024` / `2048` | 34-36 / 32-34, mean 40 | as above. 2048 does fewer but bigger minors and has a higher RSS |

**Decomposition of the 86 → 35 ms (report: 84 → 31).**

| component | native default | JVM median run | difference |
|---|---:|---:|---:|
| minor GC inside the run | 47.6 | ~0 (paid in other runs: +26-50 ms mean) | **~48 ms, 94 % of the gap**: (c) nursery geometry plus (e) median-of-15 on a 1-2.5 GB G1 eden |
| fold slowdown from scattered copies | +4.5 (10.3 against 5.8) | 0 | ~4.5 ms: (c) placement by the parallel minor |
| range | 11.9 | 4-4.7 | ~7.5 ms: (b)/(d) scratch-vector template against inline cons |
| map (mutator) | ~14.9 | 15-17.7 | about −1.5 ms (native ahead) |
| check and fold (uncopied) | 6.9 | 10.6-11.7 | about −4 ms (native ahead) |
| **total** | **85.6** | **~34** | **~51** |

With the GC term removed (nb512), native beats the JVM's median by about 0-5 ms, and beats its mean
per run (43-85 ms depending on the collector) by 10-50 ms.

### 5. Classification of causes

1. **Minor GCs that copy a live 3 M-cell list, about twice per run (47.6 ms per run): (c).** eco's
   default nursery (eden 96 MB, growing to 192 MB) is smaller than one run's 104 MB of allocation,
   which is almost all live until the map returns. Each minor copies about 1.44 M objects (35 MB) and
   promotes about 0.34 M per run (never reclaimed: 116 MB of old gen after 14 runs). Parallel copying
   of a pointer chain scales badly: 1.2x for 8 threads. G1 has the same disease (50 % of steady-state
   wall in pauses, 67 % of CPU in steal/trim), but its eden is 10-25x larger.
2. **The measurement hides the JVM's GC: (e).** The median and fastest of 15 runs on a JVM that
   collects every 5-10 runs exclude the pauses. The bimodal medians (35 against 68-92) are just
   whether more than 7 of the 15 runs contain a pause. The report's 31 ms is a GC-free figure, and
   its mean is 61-126 ms. The config differences in RECIPE (repr.* off, kernelGcLeaf off) are not the
   cause: the JVM's GC-free mutator, with repr off, is no faster than native's with repr on.
3. **Placement after a parallel copy (fold 10.3 against 5.8 ms): (c).** The 8-worker LAB copy
   scatters the spine, and the serial fold pays cache misses.
4. **`List.range` through the scratch stack (12 against 4 ms): (d) and (b).** The out-of-line
   `eco_scratch_push_scalar` per element (`std::vector` ×2) followed by a copy into chunks costs
   6 ns per element. The JVM's plain `new ConsJ` loop with an inline TLAB bump costs 2 ns. This is not
   a JIT technique: the JVM backend simply does not use the scratch template.
5. **JIT techniques that do matter for the JVM's own mutator but buy no advantage over native here
   (a):** inlining of `tokenFor`, `addO`, `getTag`, `score` and `stringLength` into the loops (worth
   2.3x against `-Inline`); speculative exact-klass checks with uncommon traps (`checkcast ConsO`,
   `instanceof` chains reduced to one klass compare each); inline TLAB bump with `prefetchw` (worth 6x
   against `-UseTLAB`); OSR compiles of each loop. eco's AOT code already makes direct calls, bumps
   inline and reads the tag from the pointer, so the mutators come out level.
6. **Native codegen overheads visible but secondary: (d).** About 20 statepoint spill and reload
   moves around the `tokenFor` call in the map loop. Forwarding-header checks (`and 0x1f; cmp 0x1b`)
   on the chunk and backing every element. The bump pointer reloaded through `fs:` TLS on every cell
   of the link loop (4 loads and 1 store of allocator state per cell). `score` is not inlined into
   the fold. All of this sits inside a memory-bound loop: the map mutator is already level with C2.
7. **JVM representation advantages: (b).** Compact object headers make a cons cell 16 B against
   eco's 24 B, so a third less to copy and allocate per list cell. The JVM disadvantages: 40 % more
   bytes in total (boxed CustomO tokens) and the `kindOf` read of every token in `buildO`.
8. The report's hypothesis ("class per constructor + `instanceof`, profiled by C2") is **not
   supported**. There is one generic CustomO class. Dispatch is a tag field read after two klass
   checks, then a compare chain. The native `repr.*` passes *do* make the native token cheaper (no
   boxes, the tag in the pointer). They cannot reduce the dominant cost, the list spine that the GC
   copies.

### 6. What eco native would need (ranked by payoff for this workload)

1. **A nursery sized so that a run's peak live set is not copied twice: about −50 ms (86 → 33-35).**
   This is runtime config only, cheap and AOT: `nursery_block_count` 512 or more, measured
   (`heap-nb512.json`). It also halves RSS (707 → 405 MB) and cuts CPU 7x (314 → 46 ms per run).
   The general version is adaptive eden growth when survivors per minor are large. Today it grows
   once, to 192 MB, while the survivor rate is about 70x the "allocated" count. A HotSpot-style
   policy would size eden from the survival rate and the pause goal.
2. **Do not parallelise minors whose work is a single pointer chain: CPU 3.3x lower at +9 ms.**
   Cap the minor workers when steal aborts or idle spins dominate (527 K aborts, 265 K idle spins in
   27 minors), or copy serially and depth-first so the spine stays contiguous. That also recovers the
   4.5 ms fold locality loss. Cheap, runtime only.
3. **`List.range` (and the other Phase-1 scratch builders) for Ints: about −7 ms.** Inline the scratch
   push: keep the bits pointer, end and kinds in registers or a local, with no `std::vector` or TLS
   per element. Better, have `rangeHelp` (a known kernel shape) emit a direct chunk fill of
   `hi-lo+1` elements, or build cons cells inline as the JVM does. This is an AOT codegen/template
   change.
4. **Map loop: −1-3 ms.** Hoist the allocation-buffer pointer out of the link loop (keep the bump
   pointer in a register between safepoints). Hoist the forwarding checks of the input chunk and
   output backing out of the per-element path; EcoSpanTemplate already re-resolves after the
   callback, so it can be done once per chunk. Reduce statepoint spills by inlining `tokenFor`, a
   small leaf except for the Group allocation, into the map body. All AOT; none needs profile
   feedback.
5. **Smaller cons cells (16 B, as compact headers give the JVM): fewer bytes per copy.** This is a
   representation change with wide impact, listed for completeness. It is not needed to match the
   JVM here.

None of these needs a JIT or profile feedback. The only JIT-specific gains here are inlining and the
TLAB fast path, and eco already gets the same effect AOT.

### 7. Confidence and open points

- **Verified by experiment:** the per-phase native timings (uprobes, 14 runs, two configs); GC share
  and minor counts (exit statistics); the nursery-size effect (2-3 processes each, plus Δwall over 40
  extra runs); the JVM's mean against median (Δwall over 60 extra runs, two processes for G1 default
  with 60.7 and 84.5 ms, one each for the other collectors); the JVM phase split (harness, 60 runs per
  collector); every JVM ablation in §4 (2-3 processes each); the C2 assembly and inlining (PrintAssembly
  scope comments, perf in the same process); compact headers (PrintFlagsFinal and the 16-byte bumps).
- **Inferred:** why the 512-block nursery catches about 5x fewer survivors per minor (the GC point
  falls where the live set is mostly chunk backings, not result cons). I did not trace the region
  nursery's eden/flip policy to prove it. The fold slowdown being placement (consistent with identical
  code and the copy-only difference, but I did not measure cache misses). The JVM per-run allocation
  figure (about 144 MB) is computed from object sizes, not from JFR.
- The JVM phase harness calls the program's static methods from a different root, so its compile
  units differ slightly from the benchmark's. Its GC-free totals (29-34.5 ms) match the benchmark's
  fastest and median runs (28-35 ms).
- Place uprobes on `bench` by file offset (vaddr − 0x1000). `perf probe -x bench -a name=0xADDR`
  takes a file offset, and my first attempts with raw vaddrs landed mid-instruction and crashed the
  program. I then avoided `%return` probes on Elm functions: they replace the return address that
  eco's stackmap walk reads, and I did not test them separately. All `probe_bench:ctk_*` probes were
  removed afterwards.

---

## Appendix: string-search-affix-rope


Scratch: `W=/tmp/claude-1000/s/242787809827/scratchpad/jvmfast`, `O=$W/work/string-search-affix-rope`.
Every timed or profiled run was taken under `flock $W/heavy.lock`. Nothing under /work was edited.

### TL;DR

- **Why the JVM wins (148 vs 15 ms in steady state): a different algorithm in the runtime, not a JVM
  technique (bucket b).** The haystack is a left-deep rope about 252 nodes deep, because the rope is
  built by `acc ++ chunk` and nothing rebalances it. Native `startsWith` walks it from the root on
  every call: 253 steps of a generic segment walker, at about 62 instructions per step. Natively
  72 % of the time goes to that walk. Java `EStrs.startsWith`/`endsWith` call `flatOf()`. On a
  rope, that flattens the rope once into a 1 MiB `byte[]`, caches it in `ERope.flat`, and from then
  on compares the arrays with `Arrays.equals`, which is O(1) in the rope's depth. The JVM stays
  4.6x faster than native even under C1 only (`-XX:TieredStopAtLevel=1`) or with `-XX:-Inline`.
- **The report's hypothesis is correct.** It is a representation and caching choice in the Java
  kernel. The cached copy is the size of the haystack (1 MiB, byte form; 2 MiB if it were not
  ASCII). Natively the same policy already exists (M1, `searchHaystack`, StringOps.cpp:962-1001),
  but only `indexes`/`split` use it (and `contains` reads it when it exists). `startsWith`/`endsWith`
  never consult it.
- **Why this box gives 55-100 ms instead of the report's 14-24: two things, neither of them the CPU.**
  1. **The current Java runtime hashes at build, the report's evidently did not (≈ 38 ms of the 54).**
     `EStrs.append` → `composeTwo` hashes the 1,023-unit `dropRight`/`dropLeft` slices of each
     spoiled affix with a table-driven CRC32C (`crcBytes`). Native does the same hashing with the
     `crc32` instruction (4 % of native time). I disabled it in a patched copy of the jar
     (`-Dx.nohash=true`). Fastest runs went 54 → 14-16 ms (report: 14), affix-flat 132 → 58
     (report: 63/64) and affix-utf8 185 → 52 (report: 55/46). All three siblings land on the
     report's figures.
  2. **G1 eden growth with first-touch page faults (the median 55 ↔ 100 bimodality).** With hashing
     off, the default G1 still gives a median of 42-57 against a fastest of 14-16. Each of these
     removes it: `-XX:+AlwaysPreTouch` (15/14), `-Xmn1g` (15/14), SerialGC (17/16), ParallelGC
     (15/13). Page faults per process: 218 k by default against 14 k with `-Xmn1g`.
  - Not the cause: AVX-512 against AVX2 (`-XX:UseAVX=2`: 57/56 with hashing, 15/14 without, so no
    change), 12 compiler threads (`CICompilerCount=4` and the report's flags: 49/14), or
    re-flattening each round (the flattening happens once per timed run, when the haystack is
    rebuilt; see below).

### 1. The workload

`examples/benchmarks/src/Bench.elm:275`: `string-search-affix-rope`, which runs `StringSearch.benchAffix
StringSearch.Rope` for `size` rounds (native size 38,000). Source is `StringSearch.elm:264-296`:

```elm
benchAffix form rounds =
    let ( hay, extra ) = haystack form chunkLen chunks          -- built once per timed run
        ...
        round () =
            List.map (\p -> String.startsWith p hay) (prefixes ++ List.map spoilLast prefixes)
                ++ List.map (\s -> String.endsWith s hay) (suffixes ++ List.map spoilFirst suffixes)
                == [ True, True, False, False, True, True, False, False ]
    in countRounds rounds round == rounds
```

- The haystack is `text 4096 256` (`StringSearch.elm:96-97`):
  `List.foldl (\i acc -> acc ++ String.left 4080 fillerBase ++ chunkTail i) ""`, which is 1 Mi ASCII
  units. Natively, `append` copies until the left operand reaches `string_append_rope_min`
  (16 Ki units), and from then on every `++` is `makeRope(acc, chunk)` with no rebalancing
  (StringOps.hpp:582, StringOps.cpp:121-150). The result is a **left-deep chain**.
- Each round makes 4 `startsWith` calls (16 and 1,024 units, matching and spoiled) and 4 `endsWith`
  calls. It also builds the spoiled affixes (`String.dropRight 1 s ++ "Z"` and
  `"Z" ++ String.dropLeft 1 s`, 1,024 units each) and two 4-element lists, and compares them with a
  literal list.
- The fixed cost per run is negligible: size 1 runs in 0-1 ms on both backends. All the time is
  per round.

Measured on this machine (fresh process each, ms median/fastest, native 3/11, JVM 20/15):

| workload (size) | native | JVM as built | JVM, build hash off (`-Dx.nohash`) | report native → JVM |
|---|---:|---:|---:|---|
| affix-rope (38,000) | 148/145, 149/145 | 99/55, 101/55, 55/54, 97/55 | 56/16, 57/14, 56/15; with `-Xmn1g`: 15/14 | 148 → 22/24, fastest 14 |
| affix-flat (55,000) | 114/113 | 133/132, 137/135 | 61/58 | 126 → 63/64 |
| affix-utf8 (130,000) | 98/98 | 185/183, 186/185 | 54/52 | 101 → 55/46 |
| affix-rope, scaling | 1: 0/0, 1,000: 5/5, 76,000: 339/317 | 1: 1/0, 1,000: 3/2, 76,000: 111/109 | | |

Per round: native rope 3.9 µs, flat 2.07 µs, UTF-8 0.75 µs. JVM as built: rope 1.45 µs, flat
2.4 µs, UTF-8 1.4 µs. JVM with hashing off: rope 0.39 µs, UTF-8 0.40 µs.
**On this box the JVM is SLOWER than native on affix-flat and affix-utf8.** That is the hashing
regression, which applies to all three; rope still wins because of its native walk.

### 2. Native side

#### Where the cycles go

Command: `flock $W/heavy.lock $W/tools/native-perf.sh $O/nat string-search-affix-rope=38000`

```
71.98%  Elm::StringOps::forEachSegmentFrom<unitsEqualAt ...>          (the rope walk)
 3.64%  Elm::crc32c::runHw<Units8>                                     (build hash of the spoiled affixes)
 2.46%  Elm::StringOps::unitRun
 2.01%  [kernel]
 1.79%  Elm::StringOps::NeedleRun::NeedleRun
 1.26%  __eco_list_append_k0
 1.06%  Elm::alloc::ListCursor::advanceSpine
 1.00%  forEachSegmentFrom<...>::{lambda(void*, unsigned long)#1}     (the leaf memcmp callback)
 0.98%  List_map_$_3214,  0.95% List_map_$_3212, ... (Elm code, all < 1 %)
```

#### What startsWith executes per call (counted, not inferred)

`startsWith` → `unitRun(str)` fails for a rope → `NeedleRun nd(prefix)` → `unitsEqualAt(str, 0, nd.run)`
→ `forEachSegmentFrom(str, 0, m, …)` (StringOps.hpp:1006-1093). That is a general in-order walk
with an explicit stack of `{obj, start}` items. Each item popped is tag-checked. A rope node
resolves **both** children (`Allocator::resolveFast`, which loads the child's header to test for
`Tag_Forward`), reads the left child's size, pushes the right child if it overlaps the range, and
pushes the left child. There is no "descend to offset" fast path. Seeking offset 0 of a left-deep
chain therefore visits every node on the spine.

uprobes on the loop head (file offset 0x4a3986) and on `startsWith`/`endsWith`, at size 1,000
(`sudo perf stat -e probe_bench:…`):

```
1,020,000  loop iterations      4,000 startsWith      4,000 endsWith
```

That is **1,020 walk steps per round = 4 × 253 (startsWith, the whole left spine) + 4 × 2
(endsWith: the 1,024-unit suffix lies in the root's right child, the last chunk)**. The rope holds
252 internal nodes.

`perf stat` of one run of 38,000 rounds: 3.42 G user instructions, 640 M cycles, **IPC 5.35**,
4.0 M L1D misses. The ~252 nodes fit in L1/L2, and the walk is instruction-bound and
dependent-load-bound, not cache-missing. Per round, 72 % of 3.9 µs is 2.8 µs, over 1,020 steps:
**≈ 2.75 ns ≈ 9-10 cycles and ≈ 62 instructions per step**.

#### The hot loop (perf annotate -M intel, `$O/nat.annotate.txt`; % = samples)

```
 0.95  4a4940: test   al,0x1                       ; stack.pop(): `more` vector empty?
 1.28  4a4944: add    rbx,-1                       ; --n
 1.44  4a4948: mov    [rsp+0x458],rbx              ;   n lives in memory (spilled across the loop)
 2.49  4a4957: mov    r14,[rsp+rax*1+0x58]         ; it.obj   (inline stack inl[64] on the C++ stack)
 1.09  4a495c: mov    rax,[rsp+rax*1+0x60]         ; it.start
 1.07  4a498b: mov    [rsp+0x8],rax
 1.28  4a4990: cmp    rax,rbp                      ; if (it.start >= end) break
 1.30  4a4999: mov    eax,[r14]                    ; header of the node
 0.97  4a499c: and    eax,0x1f
 4.08  4a499f: cmp    eax,0x10                     ; tag != Tag_StringRope -> leaf()
 1.99  4a49a4: mov    rsi,[r14+0x8]                ; r->left (HPointer)
 0.56  4a49a8: test   sil,0x4                      ; embedded-constant assert path
 1.94  4a49b5: movabs rax,0x7ffffffffff
 2.85  4a49bf: and    rbp,rax                      ; hpToAddr(left)
 2.63  4a49c2: mov    eax,[rbp+0x0]                ; *** left child's header (dependent load)
10.51  4a49c5: and    eax,0x1f                     ;     (the sample lands on the consumer of the load)
 5.19  4a49c8: cmp    eax,0x1b                     ; Tag_Forward? (resolveFast)
 3.18  4a49d1: mov    rsi,[r14+0x10]               ; r->right
 2.46  4a49ec: and    r15,rax                      ; hpToAddr(right)
 3.67  4a49ef: mov    eax,[r15]                    ; *** right child's header, loaded although the
 5.08  4a49f2: and    eax,0x1f                     ;     right child is never used on this path
 0.91  4a49f5: cmp    eax,0x1b                     ; Tag_Forward?
 4.64  4a49fa: test   rbp,rbp
 0.15  4a49ff: mov    eax,[rbp+0x4]                ; leftLen = left->size
 1.46  4a4a59: add    r13,[rsp+0x8]                ; mid = start + leftLen
 1.50  4a4a63: cmp    r13,[rsp+0x18]               ; mid < end ? (no: right not pushed)
 3.08  4a4ad9: cmp    r13,[rsp+0x20]               ; mid > off ? -> push left
 0.86  4a4af7: cmp    rcx,rbp                      ; push(): `more` vector empty?
 1.11  4a4b04: cmp    rax,0x3f                     ; n < 64 ?
 2.67  4a4b0e: mov    [rsp+0x458],rcx              ; ++n (store)
 0.34  4a4b1a: mov    [rsp+rax*1+0x58],r13         ; inl[n].obj
 1.25  4a4b24: mov    [rsp+rax*1+0x60],rcx         ; inl[n].start
 1.47  4a4c10: mov    rbx,[rsp+0x458]              ; reload n, more.begin, more.end
 1.05  4a4c18: mov    r15,[rsp+0x460]
 2.63  4a4c20: mov    r12,[rsp+0x468]
 0.96  4a4c28: cmp    r15,r12                      ; stack.empty()
 0.27  4a4c2e: test   rbx,rbx
       4a4c31: jne    4a4940
```

My reading: there are no calls, no allocation, no GC barriers and no Elm-codegen overhead here.
This is C++ runtime code (`-O2`). The cost has three sources. (1) The algorithm is O(depth) per
call. (2) The walk is generic: it pushes each child and pops it again through memory (`n`, `begin`
and `end` of the two-level stack are spilled and reloaded on every iteration). (3) It loads the
**right** child's header for a forwarding check that this path never needs. Per step that comes to
about 62 instructions, ≈ 13 loads (4 of them dependent heap loads: node header, left/right
pointers, child headers) and ≈ 5 stores.

#### Experiment: does `String.concat` give a shallower rope? (no, and it exposes a bug)

I built a variant in `$O/var` (a copy of src with a `RopeBal` form whose haystack is
`String.concat` of the same 256 chunks; same frozen tools). Native: 145/145, against 148/145 for the
`++` rope. uprobe count: **1,032 steps per round** (= 4 × 257 + 4 × 2), so it is still a left-deep
chain. The cause is in `buildBalancedRope` (StringOps.cpp:585-625), which merges while
`rawSize(top) <= rawSize(next)` (`if (rawSize(top) > rawSize(next)) break;`). With equal-sized
parts the single new part is never larger than the accumulated rope, so every part merges into it
and the tree degenerates into a chain. The comment says "while the top entry is no longer than the
one below it the two are joined. Joining like-sized neighbours keeps the tree balanced". A binary
counter needs "merge while top ≥ next". This bug does not affect this benchmark, but `concat`/`join`
of more than 128 Ki units do not produce the balanced tree they claim.

#### GC (native)

From the exit statistics (`$O/nat-string-search-affix-rope.out`), over 3 + 11 runs: 1,074 MB
allocated (≈ 2 KB and 2 objects per round: the two 1 Ki-unit spoiled affixes), 26 minor GCs,
**11.6 ms total GC** (≈ 0.8 ms per 148 ms run, about 0.5 %). GC plays no part here.

### 3. JVM side

#### Java kernel

`String.startsWith` → `eco.kernel.elm.String.startsWith` → `EStrs.startsWith`
(runtime/jvm/src/eco/runtime/EStrs.java:1678-1700):

```java
return regionEq(flatOf(s), 0, flatOf(prefix), 0, m);       // endsWith: regionEq(flatOf(s), n - m, ...)
```

`flatOf(rope)` → `flat(ERope)` (EStrs.java:529-562). It returns `r.flat` if that is set. Otherwise
it flattens iteratively into a new `byte[n]` (the rope is `ALL_BYTES`) or `char[n]`, and stores it
in `r.flat`. `regionEq` is `Arrays.equals(byte[],…)` (EStrs.java:1517-1531). The class comment
(EStrs.java:37) says so: "A rope read by index is flattened once and the copy is cached in the node."

- **Cost of the cache:** one `byte[1,048,576]` per haystack (2 MiB as `char[]` for non-ASCII). That
  is +100 % over the rope's own leaf bytes, and it lives as long as the rope. It is made once per
  timed run, because the haystack is rebuilt in every run: a 1 MiB arraycopy of ≈ 0.1 ms against a
  15 ms run, so it does not show in the profile (`EStrs.fill` 0.07-0.2 % of samples).
- The JVM's rope also differs in shape: `APPEND_COPY_MAX` = 128 Ki flat copies come first, then
  one node per append (≈ 224 deep). This does not matter, because it is never walked after the
  first flatten.

#### What C2 made of the affix test (`$O/jvmnh2.asm.txt`, `List_map_$_3212` C2, `-Dx.nohash -Xmn1g`)

`startsWith` is inlined into the `List.map` loop. For the rope haystack it comes down to a klass
check, a load of the `flat` field, a null check and a compressed-oop decode, then a call to the
`vectorizedMismatch` stub:

```
cmp    r8d, 18207            ; {metadata('eco/runtime/ERope')}   klass check of the haystack
jne    ...                   ;   (EStr / Empty elsewhere)
mov    rsi, qword ptr [rsp + 24]
mov    r10d, dword ptr [rsi + 28]   ; ERope.flat  (narrow oop)      - EStrs::flat@12 (line 534)
test   r10d, r10d
je     ...                   ; null -> flatten() out of line (first call only)
lea    r8, [r12 + 8*r10]     ; decode
...                          ; Arrays.equals range checks, length compare
movabs r10, ...              ; {runtime_call Stub::vectorizedMismatch_stub}
call   r10                   ;   - Arrays::equals@44 / EStrs::regionEq@56 / EStrs::startsWith@35
```

That is ≈ 10 instructions plus one stub call per affix test, independent of the rope's depth,
against ≈ 253 × 62 ≈ 15,700 instructions natively.

#### Profiles

As built (`jvm-perf.sh $O/jvm2 … -- print EStrs::append`):

```
39.07%  EStrs.append      (with crcBytes inlined via composeTwo -> composeRaw -> crcRun)
37.20%  EStrs.rawCompute  (crcBytes)
 6.79%  Bench_lambda_2366$cap        3.15% vectorizedMismatch_stub      1.91% List_map_$_3212
```

JFR hot methods: `EStrs.crcBytes` **82.1 %**. The CRC loop (`$O/jvm2.asm.txt`, C2 `EStrs::append`)
is slicing-by-16 over 8 units per iteration: ≈ 45 instructions, 10 table loads (`xor eax, dword ptr
[rdi + 4*r11 + 7180]` …) and a safepoint poll per 8 units. That is ≈ 0.5 ns/unit, against
≈ 0.08 ns/unit for native `crc32c::runHw` (the SSE4.2 `crc32` instruction). The JDK's `CRC32C`
intrinsic cannot be used directly, because the value hash is CRC32C over UTF-16LE byte pairs and
the byte form would first have to be widened. `-Dx.widemin=256` (patched knob: use the widening +
intrinsic path from 256 units up) changed nothing (55/53).

The spoiled strings are hashed because `append` (EStrs.java:1028-1046) calls `composeTwo(a, b, …,
unknown=true)`. `composeTwo` hashes the long unhashed part (`hashRaw(x)` → `rawCompute`, or
`composeRaw` → `crcRun(hx, y)`). The 1,023-unit `dropRight`/`dropLeft` slice is new every round, so
each round reads 2 × 1,023 units through the table. Natively `append` does the same (policy 4,
StringOps.hpp:582-597), but with hardware CRC.

With build hashing off (`$O/jvmnh.top.txt`): `Bench_lambda_2366$cap` 33.5 % (the spoiled-affix
construction: `String.slice` → `EStrs.copyRange` → append. The samples are allocation zeroing
`vmovdqu8 ymmword ptr [rsi] {k7}, ymm0` (AVX-512VL masked store) and `prefetchw`),
`List_map_$_3212`/`_3214` 25.5 % (the inlined affix tests), `vectorizedMismatch_stub` 10.4 %,
G1 7-13 %, kernel 6 %. The JVM allocates ≈ 10 KB per round (JFR: `byte[]` 72 %, `ConsO` 27 %;
G1 log: ≈ 400 MB per run), against native's 2 KB.

#### GC (JVM)

`-Xlog:gc` (`$O/nohash-gc1.log`): 20 young pauses per process, 0.8-7.5 ms each, almost all during
warm-up. G1 grows the young generation step by step up to 1.9 GB. The last expansion means 1.2 GB
of new eden regions are touched for the first time during the timed runs: **218 k page faults**
(`perf stat`), against 14 k with `-Xmn1g`. That is the 15 → 40-57 ms median penalty. GC pause
time itself is small.

### 4. Attribution by experiment

JVM ablations, rope, size 38,000, warm-up 20 / runs 15, one fresh process each, ms median/fastest.
The patched jar is `$O/patch/bench-x.jar`: today's `EStrs.java` with two static knobs,
`-Dx.nohash=true` (`composeTwo` returns 0, so nothing is hashed at build) and `-Dx.widemin`.

| config | median/fastest |
|---|---:|
| as built, default G1 | 55/54, 99/55, 101/55, 97/55 |
| as built, `-Xmn1g` | 55/55 |
| as built, `-Xmn1g -XX:UseAVX=2` | 57/56 |
| as built, `-Dx.widemin=256` | 55/53 |
| nohash, default G1 | 57/14, 56/15, 56/16, 42/15 |
| nohash, report flags `-Xmx7350m -XX:ParallelGCThreads=10 -XX:ConcGCThreads=3 -XX:CICompilerCount=4` | 49/14 |
| nohash, `-XX:+AlwaysPreTouch` | 15/14 |
| nohash, `-Xmn1g` | 16/16, 15/14 |
| nohash, `-XX:+UseSerialGC` / `-XX:+UseParallelGC` | 17/16 / 15/13 |
| nohash, `-Xmn1g -XX:-DoEscapeAnalysis` | 15/14 |
| nohash, `-Xmn1g -XX:-UseVectorizedMismatchIntrinsic` | 16/15 |
| nohash, `-Xmn1g -XX:UseAVX=2` | 15/14 |
| nohash, `-Xmn1g -XX:-Inline` | 32/31 |
| nohash, `-Xmn1g -XX:TieredStopAtLevel=1` (C1 only) | 32/31 |
| **native** | **148/145** |

Decomposition:

- **This box's JVM against the report (54-100 against 14-24):** ≈ 38 ms is the table-driven CRC32C
  build hash of the spoiled affixes (a source difference: the runtime jar md5 is `8bb2582d…` here
  against `7bcd05d9…` in the report; the sync made today's sources). 0-45 ms in the median is G1
  eden first-touch page faults. The remaining ≈ 15 ms equals the report's figure. The CPU (AVX-512
  against AVX2) and the compiler-thread count make no measurable difference.
- **Native 148 against JVM 15 (both doing the same hashing *work*, the JVM's no-hash variant
  standing in for "hash done cheaply"):**
  - ≈ 107 ms (72 %, 2.8 µs/round) is the O(depth) rope walk in native `startsWith`, against O(1)
    in the JVM through the cached flat copy. **Bucket (b).**
  - The remaining native ≈ 41 ms (1.1 µs/round: list building, spoiled-affix allocation, kernel
    entry, `NeedleRun`/`unitRun`, CRC) against the JVM's ≈ 15 ms (0.39 µs/round) is a further ≈ 2.7x.
    Of the JVM's lead there, roughly half needs C2 inlining and compilation: `-XX:-Inline` and C1
    give 32 ms. That is bucket (a), inlining kernels across the boundary, and I did not dissect it
    further here (the affix-utf8 sibling isolates it: native 0.75 µs/round against JVM 0.40).
  - Escape analysis, the vectorized-mismatch intrinsic and AVX-512 contribute nothing measurable.

### 5. Classification

| cause | bucket | evidence |
|---|---|---|
| Java `startsWith`/`endsWith` flatten a rope once and cache it in `ERope.flat`; then O(1) `Arrays.equals` | **(b)** | EStrs.java:1678-1700, 529-562; C2 asm loads `ERope.flat` [+28]; still 32 ms under C1/no-inline |
| Native `startsWith` seeks offset 0 by a generic segment walk, O(depth) = 253 steps, ≈ 62 instr/step, on a degenerate rope | **(b)** native algorithm, plus inefficiency in the C++ walker (resolves both children, stack through memory) | uprobe count 1,020 steps/round; annotate above; 72 % of samples |
| Ropes built by `++` are never rebalanced; `buildBalancedRope` (concat/join) is a chain too (inverted comparison) | (b), native bug | variant `RopeBal`: 1,032 steps/round |
| JVM runtime hashes spoiled affixes at build with table CRC32C, 6x slower than native `crc32` | (b), *against* the JVM; a source change since the report | `-Dx.nohash` 54 → 14-16; JFR 82 % `crcBytes` |
| G1 young-gen growth and first-touch page faults during timed runs | (c)/(e) | AlwaysPreTouch/`-Xmn1g`/Serial/Parallel remove it; 218 k against 14 k faults |
| Remaining ≈ 2.7x on per-round glue (lists, small kernels) | (a) inlining across the kernel boundary, partly; (d) not analysed | `-XX:-Inline`/C1 15 → 32 |
| Native GC | (c), negligible | 11.6 ms over 14 runs |

### 6. What eco native would need (ranked for this workload)

1. **Make `startsWith`/`endsWith` independent of rope depth (≈ −107 ms of 148, to ≈ 41 ms).** Any
   of these:
   - (a) Use M1's flat cache. `cachedFlatHaystack` costs nothing and allocates nothing. Or apply
     `searchHaystack`'s "second search of the same rope flattens" rule. The JVM does exactly this,
     with the same memory price (+1 MiB here). The rule exists natively already, for
     `indexes`/`split`. **Legitimacy:** the benchmark was written (plans/string-rope-search-in-place.md
     W0/§2.3) to measure *in-place* rope affix tests with an O(h) seek. A cached flat copy turns
     that into a flat-string benchmark, as the JVM already has. It is a legitimate runtime policy
     (V8 flattens cons strings too, as the M1 comment says), but it is not "in place", and the
     JVM's figure should be read as "rope with a flat cache".
   - (b) Keep it in place and make the seek cheap. A dedicated descent (`while rope: node = off <
     leftLen ? left : right`) with no stack pushes and no forwarding check on the child not taken
     would cost ≈ 10 instructions and one dependent load per level, about 5-6x cheaper per level.
     It is still O(depth): 4 × 253 levels ≈ 0.5 µs/round, ≈ 20 ms.
   - (c) Bound the depth. Rebalance in `makeRope` when the height exceeds about 2·log2(leaves), or
     rebalance on first search. Then the seek is ≈ 9 levels: ≈ 1 % of today's walk, with no extra
     memory. Fix `buildBalancedRope`'s comparison (merge while `top >= next`) in the same change.
   All three are cheap AOT/runtime changes. None needs a JIT.
2. **The remaining ≈ 2.7x (41 → 15 ms) on per-round glue.** It is common to all three affix
   workloads and is better analysed on affix-utf8 (native 0.75 against JVM 0.40 µs/round). Part of
   it is what C2's inlining across the kernel boundary buys (the JVM loses it with `-XX:-Inline`).
3. For the JVM rather than native: the build hash at `append` should not cost 38 ms on the JVM.
   Options: widen in bigger blocks into the `CRC32C` intrinsic, use a byte-form CRC with
   precomputed zero-byte interleave tables, or skip the hash for strings that are never compared.
   Today it makes the JVM 1.3-1.9x *slower* than native on affix-flat and affix-utf8.

### 7. Confidence and open points

- **Verified by experiment:** the per-call walk length (uprobes); the 72 % share of the walk; IPC and
  instruction count; the hash cost and that removing it reproduces the report's numbers for all
  three siblings; the G1 page-fault mode; that AVX2 against AVX-512, compiler threads and escape
  analysis do not matter; the JVM's O(1) path in the C2 asm; `buildBalancedRope` producing a chain.
- **Inferred:** that the report's runtime did not hash at build. The jar md5 differs and the numbers
  match with hashing off, but git is not available and the old jar is gone, so I cannot point to
  the commit. The fix gains in §6 are estimates from the per-step cost, not measured on a modified
  runtime (I did not rebuild the native runtime).
- Not analysed: why the JVM allocates ≈ 10 KB/round against native's 2 KB (likely less hoisting of
  `prefixes`/`suffixes`, or `dropRight` copying through `copyRange` instead of sharing), and the
  per-round glue gap (item 2).

Artifacts: `$O/nat.annotate.txt`, `$O/nat.top.txt`, `$O/jvm.top.txt`, `$O/jvm2.top.txt`,
`$O/jvm2.asm.txt` (CRC loop), `$O/jvmnh.top.txt`, `$O/jvmnh.asm.txt`, `$O/jvmnh2.asm.txt` (affix
test), `$O/nohash-gc1.log`, `$O/pf1.err`, `$O/pf2.err`, `$O/patch/` (patched EStrs + jar),
`$O/var/` (RopeBal variant source and native binary).
