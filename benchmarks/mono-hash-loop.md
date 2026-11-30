# Mono hash loop (2026-11-28)

Follows the Mono hash census (`local-dev/mono-hash-census/summary.txt`): `Mono.Intern` and the widen memo bucket on the
coarse spec hash (custom types hash by name *lengths*; MVar ids are merged) but compare exactly, so an intern probe
did 7.34 failed `==` compares and a widen probe 48.1.

Base: committed TH7c (snapshot `tt-base3`, binary `eco-optR3B`). Each experiment: patch, snapshot `try-mh-<ID>`,
build, Mono unit tests (39), 3+3 interleaved cold self-compiles against R3B, perf + DWARF split, restore `tt-base3`.
Patches: `local-dev/mono-hash-loop/patches/MH{1,2,3}.py`, diffs `local-dev/mono-hash-loop/<ID>/step.patch`,
runs in `local-dev/typetable-hash-loop/<ID>/`.

| ID | change | lines | wall (median) | vs R3B same set | mono phase | hashCons (main-thread DWARF) | output |
|---|---|---:|---:|---:|---:|---:|---|
| MH0 | R3B vs an identical copy (noise) | 0 | 69.02 vs 69.09 | −0.1 % | 29.5 vs 29.6 | 6.68 % | identical |
| MH1 | widen memo buckets an MVar by its id | 16 | 68.92 vs 69.18 | −0.4 % (noise) | 29.1 vs 29.4 | 6.26 % (widen 0.82→0.66 %) | identical |
| MH2 | third, exact 17-bit hash in every composite; exact tables bucket on it | 120 | 63.30 vs 69.07 | **−8.4 %** | 23.9 vs 29.4 | 2.31 % | identical |
| MH3 | Intern + widen memo on `Kv` (eco value hash, `==`) — stand-in for Hashed children | 30 | 64.16 vs 69.68 | **−7.9 %** | 24.7 vs 29.9 | 3.34 % | identical |

All builds green, 39/39 tests, fixed point, `out.mlir` and `.ecot/.eci` byte-identical to base. GC unchanged in all
(minors ~1,510, gc 3.4 s). RSS within noise (MH2 +55 MB, MH3 −90 MB; MH0 spread ~100 MB).

Notes
- MH2 includes MH1 (its exact hash hashes an MVar by id), so MH1+MH2 was not run separately.
- The gain is all in the mono phase (−5.5 s of 29.4 s, −19 %). The profile attributes about 1,200 main-thread samples
  (~4.5 % of them) to hashCons; the timer shows −8 %, so samples under-count it.
- MH2's remaining hashCons cost is half `Dict_get` (the HashMap bucket spine); MH3's is the per-probe hash walk
  (`Hasher::boxed`/`string`/`mix`, ~1.3 % of all samples) — what storing the hash in `Hashed` children would save.
- MH2 narrows layout and spec hashes from 26 to 18 bits; `Mono_layoutMap` stayed at 1.07 %, so no harm seen.
- Not run: the name-content hash for `mCustom` (layout.member still does 0.585 failed compares per lookup; layoutMap ~1 %).

## Round 2 (2026-11-29), base MH3 applied (snapshot `mh3-applied`, compiler `eco-optMH3b`)

| ID | change | wall (median) vs MH3b, same set | mono phase | profile | output |
|---|---|---:|---:|---|---|
| MH5 | EraseWrappers' `eraseTypeRemember` memo on `Kv` | 64.28 vs 64.51 (−0.4 %, noise) | 24.6 vs 24.8 | erase 0.28 → 0.50 % | identical, 39/39 tests |
| MH4 | `MonoType` children are `Hashed MonoType` (eager slots; 39 src + 44 test files, by a subagent) | 64.54 vs 63.89 (+1.0 %) | 24.8 vs 24.7 | hashCons 3.34 → 2.04 %, `Hasher::boxed` 1.36 → 0.86 % | identical, 194/194 tests |
| MH6 | lazy constructor hash slots (runtime/codegen/front end only, applied to nothing) | 63.59 vs 63.56 (+0.0 %) | 24.3 vs 24.4 | — | identical (the compiler builds no `Hash.hashed (Ctor ...)`) |

