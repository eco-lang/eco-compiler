# TypeTable hashing loop: experiment protocol

This loop runs experiments on how `IR/Typed/TypeTable.elm` finds a type's id. Each one is measured the way that
matters for compile time: **the compiler containing the change builds itself, and that self-build is what we
time.** Every experiment also records the code it compiles to and analyses the work that code does, so the next
experiments can be designed from what was learned.

**Aim:** put TypeTable on eco's built-in `Kv` and value hash with the same work as today's
`Data.HashMap` + `hashT`, or less. Every number here is native. Never measure on the JS build.

**Lineage:** follows `benchmarks/fe-opt-loop.md` (entries `p5r` / `ttvar`, base 69.44 s) and the Kv plan's step 5.3
(`plans/kv-stores-and-interning.md`; fe-opt-loop "Step 5.3 (TypeTable on `Kv`) was measured and reverted"). The
commands are fe-opt-loop's §2, unchanged except where noted.

## 0. What is known going in

- **Today (`hashT` + `Data.HashMap`):**
  - one cold self-compile files 372,447 types;
  - `hashT` visits 41.4 M nodes, about 111 per filing, because it walks the whole type every time;
  - there are 163 k distinct types;
  - TypeTable hashing is about 2.05 s of CPU (2,054 samples at 999 Hz) of a 69.4 s wall.
- **Kv, generic hash (Kv plan step 5.3):** +9.6 s parse/check/build. The value hash stops after 256 items or 16
  levels (`kMaxItems`, `kMaxDepth` in `runtime/src/allocator/ValueHash.cpp`). One `Can.Type` node uses about
  3–5 items, so a typical type is only partly hashed. Types that share a long prefix collide, and each collision
  costs a deep `==` (`eqHelp` 2.6 → 6.0 %, `dictEq` 1.5 %).
- **Kv with child-id keys** (one lookup per node per filing): +8 s. **One native `Hash.hash` per node over the
  child hashes:** +4.7 s. Both show that a native call per node costs more than `hashT`'s inline arithmetic.
- **Types carry their hash (`Hashed`, `p5r`):** the lookup itself became free (2,054 → 4 samples). But every type
  built, filed or not, paid for the hash, and the extra live data cost GC time: +2.3 % overall.
- **Solver-variable memo (`ttvar`):** flat. It skips 47 % of filings but only 23 % of the hashing, and a hit still
  walks the type once in `==`.

The open costs fall into four groups:

1. **Hash quality:** a full walk or a bounded one.
2. **Where the hash lives:** computed at every lookup, or stored in the key.
3. **How it is computed:** the generic walker, which dispatches on run-time tags, or code specialised to the
   key's type.
4. **Interning:** the table and its probes both use interned types, so a lookup is an index, not a structural
   search.

## 1. The experiments

One experiment per iteration, named `TH<n>`. **Every experiment starts from the base tree** (`tt-base`), not from
the previous experiment. Experiments test ideas; none of them is kept along the way. A winner is re-applied
deliberately at the end.

