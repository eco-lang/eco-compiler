# Type descriptors (1R): cost and object-level locality — measurements, 2026-12-21

Tree: snapshot `sid-t3`. Compilers: `BK=/work/build/compiler/build-kernel/bin`, `eco-sid-t3` (typeDescs off),
`eco-sid-t3-td` (the same source built with typeDescs on). Backend: `/work/build/runtime/src/codegen/{eco-boot-native,ecoc,eco-run}`.
Arms: **off** = `names.stable` off (legacy counter names and ids); **keys** = default (stable keys plus the densify pass, the s4 scheme);
**descs** = `names.typeDescs` on (1R descriptors).

## Part A: cost

### A1. Cold self-compile (5 interleaved rounds, rotated order, `eco-sid-t3` on the live tree)

| arm | wall median (min..max) s | user s | front end s | mono s | MLIR s | RSS GB | minor GC | major GC | output bytes |
|---|---|---|---|---|---|---|---|---|---|
| keys  | 61.05 (60.67..62.37) | 97.51 | 20.30 | 24.40 | 8.80 | 7.66 | 1900 | 8 | 16,982,439 |
| descs | 61.06 (60.87..61.84) | 96.74 | 20.10 | 24.30 | 9.30 | 7.69 | 1907 | 8 | 17,873,342 (+5.2 %) |
| off   | 60.40 (59.28..60.90) | 96.17 | 20.30 | 23.60 | 8.90 | 7.66 | 1814 | 8 | 15,857,676 |

Checks, all passed:
- Each arm's 5 outputs are byte-identical.
- keys equals `$BK/sid-t3.mlir`, and descs equals `$BK/sid-t3-td.mlir`.
- 0 `[gc-stats] SIG` lines in any stderr.

Load was below 1 when the run started. During the runs the 1-minute load was 1.2-1.9, from the compiler's own threads (user time is greater than wall time).

**Reading:**
- descs and keys have equal wall time.
- The MLIR phase is about +0.5 s for descs. Its ranges overlap, so this is suggestive only.
- Output is +0.89 MB.
- off is about 0.6 s faster, mostly in mono.

### A2. Backend lowering of the self-compile (3 interleaved rounds, `eco-boot-native`, `/usr/bin/time -v`)

| | keys (`sid-t3.mlir`) | descs (`sid-t3-td.mlir`) |
|---|---|---|
| wall median (min..max) | 54.26 s (52.16..54.28) | 54.07 s (53.90..54.66) |
| MLIR lowering pipeline (median) | 3.69 s | 3.74 s |
| EcoToLLVMPass, which includes TypeDescOpLowering or TypeTableOpLowering | 1.39 s (1.36..1.45) | 1.52 s (1.48..1.55) |
| EcoDensifyTypeIdsPass | 20.7 ms (20.6..21.1) | 2.4 ms (2.3..2.6; a no-op) |
| executable bytes | 120,373,656 | 123,941,104 (**+3,567,448, +2.96 %**) |
| `__eco_type_*` symbols | 3 (none are descriptors) | 10,551 (10,549 descriptors + roots + root_count) |
| type-info global bytes (`nm -S`) | 736,557 (types/fields/ctors/meta/meta_items arrays + 4,397 `__eco_typestr_N`) | 1,725,492 (descriptors 1,641,096 + roots 84,392) = **2.34×** |

Both arms lowered to byte-identical executables in every round.

Sections that differ (`size -A`):

| section | keys | descs | Δ |
|---|---|---|---|
| .data | 808 | 1,641,912 | +1,641,104 (descriptors are writable) |
| .rela.dyn | 2,847,984 | 4,996,080 | **+2,148,096** (+89,504 relative relocations under PIE) |
| .rodata | 2,775,896 | 2,023,032 | −752,864 (old tables) |
| .data.rel.ro | 1,082,768 | 1,131,856 | +49,088 |
| .text | 34,925,779 | 34,928,659 | +2,880 |

The size cost is 2.3× in type data, plus a relocation cost about as large as the descriptors themselves. That relocation cost is absent under musl-static, which was not measured.

### A3. Start-up (`--version`, 30 runs per arm, interleaved, page cache warm)

| | keys `eco-sid-t3` | descs `eco-sid-t3-td` |
|---|---|---|
| process wall median (min..max) | 12.02 ms (9.58..17.89) | 18.00 ms (15.30..23.22), **+6.0 ms** |
| registration call, timed in gdb from breakpoint to `finish` (10 runs each; gdb overhead included in both) | `eco_register_type_graph` 0.91 ms (0.62..1.70) | `eco_register_type_descs` **5.77 ms** (5.32..9.34) |
| ld.so relative relocations (`LD_DEBUG=statistics`) | 155,761 | 245,265 |
| ld.so relocation time | ~1.1-1.4 M cycles | ~1.4-2.5 M cycles (≈ +0.1 ms) |