- MH5: the spec hash was already adequate for this memo (0.35 failed compares per lookup), so the per-probe value-hash
  walk costs more than the collisions it removes.
- MH4: the probe walk of the *children* is gone, but Intern still keys `Kv` on the plain top word, so each probe still
  hashes the top node's own fields (module and type-name Strings), and construction now hashes them once more into the
  slot (`eco_hash_walk`). The `Hash.value` unwraps and extra `List.map Hash.value` allocations eat the rest. Untested
  follow-up: key the tables by `Hash.hashed mt` (free for a slotted node), so a probe reads the slot and walks nothing.
- MH6: a Custom's/Record's slot is 0 until the hash is first read. `viewHash` fills it (`fillSlots`, ValueHash.cpp):
  an explicit stack, a walk that meets an empty child slot pushes the child and retries, so each node is hashed once,
  from its children's stored hashes, without deep recursion; relaxed 32-bit store as for Strings. Readers updated:
  `unwrapHashedViews` (Utils.cpp), the inline read (`expandHashedHashMarkers`, cold call on a loaded 0); the P1 census
  masks the slot; `generateHashedConstruct` stores 0 (`ctorHashOps` left in place, now unused). Unit suite 3,195/3,195
  incl. two new tests (fill = eager hash, children first, `==` fills; a 200,000-long chain), Hash E2E 14/14 native + JS.
  License re-audit lines for Eco.FNV.hash/hashed and the Utils.cpp kernels. Invariants HEAP_090, HEAP_SNAPSHOT_001,
  CGEN_095/097 would need amending if it lands. Code: snapshot `try-mh-MH6`, `local-dev/mono-hash-loop/MH6/step.patch`.

## Round 3 (2026-11-29): MH7 on mh56-applied (MH3 + MH5 + MH6 kept)

Base compiler M56 = eco-optM56 built from snapshot `mh56-applied`; MH7 is compiled BY eco-optM56, so the
compiler's own `Hash.hashed (Ctor ...)` get MH6's lazy slots. Three cold self-compiles interleaved.

| ID | change | wall (median) | mono | RSS | output |
|---|---|---:|---:|---:|---|
| M56 | base | 63.53 s | 24.6 s | 6.63 GB | — |
| MH7 | MH4's `Hashed MonoType` children + Intern's Kv tables keyed by `Mono.hashChild mt` | 62.34 s (**−1.9 %**) | 23.8 s | 6.73 GB | byte-identical, fixed point |

Tests: MH4's 28 files, 176/176. Profile: hashCons 2.45 %, widen 0.33 %, erase 0.34 %; `Hasher::boxed` 0.66 %
(MH3 1.36, MH4 0.86), `viewHash` 0.13 %, `Eco_Kernel_FNV_hashed` 0.04 %, fillSlots below 0.04 %. Keying by
the Hashed turns MH4's +1.0 % into a win: the probe reads the top node's slot, and with lazy slots nothing is
hashed at construction. Code: snapshot `try-mh-MH7`, `local-dev/mono-hash-loop/MH7/step.patch`, `MH7-files/`.

## Round 4 (2026-11-29): lazy Hashed in five more places

Base: snapshot `try-mh-MH7`, compiler `eco-optMH7`. Each experiment was benchmarked alone, one after
another, with nothing else running: three cold self-compiles interleaved with MH7, then a 999 Hz
profile. All five produce byte-identical output, reach a fixed point and pass their tests. MH12's
first set overlapped other work (+2.0 %) and is discarded; the rerun below replaces it.

| ID | Change | Wall (vs MH7) | Mono | RSS | Tests | Verdict |
|---|---|---|---|---|---|---|
| MH10 | AbiCloning fingerprint holds `Hashed MonoType` | 62.42 vs 63.62 s (−1.9 %) | 23.7 vs 24.1 s | flat | 205/205 | win (fp 0.73 % → 0.11 %) |
| MH8 | spec keys via `Hashed` instead of `toComparableMonoType` | 62.57 vs 62.72 s (−0.2 %) | 22.9 vs 23.8 s | −94 MB | 65/65 | flat (mono −0.9 s, pcb +0.4 s) |
| MH12 | EraseWrappers memo keyed by `Mono.hashChild` | 62.81 vs 62.93 s (−0.2 %) | 24.0 vs 23.8 s | flat | 14/14 | flat |
| MH11 | Data.HashMap retired (layout map on KeyedTable) | 64.18 vs 64.02 s (+0.2 %) | 24.3 vs 24.6 s | flat | 59/59 | flat; retires HashMap |
| MH9 | typechecker types as `Hashed TNode` | 65.18 vs 63.60 s (+2.5 %) | 23.9 vs 24.2 s | +920 MB | 208/208 | loss (pcb +1.8 s) |