| id | change | question it answers | outcome |
|---|---|---|---|
| TH0 | none: `Data.HashMap` + `hashT`, measured with all artifacts | what the optimum to beat does, instruction by instruction | base: 70.05 s, pcb 21.7 s |
| TH0c | census build, untimed: bucket lengths, `==` calls and nodes compared on hits and misses, and how many **distinct heap objects** the 372 k filings refer to, by producer (variable memo, `stampArrowRoots`, `PostSolve`, LocalOpt) | how much sharing an intern table or a stored hash could use | done: hashT 2 collisions; `==` 27 M nodes; names 39 % |
| TH1 | `Data.HashMap` with the generic, **bounded** value hash in place of `hashT` | the cost of the bound, with the container fixed | loss: pcb +1.0 s (36,746 collisions) |
| TH2 | `Data.HashMap` with the generic value hash **unbounded** (an experiment-only kernel entry) | generic walker against `hashT` at equal hash quality | loss: pcb +0.6 s |
| TH3 | `Kv` with `hashT` passed in (experiment-only `Kv.getHashed` / `Kv.insertHashed` over the existing `insertWithHash`) | `Kv`'s trie against `Data.HashMap`'s buckets, with the hash fixed | flat |
| TH4 | `Kv (Can.Type Name)` as it is: the drop-in, step 5.3 re-measured on today's tree | the drop-in's total, split by TH1–TH3 | loss: pcb +3.8 s, wall +5.6 % |
| TH5 | `Kv` with a **specialised `eco.hash`**: for a key of known type, codegen emits a typed walker with no tag dispatch, no `resolve` or slot-kind lookups, a home module hashed as 3 names, and no bound | can the built-in hash match `hashT` | proxy run: pcb −0.6 s |
| TH6 | **stored hash where types are shared:** hash once per distinct object at its source (the variable memo or stamping), not per type built; key on `Hashed` in `Kv` | does storing the hash pay when only shared objects pay for it | dropped (census) |
| TH7a | **interning with `Hashed`:** the `Interned` / `Interner` API of `plans/kv-stores-and-interning.md` E.2, rebuilt in `system-kernel-cpp/src` beside `HashedSet` (the spike's `KvSpike/Interned.elm` is gone). The typed graph's types get a mirror node type with `Interned` children, interned bottom-up where `stampArrowRoots` builds them, with a per-module interner. `intern` probes with `Hash.hash`, which reads the children's stored hashes, so the cost is proportional to the node's own fields and is never bounded. A `Hashed` is made only on a miss. TypeTable is keyed on `Interned.id`, with an id → row map (an `Int`-keyed `Kv`) that keeps today's first-filing row order and `.ecot` bytes. `Can.Type` and the solver's temporaries stay plain. Types without an id (LocalOpt-derived, decoded) take the structural path | does interning at stamping beat hashing at filing. The spike says interning on arrival loses (309 vs 286 ns) and pays only through reuse (28 ns per lookup on interned keys) | loss: pcb +2.3 s |
| TH7b | TH7a plus **reuse per solver variable:** a root variable's interned type is remembered when first stamped, and later nodes with that variable and the same input type reuse it without a probe | does the sharing TH0c counts turn into skipped probes | flat in time, RSS −9.7 %; encoder −56 % |
| TH7c | TH7b with the memo and the encoder's table as `Array`s by root variable, one `resolveVariable` per node | does cheap bookkeeping make interning pay | **win: wall −2.6 %, RSS −567 MB** |
| TH7d | TH7c, and annotations stamped and interned, looked up by name | do the `Meta`-less filings matter | win, ≈ TH7c (wall −2.5 %, pcb −1.1 s) |
| TH8 | TH5, with `eco.hash` of a String inline from its slot | is the name hash's call its cost | = TH5 (pcb −0.6 s); the cost is `fmix32` |
| TH9 | stand-in: `Kv` fed TH5's typed hash (the end state of a generated typed `eco.hash`) | does `Kv` reach TH5 with a typed hash | = TH5 (870 samples) |

**Order:** TH0, TH0c, TH1, TH2, TH3, TH4. Then TH5, TH6, TH7a and TH7b are designed from what those show, in an
order the results set. TH7b comes after TH7a. After each analysis, new experiments are added to the table, or listed ones dropped, with the
reason, as `TH<n>`.

**What each comparison isolates:**

- TH1 − TH2: the cost of the bound.
- TH2 − TH0: the generic walker against the specialised one.
- TH3 − TH0: the container.
- TH4 against TH1 + TH3: whether the drop-in's cost is just those parts added up.

**Byte identity is required of every experiment.** The table's ids and row order must equal today's (first
filing order), so `.ecot` and `out.mlir` stay byte-identical. TH7a and TH7b remap interned ids to rows in filing
order to keep this.

## 2. The loop: one iteration per experiment

**Snapshots replace git** (`benchmarks/lss-loop-snap.sh`, as in fe-opt-loop §1). Names are prefixed `tt-`:
`tt-base` is the starting tree, and `try-tt-TH<n>` is an experiment's tree. Each experiment's record lives in
`local-dev/typetable-hash-loop/TH<n>/`:

| file | contents |
|---|---|
| `step.patch` | `lss-loop-snap.sh diff tt-base try-tt-TH<n>` |
| `tree.tgz` | the touched source files, so the experiment can be re-applied |
| `mlir.txt` | the text MLIR of TypeTable's lookup path: `intern`, the hash, the map's get and insert, `==` on `Can.Type` |
| `llvm.ll` | the same functions as LLVM IR after optimisation |
| `asm.txt` | `objdump -d --no-show-raw-insn` of those functions in the linked binary |
| `perf.txt` | the profile: top functions, and a `perf annotate` of each lookup-path function above 0.1 % |
| `census.txt` | counters from a separate census build, when the experiment has one |
| `times.tsv` | the timed runs of the experiment and of the base |

**Phase 0 (once): the base.**

1. `lss-loop-snap.sh snap tt-base "typetable-hash-loop base"`.
2. Build the base compiler as fe-opt-loop Phase 1.3/1.4 does, so that `bin/eco-optTH0` is the current tree's
   compiler at its fixed point.

**Phase 1: implement and build (untimed).**

1. `lss-loop-snap.sh verify tt-base`: the tree must be the base before anything is changed.
2. Implement the experiment.
3. Type-check (`elm make` of `Terminal/Main.elm`). Write a `TypeTableTest` test for any new table behaviour,
   with a negative control.
4. `lss-loop-snap.sh snap try-tt-TH<n> "..."`, then write `step.patch` and `tree.tgz`.
5. Compile the changed source with the base compiler to `bin/ecoTH<n>.mlir`, then lower it to `bin/eco-optTH<n>`.
6. Self-compile once with the candidate (fixed point), and run elm-tests (`cmake --build build --target elm-tests`,
   once, tee'd).

**Phase 2: artifacts (untimed).**

- **MLIR:** one self-compile with `--text-mlir`; extract the lookup-path functions with their callees.
- **LLVM IR:** `eco-boot-native --emit=llvm` of the same `.mlir`; extract those functions.
- **Assembly:** `objdump -d --disassemble=<symbol>` on `bin/eco-optTH<n>`, for every lookup-path symbol (the names
  come from `nm`, for example `Compiler_IR_Typed_TypeTable_hashT_$_26660`).
- **Census** (experiments that change what is hashed or compared): a separate build with counters. A census
  never runs inside a timed run.

**Phase 3: measure.** Three cold self-compiles of the candidate interleaved with three of the base, in one session
(the `p5r` / `ttvar` form):

- touch `~/.eco/0.2.0/packages/registry.dat` before each run;
- `ECO_MONO_ENGINE=solver ECO_MONO_LSS=1`, with `--stats`;
- nothing else runs on the machine.

Then the mechanical checks: the three outputs are identical, the candidate's output equals the base's
(`out.mlir` and every `.ecot`), and no crash. Then one profiled run of each (`sudo -n perf record -F 999 -g`,
the compiler run as `sudo -u dev`), written to `perf.txt`.

**Phase 4: analyse.** For the lookup path, write down the work per filing:

- nodes visited and bytes loaded;
- calls made, and how many of them leave Elm code;
- branches on run-time tags;
- allocations;
- `==` calls and the nodes they compare.

Compare each with TH0 and name where the experiment falls short of TH0, or of the best experiment so far. That
gap is the input to the next experiment.

**Phase 5: save and restore.**

1. Copy `bin/eco-optTH<n>`, `bin/ecoTH<n>.mlir` and the artifacts into `local-dev/typetable-hash-loop/TH<n>/`.
2. `lss-loop-snap.sh restore tt-base`, then `lss-loop-snap.sh verify tt-base` (and `cmake --preset build` if
   files were added).
3. Record the entry (§4).

**What is scored:**

- **Primary:** TypeTable lookup-path CPU (perf samples) and parse/check/build.
- **Then:** wall and GC time.
- **Verdict:** wall within the base's run-to-run spread counts as flat. A regression of about 5 % or more is
  flagged.

**Gates:** the full gate is not run inside the loop. Whatever is kept at the end owes the full gate before it is
committed, and the user commits.

## 3. Summary

| id | wall median (s) | Δ vs base | parse/check/build (s) | lookup-path samples | `==` samples | GC (s) | max RSS (kB) | identical | verdict |
|---|---|---|---|---|---|---|---|---|---|

## 4. Entries

(One entry per experiment, newest last: what changed, the runs, the work per filing from Phase 4, the shortfall
against TH0, and what it suggests next.)

**Method notes (2026-11-28, from TH0):**

- **Deviation from §2 Phase 1:** elm-tests (37 min a run) weren't run per experiment. Each experiment was checked
  instead by:
  - the native build's type check;
  - its fixed point;
  - byte-identical `out.mlir` and `eco-stuff` (`.ecot`/`.eci`) against TH0;
  - TH7 also type-checked with stock `elm make` against a scratch copy of the base sources.

  Whatever is carried forward owes elm-tests and the full gate.
- **Tooling:** `lss-loop-snap.sh` now also covers `system-kernel-cpp/src`, `system-kernel-cpp/tests` and
  `system-kernel-cpp/elm.json`. TH7 edits the last of these; it wasn't covered at first and had to be restored by
  hand. TH2's experiment-only audit lines live under `compiler/src`, so restores revert them.
- **Saved per experiment:** snapshots `try-tt-<id>` under `snapshots/lss-loop/`, and the patch scripts in
  `local-dev/typetable-hash-loop/patches/`. Each `local-dev/typetable-hash-loop/<id>/` holds `step.patch`, `bin/`
  (hard links to `eco-opt<id>` and `eco<id>.mlir`), `mlir.txt`, `llvm.ll`, `asm.txt`, `perf.txt`, `under*.txt`,
  `times.tsv` and `runs/`.

- **Noise.** TH0 against the previous base binary built from the same source, with identical output: wall 70.05 vs
  69.30 s, parse/check/build 21.7 vs 21.3 s. A difference of about 1 % in wall, or 0.4 s in parse/check/build, is
  noise.
- **Profiles.** The compiled Elm keeps frame pointers. The C++ runtime and kernels don't, so a frame-pointer profile
  stops at `eqHelp` and the hash kernels and can't attribute them to their Elm caller. For example, the frame-pointer
  inclusive cost of `TypeTable.intern` is 2.48 %, the DWARF one 3.78 %.
  - So every experiment also gets one DWARF-unwound profile (`tt-loop-dwarf.sh`, 250 Hz, 16 KiB stacks). Its
    `under.txt` lists the leaf functions of every sample with `TypeTable.intern` on the stack.
  - **The lookup-path cost is that count:** samples at 250 Hz, so 4 ms each.
- **Census.** The census build (`try-tt-TH0c`) counts, per lookup:
  - top-level filings and child lookups (a miss interns its children);
  - hits;
  - nodes hashed;
  - `==` work on hits;
  - false compares (hash collisions);
  - the rows.

### TH0: today's `Data.HashMap` + `hashT`

- **Runs** (3 interleaved with the previous base binary, which has the same source): wall median 70.05 s,
  parse/check/build 21.7 s, max RSS 7.37 GB. Fixed point, deterministic, `.ecot` identical.
- **Census (TH0c), one cold self-compile:**

  | | count |
  |---|---:|
  | typed graphs encoded (tables) | 284 |
  | top-level filings | 458,707 (390,570 hits, 85 %) |
  | child lookups (children of a missed type) | 318,758 (223,349 hits) |
  | distinct rows | 163,532, 88 nodes each on average |
  | nodes `hashT` walks | 41.4 M (27.1 M for top-level filings, 14.2 M for children: 34 %) |
  | nodes `==` walks on hits (upper bound) | 27.0 M |
  | `hashT` collisions (false compares) | **2** |

  Filings by size: 136 k are one node, 157 k are 2–7 nodes, and 15.8 k are 256–8,191 nodes (602 of them
  4,096–8,191).
- **Where the time goes (DWARF):** 991 samples under `intern` (about 4.0 s of CPU, 3.57 % of all samples):

  | share | what | symbols |
  |---:|---|---|
  | 39 % | name hashing | `Eco::Kernel::Hash::stringWithSeed` 323 + wrapper 28, `hashName` 23, `hashHome` 9 |
  | ~35 % | `==` on hits | `eqHelp` 109, `eqUnboxableSlot` 38, `resolveAndCompare` 34, `dictEq` 24, most of `resolve` 99 |
  | ~25 % | the walk | `hashT` 104, its record-field `Dict.foldl` 60, fold closures 52 + 22 |
  | <1 % | the map | `getHashed`, `insertNew`, `scanBucketBy`, the `Dict Int` |

- **The code** (`TH0/mlir.txt`, `llvm.ll`, `asm.txt`):
  - **`hashT`** is one function. It recurses directly on `TLambda` and `TTuple` children, through `List.foldl` on
    arguments, and through `Dict.foldl` on record fields.
  - **Per node:** a constant-or-pointer test on the word, a header load, a forwarding-pointer check (23
    `eco_follow_forward` sites), the constructor-tag load and a 6-way switch. Each child is a field load with its
    own forwarding check, and each recursive call goes through a GC statepoint (13 in the function).
  - **No allocation.** `mix` is inlined to `imul`/`add`/`and 0x3ffffff`.
  - **Every name** (`TVar`, `TType` name, each of a home module's 3 names, record field names) calls
    `Eco.Hash.string`. That is a C++ loop of two modulo steps per code unit, reading UTF-16 Strings through
    `charAt`, and it never reads the String's cached hash slot (HEAP_088).
- **Where TH0 is short of the optimum:**
  1. **Names are re-hashed character by character at every node of every filing**, though each String carries a
     cached CRC32C.
  2. **A hit compares the whole type with `==`.** The probe is a fresh object, never the stored one, so the
     same-object shortcut never fires: 27 M nodes compared.
  3. **A miss re-hashes every subtree from scratch** for its child lookups (14.2 M nodes, 34 % of the hashing),
     though the parent's walk already visited them.
  4. The hash itself is perfect (2 collisions), and the map's own cost is negligible. **The lever is the work per
     node, not the container.**

### TH1: `Data.HashMap` with the generic, bounded value hash

- **Change:** `hashType = Hash.hashBounded` (an experiment-only export of `Eco.Kernel.FNV.hash`), 40-line patch.
- **Runs:** wall 70.35 vs 69.79 s (+0.8 %, noise); **parse/check/build 22.6 vs 21.6 s (+1.0 s)**. Fixed point,
  `.ecot` identical.
- **Census (TH1c):** **36,746 false compares** (`hashT`: 2). Buckets hold up to 194 entries, and the rejected
  compares can walk up to 170 M nodes.
- **Where the time goes (DWARF):** 1,256 samples under `intern` (TH0: 991).
  - **Hashing fell from ~520 to ~100 samples:** `Hasher::boxed` 34, `string` 13, `mix` 12, `fmix32` 11, `dict` 6,
    plus part of `resolve`. The walker reads each String's stored hash instead of re-hashing its characters.
  - **Equality rose from ~230 to ~1,000 samples:** `resolve` 420, `eqHelp` 276, `resolveAndCompare` 127,
    `eqUnboxableSlot` 117, `dictEq` 73.
- **The code:** `intern` calls `eco_hash_value` (out of line; one `eco.hash` op in the MLIR). The C++ walker
  dispatches on run-time tags per field and calls `Allocator::resolve` per object.
- **Short of TH0:** the bound. It makes about 1 in 21 lookups compare against wrong entries, and those compares walk
  long equal prefixes. Per node, the generic walker hashes **faster** than `hashT`, because names cost one slot read.

### TH2: `Data.HashMap` with the generic value hash, no bound

- **Change:**
  - `ValueHash.cpp`: the walker's depth bound becomes a field, plus a new `eco_hash_value_full` with no item or
    depth bound.
  - FNV kernel: `Eco_Kernel_FNV_hashFull`, plus the JS twin.
  - `Hash.hashFull`, and `hashType = Hash.hashFull`.
  - Experiment-only audit lines for the pinned FNV kernels.
  - 158-line patch.
- **Runs:** wall 70.78 vs 69.66 s (+1.6 %); **parse/check/build 22.2 vs 21.6 s (+0.6 s)**. Fixed point, `.ecot`
  identical.
- **Where the time goes (DWARF):** 1,069 samples under `intern` (TH0: 991, TH1: 1,256).
  - **Equality is back to TH0's size**, ~190 samples: `eqHelp` 85, `eqUnboxableSlot` 45, `resolveAndCompare` 33,
    `dictEq` 23.
  - **Hashing is ~750 samples**, against ~590 for `hashT` with its name hashing:
    - `Allocator::resolve` 323, once per object walked;
    - `Hasher::boxed` 185, the run-time tag dispatch;
    - `string` 86;
    - `fmix32` 48, one finishing mix per String;
    - `mix` 34, `dict` 30, `slot` 24;
    - locating each String's slot: `isString` 23, `stringHashSlot` 19, `flatStringByteSize` 13, `hashFromRaw` 10.
- **Short of TH0:** at equal hash quality, the generic walker costs **~1.3× `hashT` per walk**. The overhead isn't
  the names, which are cheaper than `hashT`'s. It is the per-object `resolve` call (`hashT` inlines the forwarding
  check) and the per-field tag dispatch over the heap representation (constructor objects for the home module,
  the record `Dict`'s nodes, list cells).
- **What it suggests:** a typed walker that keeps the built-in name hash (TH5) should beat both.

### TH3: `Kv` given `hashT`'s hash

- **Change:** experiment-only `Kv.getHashed` / `Kv.insertHashed` over `Kv`'s existing `getEntry` /
  `insertWithHash`. TypeTable's `ids` become a `Kv (Can.Type Name) Int` fed `hashT`'s 26-bit hash. 112-line patch.
- **Runs:** wall 69.60 vs 69.80 s (−0.3 %); **parse/check/build 21.6 vs 21.7 s: flat**. Fixed point, `.ecot`
  identical.
- **Where the time goes (DWARF):** 1,008 samples under `intern` (TH0: 991), with the same shape as TH0:
  `stringWithSeed` 333 + 26, `hashT` 91, its folds 68 + 54 + 26, `hashName`/`hashHome` 49, equality ~190.
  - `Kv`'s own functions (`getHelp`, `insertHelp`) don't reach 1 % of the samples under `intern`.
- **Short of TH0:** nothing. **The container is not a cost.** With the same hash, `Kv` replaces `Data.HashMap` in
  TypeTable at no cost. What remains is supplying `Kv` a hash as good and as cheap as `hashT` without
  `Data.HashMap`'s caller-supplied-hash API: TH4, then TH5.

### TH4: `Kv (Can.Type Name)` as it is (the drop-in)

- **Change:** TypeTable's `ids` become a plain `Kv (Can.Type Name) Int` (`Kv.get` / `Kv.insert`, `Kv`'s own bounded
  value hash). `hashT` is no longer called. 71-line patch.
- **Runs:** wall 74.27 vs 70.36 s (**+5.6 %, over the flag line**); **parse/check/build 25.7 vs 21.9 s (+3.8
  s)**. Fixed point, `.ecot` identical. (The Kv plan's step 5.3 measured +9.6 s on the tree of the time.)
- **The code:** `intern` has **one** `eco.hash` op. The compiler merges the `get`'s and the `insert`'s hashes of
  `t` across the `internChildren` call, so the drop-in hashes a key once, as `getHashed` / `insertNew` do.
- **Where the time goes (DWARF):** 1,978 samples under `intern` (TH1: 1,256).
  - **About 1,500 are equality:** `resolve` 586, `eqHelp` 460, `eqUnboxableSlot` 188, `resolveAndCompare` 184,
    `dictEq` 128, plus `malloc`/`free` 92 from `eqHelp`'s work stack.
  - **Hashing is ~70.**
- **Short of TH0, in two parts:**
  1. **The bound's collisions**, as in TH1.
  2. **`Kv.insert` compares the new key with `==` against every entry of its collision bucket** (to replace an
     equal key), where `Data.HashMap.insertNew` just prepends.
  - So in TypeTable, **TH4's loss ≈ TH1's loss + insertion compares**. The trie itself costs nothing (TH3).
- **What it suggests:** `Kv` needs a hash without collisions on large types (TH2's quality, TH5's cost). Its
  collision list would then stay at length 1 and insertion would compare nothing.

### TH6: stored hash where types are shared, dropped

- **Why dropped (TH0c census, not built):**
  - **Little sharing to exploit.** The 458,707 top-level filings come from 411,671 stamped node types plus 7,082
    annotations: about 1.1 filings per stamped type. `stampArrowRoots` rebuilds every composite node per
    expression, so the objects aren't shared between expressions.
  - **A hash stored once per stamped type would save at most ~10 % of top-level hashing**, and nothing of the
    other two costs:
    - the `==` on hits (the probe is still a different object from the stored key);
    - the child re-hashing on misses (children aren't `Hashed`).
  - **A hash stored at every node is the rewritten Phase 5**, measured at +2.3 % (fe-opt-loop `p5r`).
- **Where the idea survives:** TH7b, which first makes the objects shared (a stamping memo per root variable) and
  then interns them.

### TH5 (proxy): `hashT`'s typed walk with the built-in String hash for names

- **Why a proxy:** the experiment as listed is a code generator change. `eco.hash` of a recursive custom type
  would emit a typed walker, where today it gives `HashWalk`, the generic C++ walker (`hashPlanFor`,
  `GenerateMlir/Expr.elm`).
  - What such a walker does per node is what `hashT` compiles to (a constructor switch on a known layout, field
    loads, a recursive call), plus the built-in hash per String.
  - So this round measures that code directly: `hashT` kept, and `hashName h n = mix h (Hash.hashBounded n)`
    (`eco.hash` at type `String`: the cached HEAP_088 slot) in place of `Eco.Hash.string`'s per-unit loop.
  - The map is unchanged (`Data.HashMap`). TH3 shows `Kv` would cost the same.
  - 49-line patch.
- **Runs:** wall 69.42 vs 69.87 s (−0.6 %); **parse/check/build 21.2 vs 21.8 s (−0.6 s)**. This is the first
  experiment below TH0, at the edge of the noise band. Fixed point, `.ecot` identical.
- **Where the time goes (DWARF):** 861 samples under `intern` (TH0: 991, −13 %).
  - **Name hashing fell from ~383 to ~234 samples:** `eco_hash_string` 77, `fmix32` 70, `Hasher::string` 47,
    `stringHashSlot` 19, `nonZero` 11, `StringOps::length` 10.
  - **The walk** (`hashT` 107, folds 56 + 42 + 29) **and equality** (~230: `eqHelp` 101, `resolveAndCompare` 38,
    `eqUnboxableSlot` 37, `dictEq` 19, part of `resolve` 122) **are TH0's.**
- **Short of the optimum:**
  1. **A name still costs an out-of-line `eco_hash_string` call.** It finds the slot from the String's form and
     length (`stringHashSlot`, `flatStringByteSize`) and then applies `fmix32`. An inline load of a slot at a
     known offset would be a few instructions.
  2. **Equality on hits and child re-hashing on misses are untouched.** TH5 makes each walk cheaper, but still
     walks every filing twice (hash, then `==`).
- **What it suggests:**
  - `eco.hash` at type `String` lowered to an inline slot read with an out-of-line fill.
  - The typed `eco.hash` for recursive custom types, which would let `Kv (Can.Type Name)` hash at TH5's cost with
    TH2's quality.

### TH7b: interning with `Hashed` at stamping, with a memo per root variable; TypeTable on interned ids

- **Change** (1,200-line patch, mostly the 19 encoder sites and the new code):
  - **`Interned` / `Interner` in eco/system** (`system-kernel-cpp/src/Interned.elm`), per Kv plan E.2:
    - `type Interned a = Interned Int (Hashed a)`;
    - an `Interner` is a `Kv a (Interned a)` plus an `Array` by id;
    - `intern` probes with the plain value and makes the `Hashed` copy only on a miss.
  - **`Compiler/IR/Typed/TypeIntern.elm`:**
    - a `Row` is a `Can.Type` constructor with its children as ids;
    - it keeps the whole arrow slot, so row equality is `==`;
    - `internType` interns bottom-up.
  - **`SolverRoots.stampAndInternNodes`** replaces `Compile.elm`'s per-node `stampArrowRoots`:
    - it stamps exactly as `stampArrowRoots` does, case for case, and interns each stamped node as it is built;
    - a memo per root variable (`Dict Int (List (input, stamped, id))`) hands back the same stamped object and
      id when a variable is met again with an equal input type, which is one pointer compare when the input is
      the solver memo's shared object;
    - it records each root variable's first stamped type and id (`TypeIds.byVar`).
  - **The typed `LocalGraph` carries `TypeIds`** (`Compile.elm` sets it on the optimized graph; decoded graphs get
    none).
  - **TypeTable:**
    - `internMeta tvar tipe`: if `tipe == byVar[tvar].type` (normally the same object), the interned id;
      otherwise `internType`;
    - then `fileGid`: an `Array` from interned id to table row, rows added children first in today's order;
    - **TypeTable no longer imports `Data.HashMap`**, and `hashT` is no longer called.
- **Runs:** wall 69.52 vs 69.44 s (+0.1 %); **parse/check/build 21.5 vs 21.6 s: flat**; **max RSS 6.67 vs 7.39 GB
  (−717 MB, −9.7 %)**. Fixed point, deterministic, **`.ecot` and `out.mlir` byte-identical to TH0's**.
  - The RSS fall comes from sharing: every expression of one root variable now holds one stamped type object, not
    a copy, and those objects live as long as the typed graphs.
- **Where the time goes (DWARF; TH0 re-profiled with the same splits: encode 993, stamp 458, total 1,451):**

  | side | TH0 | TH7b | what remains in TH7b |
  |---|---:|---:|---|
  | encode (`TypeTable.intern…`) | 993 | **431** | `internType` for filings without a usable variable, `Kv` probes, `resolve` |
  | stamp (`SolverRoots.stamp…`) | 458 | **1,125** | `Dict` memo and `byVar` (`balance` 159, `get` 84, `insertHelp` 51 + 18), `stampInternMiss` 70, `resolveVariable` 49 (twice per node), `Array.get` 49, `Kv` probes 39 + hashing ~70 |
  | total | 1,451 | 1,556 | |

- **Short of the optimum:**
  1. **About 300 samples go to `Dict Int` operations** keyed by root-variable index (the memo and `byVar`). The
     solver's variables are dense, so an `Array` indexed by the variable would do the same in a fraction.
  2. **`resolveVariable` runs twice per node** (in `stampIntern` and again in `stampAndInternNodes` for
     `byVar`).
  3. **Filings without a variable** (annotations, typed names, LocalOpt-derived types) still intern structurally,
     one `Kv` probe per node: most of the remaining 431 encode-side samples.
  4. **The interner's probes use `Kv` with the generic hash of a shallow `Row`.** That is O(fields), but it
     dispatches at run time (`Hasher::boxed`) and calls `fmix32` per String.
- **What it suggests:** TH7b with the memo and `byVar` as `Array`s and one `resolve` per node (TH7c below, not run
  this round). From the split, that should remove ~350 of the 1,125 stamp-side samples and put TH7b about 1 s of
  CPU under TH0, with the RSS fall kept.

### TH7a: TH7b without the memo (every stamped node interned)

- **Change:** TH7b with `stampAndInternNodes False`. Every node of every stamped type is stamped and interned anew.
  Nodes of one root variable hold different objects, so the encoder's `tipe == byVar[tvar].type` check walks the
  type, as `ttvar`'s verification did.
- **Runs:** wall 71.52 vs 69.39 s (+3.1 %); **parse/check/build 23.5 vs 21.2 s (+2.3 s)**; max RSS 7.61 vs 7.36 GB
  (+250 MB). Fixed point, `.ecot` identical.
- **Where the time goes (DWARF):** encode 522, stamp 1,567, total 2,089 (TH0: 993 + 458 = 1,451; TH7b: 1,556).
  - Stamping now pays a `Kv` probe per node: `Kv_getHelp` 99, `Hasher::boxed` 89, `Array.get` 88,
    `resolveVariable` 75, `lookupContent` 56.
  - The encoder pays `==` walks: `eqHelp` 57, `resolveAndCompare` 27, `eqUnboxableSlot` 23, `resolve` 108.
- **Short of TH7b:** everything the memo saves. **Interning on arrival loses and only reuse pays**, as the Kv-store
  spike measured (C.2: 309 vs 286 ns per fresh key).

## 5. Round 1 summary (2026-11-28)

Each row is three cold self-compiles interleaved with three of TH0 in the same session. Δ is against that
session's TH0 median. Lookup-path samples are DWARF samples at 250 Hz (4 ms each).

| id | change | wall (s) | Δ wall | parse/check/build (s) | Δ pcb | max RSS (GB) | lookup path (samples) | `.ecot` identical | verdict |
|---|---|---:|---:|---:|---:|---:|---|---|---|
| TH0 | `Data.HashMap` + `hashT` | 70.05 | — | 21.7 | — | 7.37 | 991 (encode) + 458 (stamp) | — | base |
| TH1 | `HashMap` + bounded generic hash | 70.35 | +0.8 % | 22.6 | +1.0 | 7.41 | 1,256 | yes | loss (collisions) |
| TH2 | `HashMap` + unbounded generic hash | 70.78 | +1.6 % | 22.2 | +0.6 | 7.38 | 1,069 | yes | loss (per-node cost) |
| TH3 | `Kv` given `hashT`'s hash | 69.60 | −0.3 % | 21.6 | −0.1 | 7.37 | 1,008 | yes | **flat: the container is free** |
| TH4 | `Kv (Can.Type Name)` drop-in | 74.27 | **+5.6 %** | 25.7 | +3.8 | 7.35 | 1,978 | yes | loss (collisions + insert compares) |
| TH5 | `hashT` + built-in String hash (proxy) | 69.42 | −0.6 % | 21.2 | **−0.6** | 7.37 | 861 | yes | **small win** |
| TH6 | stored hash at shared sources | — | — | — | — | — | — | — | dropped (census: ~1.1 filings per object) |
| TH7a | interning, every node | 71.52 | +3.1 % | 23.5 | +2.3 | 7.61 | 522 + 1,567 | yes | loss |
| TH7b | interning + memo per variable; TypeTable without `HashMap` | 69.52 | +0.1 % | 21.5 | −0.1 | **6.67 (−0.72)** | **431** + 1,125 | yes | **flat in time, −9.7 % RSS** |

**What the round showed:**

1. **The container doesn't matter** (TH3). `Kv` serves TypeTable at `Data.HashMap`'s cost when it is given a good
   hash. Getting rid of `Data.HashMap` is a question of hashing only.
2. **Hash quality matters more than hash speed** (TH1, TH4). The generic hash's bound turns TypeTable's large,
   prefix-sharing types into 36,746 collisions, and each costs a deep `==`. `Kv.insert` adds a compare per
   collision entry on top.
3. **Generic against specialised** (TH2 against TH0, TH5):
   - unbounded, the generic walker costs ~1.3× `hashT`, from per-object `resolve` and run-time tag dispatch;
   - but its String hash, the cached slot, beats `Eco.Hash.string`'s per-unit loop;
   - a typed walk with the built-in String hash (TH5) beats both.
4. **Interning pays only with reuse** (TH7a against TH7b):
   - With a memo per root variable, the encoder's work fell 56 %, and TypeTable no longer needs `Data.HashMap`.
   - Stamping took the cost back: about 300 samples of it are `Dict Int` operations that an `Array` indexed by
     variable would remove.
   - Sharing the stamped objects cut peak memory by 717 MB.
5. **TH0's real costs**, which every next experiment should target:
   - name hashing (39 % of TypeTable's time);
   - `==` on hits, because the probe is never the stored object (35 %);
   - re-hashing subtrees on misses (34 % of the nodes hashed).

**Proposed for round 2 (to decide together):**

- **TH7c:** TH7b with the memo and `byVar` as `Array`s indexed by root variable, and one `resolveVariable` per
  node. It targets the ~350 Dict and resolve samples on the stamp side, and is the most direct way to a
  HashMap-free TypeTable that is also faster.
- **TH7d:** TH7c plus interning annotations and the typed names at stamping too, which cuts the encode side's
  remaining structural interning.
- **TH8:** `eco.hash` at type `String` as an inline slot read, with the fill out of line. It targets TH5's
  remaining name cost and every other `Kv`/`SeqDict` keyed by `String`.
- **TH9:** the real TH5: `eco.hash` of a recursive custom type emits a typed walker (unbounded, slot-read names).
  `Kv (Can.Type Name)` would then need no `hashT` and no `Data.HashMap`, at TH5's cost.

## 6. Round 2 (2026-11-28)

Each round 2 experiment also starts from `tt-base`. TH7c and TH7d are built on TH7b's code.

### TH7c: TH7b with `Array`s indexed by root variable

- **Change:**
  - The stamping memo is an `Array (List (input, stamped, id))` indexed by root variable, sized from the solver's
    `cells`.
  - The encoder's table is that memo's `(stamped, id)` pairs, so every stamped type of a variable is checked, not
    only the first.
  - One `resolveVariable` per node.
- **Runs:** wall **68.75 vs 70.61 s (−2.6 %)**; parse/check/build 21.4 vs 22.0 s (−0.6 s); max RSS 6.73 vs 7.29 GB
  (−567 MB). Fixed point, deterministic, `.ecot` and `out.mlir` byte-identical to TH0's.
  - **This is the first version of TypeTable with no `Data.HashMap` and no `hashT` that is faster than TH0.**
- **Where the time goes (DWARF):** encode **438** (TH0: 993), stamp **1,009** (TH7b: 1,125; TH0: 458).
  - **Stamping:**
    - `resolve` 112, `resolveVariable` 50, `Array.get` 44;
    - `Kv` probes 44, `Hasher::boxed` 35, `eqHelp` 24;
    - `eco_clone_array` 25: `Array.set` copies the memo's leaf path.
  - **Encoding:** **310 of the 438 samples are the structural path** (`TypeTable.intern` → `internType`):
    - annotations 51, typed names 48;
    - the rest are expressions whose type isn't a stamped type of their variable.
- **Census of the encoder's 373k expression lookups:**
  - **90.6 % match** a stamped type of their variable.
  - The misses: aliases whose variable has a different stamped type 13.5k; function types with no variable
    (built by LocalOpt) 10.8k; function types that don't match 3.6k; variables with no stamped type 3.3k;
    everything else under 4k.
  - Another ~86k filings come from sites with no `Meta`: annotations, typed names, ports and the like.
- **Short of the optimum:**
  1. **The 35k misses and 86k `Meta`-less filings intern structurally**, one `Kv` probe per node.
  2. **Stamping still interns every distinct (variable, input) once with a `Kv` probe**, hashing the `Row`
     generically.
  3. `Array.set` on a large persistent array copies a path per memo entry.

### TH7d: TH7c, with annotations stamped and interned and looked up by name

- **Change:**
  - `SolverRoots.stampAndInternAll` stamps the node types, then the annotations, in one state.
    `stampArrowRootsInAnnotation` is no longer called from `Compile.elm`.
  - `TypeIds.byName` maps each annotation to its stamped type and id.
  - The local encoder writes annotations through `annotationNamedD` (the same bytes as `keyedD`), which calls
    `TypeTable.internNamed`.
  - The "typed names" part of the proposal was dropped: those sites hold a bare `Can.Type` with no variable or
    name to key it on.
- **Runs:** wall **68.35 vs 70.07 s (−2.5 %)**; **parse/check/build 20.7 vs 21.8 s (−1.1 s)**; max RSS 6.70 vs 7.30
  GB (−600 MB). Fixed point, `.ecot` byte-identical.
- **Where the time goes (DWARF):** encode **352** (TH7c: 438), structural path 258 (TH7c: 310), annotations 37
  (TH7c: 51), stamp 998 (TH7c: 1,009).
- **Short of the optimum:** the same as TH7c, less the annotations. What is left is the census's 35k misses and the
  `Meta`-less sites. The gain over TH7c (≈ 90 samples, ~0.35 s of CPU) is below what the timing resolves; the
  −1.1 s against −0.6 s for TH7c is mostly noise.

### TH8: TH5, with `eco.hash` of a String inline from its slot

- **Change:**
  - **Lowering:** `eco.hash` of kind `string` becomes a `__eco_string_hash_inline` marker (with an
    `EcoMarkerFacts.h` row).
  - **`EcoBackend.expandStringHashMarkers`** expands it after `expandHashedHashMarkers`:
    - a flat String (`String`, `StringUtf8Leaf`) of non-zero length, with a slot (32 units or more, or
      `kHashSlotFlag`, header bit 30), whose raw state is filled, is hashed inline: `kString` step,
      `nonZero(fmix32(raw ^ length))`, then `finish`;
    - a constant, any other form, or an empty slot calls `eco_hash_string`.
  - **The TypeTable part** is TH5's (names by `eco.hash` at type `String`).
  - **The inline code applies to every `eco.hash` of a String** in the compiler, not only TypeTable's.
  - 272-line patch.
- **Identity check:** a JIT program (`TH8/string-hash-identity.mlir`) hashed nine Strings twice inline (the first
  call fills the slot, the second reads it) and compared both with the runtime walker: all equal. The Strings
  covered ASCII and UTF-16, under and over 32 units. The 18 runtime hash tests pass.
- **Runs:** wall 69.01 vs 69.69 s (−1.0 %); **parse/check/build 20.9 vs 21.5 s (−0.6 s), the same as TH5**.
  Fixed point, `.ecot` identical.
- **Where the time goes (DWARF):** 851 samples under `intern` (TH5: 861).
  - `eco_hash_string` is gone, but `hashName` now has 300 samples of its own, which is TH5's name cost.
  - The annotation puts them on `fmix32`'s multiply chain (`imul …0xc2b2ae35` and its neighbours): the value-hash
    definition finishes every String twice, once in `hashFromRaw` and once at the end.
- **Short of the optimum:** the call was not the cost; the per-String arithmetic of the value hash is. A name hash
  that read the raw CRC32C without the two `fmix32` rounds would need a hash defined differently from `eco.hash`.
  `hashT` only needs a bucket choice, so it could use one, but `Kv` could not.

### TH9 (stand-in): `Kv (Can.Type Name)` hashed by TH5's typed walk

- **Why a stand-in:** the real TH9 is a code generator change. `eco.hash` of a recursive custom type would emit a
  generated recursive hash function per type, covering every constructor representation (tagged words, nullary
  constants, unboxed fields, `Dict`/`List` fields) with GC statepoints. `GenerateMlir` has no mechanism for
  emitting helper functions from an expression, so it is a multi-day project.
  - This round measures the end state it would give: `Kv` as TypeTable's map (TH3's experiment-only
    `Kv.getHashed` / `Kv.insertHashed`), fed TH5's typed hash (`hashT` with names by `eco.hash` at type
    `String`).
- **Runs:** wall 69.68 vs 69.84 s (−0.2 %); parse/check/build 21.2 vs 21.3 s (−0.1 s). Fixed point, `.ecot`
  identical.
- **Where the time goes (DWARF):** 870 samples under `intern`, the same work as TH5 (861): `hashT` and its folds,
  `eco_hash_string` + `fmix32` + `Hasher::string` ~170, equality ~200. TH5's −0.6 s and TH9's −0.1 s differ by
  noise, not work.
- **What it shows:** with a typed hash of `hashT`'s quality, `Kv (Can.Type Name)` serves TypeTable at TH5's cost.
  A generated typed `eco.hash` would remove `hashT` and the experiment-only `Kv` API, but not the per-name
  `fmix32` cost (TH8) nor the `==` on hits.

## 7. Round 2 summary (2026-11-28)

Each row is three cold self-compiles interleaved with three of TH0 in the same session; Δ is against that
session's TH0 median. All outputs were byte-identical, deterministic and at their fixed point.

| id | change | wall (s) | Δ wall | pcb (s) | Δ pcb | max RSS (GB) | lookup path (samples) | verdict |
|---|---|---:|---:|---:|---:|---:|---|---|
| TH7c | TH7b + `Array` memo, one resolve | 68.75 | **−2.6 %** | 21.4 | −0.6 | 6.73 (−0.57) | 438 + 1,009 | **win; no `HashMap` in TypeTable** |
| TH7d | TH7c + annotations by name | 68.35 | **−2.5 %** | 20.7 | **−1.1** | 6.70 (−0.60) | 352 + 998 | **win (≈ TH7c within noise)** |
| TH8 | TH5 + inline String slot read | 69.01 | −1.0 % | 20.9 | −0.6 | 7.34 | 851 | = TH5 |
| TH9 | stand-in: `Kv` + TH5's typed hash | 69.68 | −0.2 % | 21.2 | −0.1 | 7.40 | 870 | = TH5 |

TH0's own lookup path, re-profiled, is 993 (encode) + 458 (stamp) = 1,451 samples. TH7c and TH7d are below it on
the encode side and above it on stamping, and come out ahead in wall time. The wall gain (≈1.8 s) exceeds the
CPU-sample gain (≈0.4 s). The rest is plausibly GC, from the ~600 MB less live data, but GC time wasn't split out
here.

**What round 2 showed:**

1. **Interning with reuse wins once its bookkeeping is cheap** (TH7c): an `Array` by root variable in place of
   `Dict Int`. The design answers the original question: TypeTable on interned ids, with no `Data.HashMap` and no
   `hashT`, byte-identical output, −2.6 % wall and −8 % peak memory.
2. **Annotations** (TH7d) were a small further step, below the timing's resolution.
3. **The String hash's call isn't its cost** (TH8). The two `fmix32` rounds per String are, and they belong to
   the value hash's definition.
4. **`Kv` with a good typed hash costs `HashMap`'s** (TH9). A generated typed `eco.hash` would make `Kv` usable
   for large structured keys, but in TypeTable it would only match TH5, not TH7c.

**Proposed for round 3 (to decide together):**

- **TH7e:** TH7d with the encoder's 35k misses addressed. The largest classes are aliases whose variable was
  stamped with another type (13.5k) and LocalOpt-built function types with no variable (10.8k). Find where
  PostSolve/LocalOpt replace or build these, and carry the interned id (or the variable) through.
- **TH7f:** the interner's probes with a cheaper `Row` hash: names as interned ids (one `Int` each) instead of
  Strings, so a row hashes without `fmix32` per name.
- **TH7g:** split the wall gain: GC time and promotion counters for TH0 against TH7d, to confirm the memory effect.
- **Before anything is kept:** TH7d's code needs its tests (`TypeTableTest`, an `Interned` test with a negative
  control), elm-tests, and the full gate.

## 8. Kept: TH7c (2026-11-28)

TH7c is in the tree, cleaned up:

- **Code:**
  - the `useMemo` flag is gone;
  - `hashT`, `hashName`, `hashHome`, `mix` and `hashType` are deleted from `TypeTable.elm`, along with its
    `Eco.Hash` import;
  - the doc comments describe the design, not the experiment;
  - `TestLogic.TestPipeline` stamps with `stampAndInternNodes`.
- **Tests:**
  - `test/eco-system/src/InternedTest.elm`, with a negative control;
  - `Compiler.IR.Typed.TypeInternTest`;
  - `TypeTableTest`'s "stamped ids" group, with a negative control;
  - `TestLogic.Type.StampAndIntern` over the standard catalogue, with a negative control (an unstamping
    stamper).
- **Full gate, green (2026-11-28; E2E caches wiped first):**
  - `full`: JIT E2E 3,193 / 0, eco-system 265 / 0, conformance 35 / 0;
  - `elm-tests`: eco/system 918 / 0, compiler 22,375 / 0;
  - `bootstrap`: the JS (4b) and native (8c) fixed points hold;
  - `run-aot-e2e` 1,530 / 0; `run-js-e2e` green; `run-js-kernel-override-tests` 25 / 0; `stress` 114 / 0.
  - The heap-validate build wasn't run: there was no disk room for a `build-validate` tree.

## 9. Round 3 (2026-11-28)

**Base: the committed TH7c (`R3B`)**, snapshot `tt-base3`, built with the round 2 TH7c binary (`eco-opt-prev`).
Every round 3 experiment starts from `tt-base3`. Artifacts (MLIR, LLVM, asm) weren't extracted this round, for
lack of disk (4 GB free); the timed runs, profiles and DWARF splits were.

| id | change | wall (s) | Δ wall | pcb (s) | max RSS (GB) | lookup path (DWARF samples) | verdict |
|---|---|---:|---:|---:|---:|---|---|
| R3B | committed TH7c, against TH0 | 69.17 vs 68.85 | +0.5 % | 21.4 vs 21.3 | 6.72 vs 7.36 | encode 432, stamp 1,007 | **flat in wall, RSS −636 MB** |
| R3B2 | the same, a second set | 69.45 vs 69.31 | +0.2 % | 21.5 vs 21.6 | 6.75 vs 7.33 | — | **flat in wall, RSS −589 MB** |
| TH7e | alias over its stamped body | 68.62 vs 68.51 (R3B) | +0.2 % | 21.0 vs 20.9 | 6.73 vs 6.77 | encode 426, structural 264 (R3B 309) | flat; not kept |
| TH7f | names as ids in `Row` | — | — | — | — | bound: ≤ 57 samples | dropped (bound under noise) |
| TH7g | GC split, R3B against TH0 | — | — | — | — | — | memory effect real, no wall effect |

**The round 2 wall gain doesn't reproduce.** Two sets this session put the committed code level with TH0
(+0.5 %, +0.2 %). Round 2's −2.6 % came from a session where TH0's median was 70.61 s; today it is 68.85 and
69.31 s, while TH7c/R3B stayed at 68.5–69.5 s. Read it as noise of about ±1.5 % between sessions, larger than the
±1 % noted in round 1. What does reproduce: byte-identical output, no `Data.HashMap` and no `hashT` in TypeTable,
and max RSS about −600 MB.

### R3C: census of the encoder's misses (untimed, `try-tt-R3census`)

`internMeta` classifies each lookup (`local-dev/typetable-hash-loop/R3C/census.txt`): 338,136 match. The misses:

- **LocalOpt-built functions with no variable** (all `NoArrow`): 10,799.
- **An alias whose variable's stamped type is the bare aliased type** (`aliasVsBare`): record 8,314, `type0`
  2,825, `typeN` 743. Dealiased, they equal a stamped entry.
- **Functions whose variable has no stamped entries:** 3,288.
- **Functions that differ only in arrow slots:** 2,914. These are different types; structural interning is right.
- Everything else under 1.2k each.

### TH7e: an alias filed over its variable's stamped body

- **Change:** in `internMeta`, a miss on `TAlias home name args (Filled body)` tries `findStamped body`. On a
  hit, the arguments are interned structurally and the alias row over the body's id (`internAliasOver`); the
  body isn't walked. Same ids and rows as structural interning, so the output is byte-identical. `TypeTableTest`
  gained two tests (26 / 0), one a negative control.
- **Runs:** wall 68.62 vs 68.51 s (+0.2 %), pcb 21.0 vs 20.9 s. Fixed point, `.ecot` identical.
- **DWARF:** the structural path falls 309 → 264 samples, but the encoder as a whole only 432 → 426: the extra
  `findStamped body` `==` on the other misses takes most of it back. `internAliasOver` itself: 1 sample.
- **Verdict:** flat; not kept. Snapshot `try-tt-TH7e`, patch `patches/TH7e.py`.

### TH7f: dropped by its bound

All String hashing on the lookup path of R3B is `Hasher::string` + `fmix32` + `stringHashSlot`: 35 samples under
the encoder and 22 under stamping, 57 in all (≈0.23 s of CPU, and some `fmix32` is for `Int`s). That is under the
0.4 s pcb noise even if names hashed for free. And they wouldn't: names have no ids upstream, so a name interner
would hash each String once per probe, as the `Row` hash does now. The whole generic `Row` hash (`Hasher::*`,
`Kv_getHelp`) is about 140 samples, and `==` on hits another 120; neither is a name cost.

### TH7g: where the memory saving goes

GC statistics from the timed runs (`benchmarks/tt-gc-sum.py`), medians of the two R3B sets against TH0:

| | R3B | TH0 |
|---|---:|---:|
| minor GCs | 1,513 | 1,446 |
| objects promoted | 205.4 M | 209.7 M |
| tenured | 7,359 MB | 7,585 MB |
| minor GC time | 3.1–3.2 s | 3.1 s |
| major GC time | 0.21–0.23 s | 0.26–0.30 s |
| GC/alloc total | 3.39–3.43 s | 3.37–3.40 s |
| user CPU | 99.8, 100.0 s | 99.2, 100.2 s |

Stamping now shares one type object per (variable, input), so fewer objects survive (−4.3 M promoted, −226 MB
tenured) and peak RSS falls about 600 MB. But the interning allocates more (+67 minors), and the GC time is the
same within 0.05 s. The memory saving doesn't turn into wall time. The round 2 hypothesis (the 1.4 s wall gain
beyond the CPU-sample gain is GC) is refuted; there is no wall gain to explain.

**What round 3 showed:**

1. TypeTable on interned ids is **wall-neutral against `Data.HashMap` + `hashT`**, with **≈ −600 MB peak RSS**
   and byte-identical output.
2. The remaining encoder misses are worth little: fixing the largest fixable class (TH7e) moves 45 samples.
3. The lookup path's cost now sits in stamping (≈1,000 samples, TH0's `stampArrowRoots` was 458): `resolve`,
   `resolveVariable`, the memo's `Array.get`/`Array.set`, and one `Kv` probe per distinct (variable, input).
   A further win would have to come from there, not from the encoder or the hash.
