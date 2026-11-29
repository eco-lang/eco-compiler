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