So about 4.9 ms of the 6 ms is `registerTypeDescs` on 10.5k types (design estimate: under 1 ms), and about 0.1 ms is dynamic relocation. The rest is noise or page faults on the 1.6 MB of written `.data`.
- perf is unavailable (`perf_event_paranoid`=3), and the runtime has no timer around registration.
- The stdout difference between arms is only the timing lines in the GC statistics.

### A4. Runtime on the paths that use type ids (native AOT, `--optimize --debug`; 5 interleaved rounds, rotated)

| program | what | off (keys) median (min..max) | descs median (min..max) | Δ | output equal |
|---|---|---|---|---|---|
| DbgRec | 10^6 `Debug.toString` of a 3-field record | 0.535 s (0.523..0.550) | 0.553 s (0.538..0.592) | +3.4 % | yes |
| DbgRec, 10 extra rounds | same | 0.538 s (0.515..0.554) | 0.543 s (0.519..0.568) | +0.9 % | yes |
| DbgCustom | 10^6 `Debug.toString` of a 3-ctor custom type | 0.718 s (0.703..0.733) | 0.720 s (0.711..0.738) | +0.2 % | yes |
| DynRT | 3·10^7 `Dynamic.to (Dynamic.from x)`, record + custom (6·10^7 round trips) | 0.799 s (0.778..0.806) | 0.801 s (0.773..0.828) | +0.3 % | yes |
| EqBench | 10^7 × (record `==` + custom `==`) | 0.351 s (0.342..0.360) | 0.350 s (0.345..0.359) | −0.5 % | yes |

All differences are inside the min..max overlap. The first DbgRec +3.4 % did not reproduce in 10 more rounds (+0.9 %). **No measurable per-use cost.**
- EqBench's lowered code uses no type id; it is included for completeness.
- The front end emits `eco.type_id` at 1 / 1 / 4 / 0 sites in these programs.

## Part B: locality (probe: `Main` + `ProbeA/B/C`, 48 probe functions; at the LLVM level, 212 functions with bodies and 96 types)

The probe is generated by `/tmp/stable-ids/meas/b/gen/gen.py`.
- Each module has 16 functions: 8 records and 8 customs, with `Debug.toString` on each, `Debug.log` in 4, capturing `List.map` lambdas in 6, and `Dynamic.to (Dynamic.from v) == Ok v` in 4.
- **No ports.** A port program does not run under `eco-run`, and level 3 needs it to.

Levels:
- **FE**: `ecoc --emit=mlir` text, split per top-level op.
- **LL**: `ecoc --emit=mlir-llvm --exe-reachability`, split per `llvm.func`.
  - "str#" = the function differs only in `__eco_str_N` numbering, after literals are renamed by content.
  - "distinct" = it differs only in the printer's module-wide `distinct[N]` alias-scope numbering.
- **JIT**: `eco-run --eager --optimize --cache-dir=C`, before on a cold cache and then after, with `ECO_RUN_CACHE_REPORT`. Misses are attributed through `ecoc --emit=unit-plan` membership.

### B1. Add one record type `{ newfld2 : Int, newtag2 : String }` used by one new `Debug.toString` in `ProbeB.fb5`

The graph dump (`ECO_DUMP_TYPE_GRAPH`) shows the new type at runtime id 12 of 97, so 84 types shift rank. It was chosen from 8 candidates for its early key. The edit also adds one string literal, `"t"`, which becomes `__eco_str_68` of 149.

