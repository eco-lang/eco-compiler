# Hot loop swapping: measurements (phase 8.5)

Record of `plans/eco-run-tiering-08x5-loop-swapping.md`, 2026-12-19. One run per arm (two for the
self-compile), `eco-run-tiertest`, `--no-cache`, `--tier=on` with the default detector
(count-loops), base level `-O0`; the quiet gate passed before every row (busy CPUs 0.02 to 0.15).
Every row's output was checked. All rows are in `runs.csv`. `src/OneLongCall.elm` is the new
separator; `LongCalls` is phase 6.5's (`benchmarks/eco-run-tiering-detect/src`).

Arms: **off** (step 08's behaviour), **check** (`ECO_RUN_TIER_TEST_SWAP=check`: swap sites in
tier-0 code, nothing ever armed), **on** (`=on`: loop entries in tier-1 objects, units armed).

| workload | off | check | on | untiered -O0 / -O2 |
|---|---|---|---|---|
| OneLongCall, s wall | 8.53 | 8.59 | **5.15** (1 transfer) | 8.56 / 5.28 |
| LongCalls, s wall | 5.54 | 5.56 | **5.13** (1 transfer) | 8.56 / 5.20 |
| optimized self-compile, s wall (2 runs) | 105.66, 105.50 | 106.67, 106.87 | 108.74, 110.54 | |
| the same, user+sys CPU s | 266.4, 265.6 | 268.3, 268.3 | 294.8, 298.9 | |
| Bench jit-core, whole-list geomean ms | 91.87 | 91.83 | 94.23 | |
| the same, held-out half | 76.59 | 77.64 | 79.77 | |
| Hello build, s wall / CPU s | 31.27 / 108.4 | not run | 31.84 / 111.1 | |

Self-compile detail: 6,863 sites in 3,050 units; tier-0 text 43.51 MB to 45.02 MB (+3.5 %);
903 or 904 units armed, **123 and 108 transfers**; tier-1 text 2.98 MB to 5.52 MB (+85 %); tier
lowering 33.0 s to 55.3 s and 32.5 s to 56.0 s. Peak RSS 10.80 / 10.66 / 10.67 GB.

Bench detail (medians are whole milliseconds, so a single workload's difference below about 5 %
is not a result): 1,772 sites in 606 units over the 26 workloads, tier-0 text +2.9 %, tier-1 text
287 KB to 644 KB, 59 transfers in all, tier lowering 3.98 s to 7.73 s.

| workload, ms | off | check | on | transfers |
|---|---|---|---|---|
| array-map-captured | 33 | 28 | 33 | 5 |
| list-fold | 62 | 51 | 61 | 2 |
| kernel-callbacks | 93 | 94 | 95 | 0 |
| list-map | 52 | 56 | 63 | 1 |
| json | 72 | 69 | 73 | 0 |
| dc-list-mapn (over the ops cap, control) | 155 | 155 | 156 | 0 |

Reading: swapping moves a long-running loop out of tier-0 code (OneLongCall -40 %, LongCalls
-7 %), and nothing else gains: the self-compile takes about a hundred transfers in a hundred
seconds and is 3 to 5 % slower in wall time and 11 to 12 % in CPU, because every tier-1 object is
lowered with a clone per admitted loop. The check alone costs about 1 % on the self-compile and
nothing measurable on Bench's whole list.