### Round 4 applied (2026-11-29): MH8 + MH10 + MH11 + MH12, Data.HashMap removed

**Superseded by the R4B rerun below**: `eco-optR4A` was built by TH7c (pre-MH6 code generation), not MH7.
R4B, built by MH7: 62.89 vs MH7 64.40 s (−2.3 %), mono 23.7 vs 24.5 s, RSS 6.66 vs 6.76 GB, fixed point.

Snapshot `mh-r4-applied`, compiler `eco-optR4A`. MH8 and MH10 each added a `Mono.specKeyType`; MH8's
single-pass version is kept. 305/305 unit tests. R4A and MH7 compile the tree to byte-identical
MLIR, each deterministic. (The script's "fixed point: DIFF" compared against ecoR4A.mlir, which a
hand-run fe-loop-build made with eco-opt-prev → TH7c, not MH7.)

| arm | wall | pcb | mono | mlir | RSS |
|---|---|---|---|---|---|
| R4A | 62.43 s | 21.0 s | 23.0 s | 10.4 s | 6.68 GB |
| MH7 | 63.98 s | 21.0 s | 24.4 s | 10.2 s | 6.75 GB |

Wall −1.55 s (−2.4 %), all in mono (−1.4 s); RSS −72 MB.

## Round 5 (2026-11-29): the packed hash on composite MonoTypes

Base: snapshot `mh-r4-applied`, compiler `eco-optR4B` (built by MH7). Experiments built by R4B, run one after
another with nothing else running, 3 cold self-compiles interleaved with R4B each. All deterministic, fixed
point, byte-identical.

| ID | Change | Wall (vs R4B) | Mono | Tests | Verdict |
|---|---|---|---|---|---|
| MH13 | spec half removed (`specHashOf`, `annoHash`, packing); 26-bit layout hash kept | 62.37 vs 62.29 s (+0.1 %) | 23.3 vs 23.5 s | 921/921 | flat |
| MH14 | no hash field at all (on MH13); `eqKeyLayout` = `==` then the walk; 93 files rewritten | 61.96 vs 62.26 s (−0.5 %) | 22.6 vs 23.6 s | 5352/5352 | flat, mono −1.0 s |

Profile shares under the probe roots are unchanged (8.3 % for both, 8.4 % R4B). MH14 leaves
`MonoLayoutIntegrity.expectLayoutsCanonical` (MONO_014 hash check) with nothing to check; delete it if MH14 is kept.

MH14 applied (2026-11-29): live tree = snapshot `mh14-applied` (MH14 plus `expectLayoutsCanonical` and its test group deleted; MonoLayoutIntegrityTest 513/0).

## plans/hashed-result-workers.md (2026-11-29): `$hashed` workers and the call-site spine

Compiler `eco-optHSW1` (built by MH14), tree = `mh14-applied` plus the plan. Measured with the same
compiler, `ECO_HASHED_SPINE` on and off, each workload in its own process, 5 interleaved rounds:
hashed-build 213 vs 885 ms (-75.9 %), hashed-spine 460 vs 521 ms (-11.7 %), traverse-hashed 14 vs
19 ms (-26.3 %), the other hash workloads flat. Self-compile vs MH14, 3 interleaved rounds: 64.34 vs
63.93 s (+0.6 %, noise; the compiler promotes nothing), output byte-identical, fixed point. Details in
the plan, section 3.

Full gate + heap-validate gate on `hsw-applied` (2026-11-29, `local-dev/mono-hash-loop/gate-hsw/`), all
green: JIT E2E 3197, elm-tests 22210 + 918, bootstrap, AOT 277, JS 267 + 35, overrides 25, stress 114;
validate unit 3198, E2E 3198, stress 114.