| arm | FE functions changed / 361 | FE module ops | LL changed / 212: raw = after normalisation + str# | JIT code units missed / total (+ data unit) |
|---|---|---|---|---|
| off   | 34 (1 edit + 33 id shifts) | `eco.type_table` changed | 36 = **34** + 2 | **36** / 191 (34 type-id, 2 str#) + data |
| keys  | **1** | `eco.type_table` changed | 56 = **51** + 5 | **55** / 192 (50 type-id or edit, 5 str#) + data |
| descs | **1** | +1 `eco.type_desc`, nothing else | 29 = **1** + 28 | **30** / 192 (1 edit, 28 str#, `__eco_init_globals`) + data |

**descs, every changed function explained:**
- `ProbeB_fb5` is the edit.
- 28 functions differ only in `__eco_str_N`. This is exactly the set of literal-bearing functions that reference a number ≥ 68 (29 including fb5).
- The LL module ops that change are the new descriptor global, `__eco_type_roots` (`[96→97 x ptr]`) and `__eco_type_root_count`.
- `__eco_init_globals` has identical LL text but missed in the JIT. The likely cause is that its unit carries the `__eco_type_roots` declaration, whose type grew to `[97 x ptr]` (inferred, not dumped).
- In the keys arm, the 51 changed LL bodies differ in integer constants (the densified ranks): 26 only in constants, 23 in constants and str#, and 2 changed in length (the edit and one other).
- No hit unit contained a changed function in any arm.
- Program output was identical before and after and across arms, and the keys and descs type graphs are byte-identical.

### B2. descs arm only

| edit | functions (LL) | changed for a real reason | changed only by the audited effect | JIT code misses / total | data slices missed | verdict |
|---|---|---|---|---|---|---|
| (a) one literal added to `Main.report`, the first **user** function with literals (`__eco_str_8`; the module's first literal user is library `Path_fromPosixString`) | 212 | 1 (`Main_report`) | **51** str# (exactly the literal-bearing functions referencing ≥ the insertion number; 57 functions bear literals) | 52 / 193 (1 real, 51 str#) | 1/1 | **H1 confirmed** |
| (b1) 800 generated literal functions (3,674 globals, 2 data slices); one literal added to `ProbeMany.g5` | 213 | 2 (`run`, and `g5`, no longer inlined) | 50 str# | 52 / 194 | 2/2 | H1 again; both slices are confounded by renumbering |
| (b2) same 3,674-global probe; add one new record type only (no literal; the descriptor lands at global #1,887 of slice 0, in LL module order) | 213 | 1 (`fb5`) | 0 functions | 2 / 193 (fb5, `__eco_init_globals`) | **2/2**: slice 1 missed with none of its globals changed | **H2 confirmed** |
| (c) a new `List.map (\x -> x * n + 77)` user in `ProbeC.fc2` (ProbeC is emitted first) | 212 → 217 (+5 new) | 1 (fc2) + 5 new (map spec, lambda, hoist, sat, wrapper) | 0 from E1. 14 bodies (13 `List_map` specs + `__eco_list_append_k0`) differ only in `distinct[N]` print numbering, which per-unit lowering does not see: their units **hit** | 6 / 197, all new or edited | 1/1 | **E1 not triggered.** No `_fast_evaluator` stamp changed outside fc2 (FE: 1 function changed). `List.map` is specialised per lambda here, so no layout group was shared. |

Order of globals in the LL module (b): eval layouts, `__eco_str_case_*`, `__eco_str_N` (1–1,795), CAFs, descriptors (1,812–1,907), roots, then `__eco_strlit$` slots. So any new descriptor or literal shifts the 2,000 boundary. H2 on the compiler's own module was not needed (b2 shows it directly) and was not run.

## Commands

```
# A1
bash /tmp/stable-ids/timing/run2.sh; python3 /tmp/stable-ids/timing/extract2.py /tmp/stable-ids/timing/t3
# A2  (/tmp/stable-ids/meas/a2/run.sh)
/usr/bin/time -v eco-boot-native $BK/sid-t3{,-td}.mlir -o <arm>-r<r>.exe ; size -A ; nm -S | python sum
# A3  (/tmp/stable-ids/meas/a3/run.py, reg.gdb.py)
$BK/eco-sid-t3{,-td} --version ; LD_DEBUG=statistics ... ; FN=eco_register_type_{graph,descs} gdb -batch -x reg.gdb.py <exe>
# A4  (/tmp/stable-ids/meas/a4/run.py)
$BK/eco-sid-t3 make src/<P>.elm --optimize --debug [--config /tmp/stable-ids/typedescs-on.json] \
  --local-package eco/system=/work/system-kernel --local-package eco/experimental=/work/experimental-kernel --builddir=bd-<P>-<arm> --output=out/<P>-<arm>.mlir
eco-boot-native out/<P>-<arm>.mlir -o out/<P>-<arm>.exe
# B  (/tmp/stable-ids/meas/b/gen/{gen.py,build.sh,cmp.py,jit.sh,attr.py})
gen.py <dir>/src [newtype=... | lam=ProbeC | many=800 [early=5]]
build.sh <dir> <off|keys|descs> <tag>   # make as above with names-off.json / default / typedescs-on.json,
                                        # then ecoc --emit=mlir (FE) and ecoc --emit=mlir-llvm --exe-reachability (LL)
cmp.py before.txt after.txt list ; ecoc --emit=unit-plan edit.mlir
ECO_RUN_CACHE_REPORT=<f> ECO_DUMP_TYPE_GRAPH=<g> eco-run --eager --optimize --cache-dir=<C> <tag>-<arm>.mlir   # before, then after
attr.py cmp.txt cache-report unit-plan
```

## Scratch left behind (not deleted)

| path | size |
|---|---|
| /tmp/stable-ids/timing/t3 (A1 outputs) | 243 MB |
| /tmp/stable-ids/meas/a2 (6 executables, nm dumps, stats) | 726 MB |
| /tmp/stable-ids/meas/a3 | 20 KB |
| /tmp/stable-ids/meas/a4 (sources, build dirs, executables) | 204 MB |
| /tmp/stable-ids/meas/b (gen/, b1/, b2a/, b2b/, b2c/, cand/: sources, builds, dumps, JIT caches, reports) | 136 MB |
| /tmp/stable-ids/trash (moved-aside eco-stuff and failed first attempts; added to) | — |

One deviation: I ran `rm -rf` once on a directory I had just copied (`/tmp/stable-ids/meas/b/b2a/base`). It did not prompt, and nothing else was affected.
