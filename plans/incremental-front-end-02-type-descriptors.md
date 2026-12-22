---
status: partial
updated: 2026-12-22
remaining: "Steps T1 to T8, T10 and T11 are implemented in the working tree (snapshots sid-t3, p02-t8, p02-t10, p02-t11), gated in this container, not committed; names.typeDescs is on by default. Open, in order: commit; T9 TLA+ canary review (left alone at the owner's request; the canary warns for TypeGraph.cpp, M1, and atexit, M6); CI on macOS and Windows and one static-musl release build with the new default (not possible here; risks listed under T11); T12 delete the front end's table output, after part 01 step N11. T13 and T14 belong to later back-end work and do not hold this part open."
---

# Part 02: type descriptors

Part of `incremental-front-end-00-master.md`. Audit and design:
`design_docs/incremental-builds/stable-ids/type-descriptors-design.md`. Measurements:
`.../measurements.md`. Invariants: CGEN_114, CGEN_115, HEAP_109, FORBID_DBG_002.

## Goal

No compiled artifact contains a position in a program-wide type table. Runtime type information
stays complete: `Debug.log` printing, `experimental-kernel` Dynamic, Json.Auto, ports, flags and
the embedding API see exactly the type graph they see today.

## Why it is needed

Part 01 put stable keys in function bodies, but the back end rewrote them to dense indices into
one table. Adding a type shifts every index after it, so every function that embeds a shifted
index gets different object code. Measured on a probe program (one type added, 84 of 97 ids
shift): 51 functions changed in the lowered code under type keys, against 1 under descriptors.

## Design

- **In compiled code:** each type is one self-contained global, `__eco_type_<A>_<B>`, named by a
  104-bit key (two independent `StableHash` lanes of the layout key). It holds everything the
  table held and refers to other types by symbol. Code refers to a type by symbol
  (`eco.type_id @K`, `eco.dbg` `arg_types`, `eco.value.eq` `type`, `eco.flags_type`).
- **At startup:** `eco_register_type_descs` closes the root list over children, merges copies by
  key (checking a content hash), numbers the types densely in key order, writes each number into
  its descriptor's first word, and rebuilds today's flat type graph. A use site loads that word.
- **Why the runtime keeps dense numbers:** type ids are stored inside Elm values as unboxed
  `Int`s (Dynamic, witnesses, Json.Auto), are a 32-bit public type in the embedding API, and are
  `int` throughout the Java runtime. Pointers would also make Dynamic hashes vary from run to run.
- **Collisions:** no probing. Two different types with the same 104-bit key crash the compile.
- **JVM:** `eco-jvmc` converts descriptors back to today's table before anything reads it, so the
  Java side is unchanged.
- **Fallback:** `--type-descs=table` (or `ECO_TYPE_DESCS=table`) runs the same conversion in the
  native pipeline.
- **Flag:** `names.typeDescs`, on by default since step T11 (2026-12-22), in effect only with
  `names.stable` on (`Config.typeDescsOn`), cache token `ntd=1` when in effect.

## What was built

| Step | What | Where |
|---|---|---|
| T1 | Descriptor struct (72 bytes, 16 per field, 24 per constructor) and `eco_register_type_descs`, with unit tests against the table-built graph | `runtime/src/allocator/TypeDesc.hpp`, `TypeGraph.cpp` |
| T2 | Dialect: `eco.type_desc`, `eco.type_id`, symbol forms on `eco.dbg`, `eco.value.eq`, `eco.flags_type`; verifier (symbol must equal the name derived from its key; never table and descriptors together) | `runtime/src/codegen/dialect/Ops.td`, `EcoOps.cpp` |
| T3 | Descriptor-to-table conversion `eco::lowerTypeDescsToTable` | `dialect/EcoTypeKeys.cpp` |
| T4 | JVM driver calls the conversion first | `jvm/EcoJvmDriver.cpp` |
| T5 | Native lowering: one global per descriptor, `__eco_type_roots`, registration from `__eco_init_globals`, program info v2 and the embedding path, descriptors pinned to partition 0 and the JIT data unit, graph dump `ECO_DUMP_TYPE_GRAPH` | `EcoToLLVMGlobals.cpp`, `EcoToLLVM.cpp`, `EcoSplit.cpp`, `embed/eco_embed.cpp` |
| T6 | Front end: flag, second hash lane, descriptor emission, symbol use forms at every type-id site | `Config.elm`, `StableHash.elm`, `StableNames.elm`, `GenerateMlir/TypeTable.elm`, `Context.elm`, `Expr.elm`, `Functions.elm`, `Intrinsics.elm` |
| T7 | On/off oracle over 100 Debug, Dynamic, Json.Auto, port and flags programs | in the repo since T8: `test/scripts/check-type-descs-oracle.sh` |
| T8 | The oracle as a local gate, CMake target `type-descs-oracle` | `test/scripts/check-type-descs-oracle.sh`, `type-descs-oracle-programs.txt`, `test/CMakeLists.txt` |
| T10 | Registration fast path and string interning | `TypeGraph.cpp`, `test/allocator/TypeDescTest.cpp` |
| T11 | `names.typeDescs` on by default | `Config.elm`, `Context.elm`, `Builder/Generate.elm`, compiler tests |

## Evidence (2026-12-21)

- **Same runtime type info:** of 100 programs, 97 compile (3 are expected compile errors with
  identical text). The registered type graph and the program output are identical with the flag
  on and off on all 97, under the JIT, as native executables and through the table fallback. 19
  port and flags programs run as shared libraries with equal results. 62 of 62 give equal output
  on the JVM with descriptors on.
- **Gates (flag off, the default):** Elm tests 23,861; full end-to-end 3,968 native, 158
  `eco run`, 399 JS; `full-jvm` all green. Fixed points hold with the flag off and on.
- **Cost against type keys:**

  | Measure | Type keys | Descriptors |
  |---|---|---|
  | Cold self-compile wall (median of 5) | 61.05 s | 61.06 s |
  | Back-end lowering wall | 54.26 s | 54.07 s |
  | Front-end output | 16.98 MB | 17.87 MB (+5.2 %) |
  | Executable | — | +3.57 MB (+3.0 %) |
  | Startup (`--version`) | 12.0 ms | 18.0 ms |
  | `Debug.toString`, Dynamic round trip, `==` loops | — | within ±1 % (one `Debug.toString` loop first read +3.4 %, then +0.9 % over ten more rounds) |

- **Locality**, two separate experiments:
  - A probe program with one type added: in the lowered code, 1 function changes for a real
    reason. The JIT cache still missed 30 of 192 code units, 28 of them only because the edit
    also added a string literal and string globals are numbered (part 03 step B7).
  - A small hand-written fixture during step T5: adding a type recompiled only the data unit,
    the globals initialiser and `eco_main`; the other 12 functions hit the cache.

## Follow-ups

Do them in number order; T12 comes after part 01 step N11. T13 and T14 are listed
for completeness; they are triggered only by back-end object caching and JVM per-class caching,
which the master plan puts out of scope, so this part is done when T12 lands.

| Step | What | Why | Check |
|---|---|---|---|
| T8 | **Done 2026-12-22** (see "Steps T8, T10 and T11" below). Move the on/off oracle into the repo as a local gate script | It is the proof that type info is preserved; it lived in `/tmp` | The script runs from a clean checkout |
| T9 | **Not done** (left alone at the owner's request; T10 edited `TypeGraph.cpp` again). TLA+ canary (`test/tla/README.md`): review the warning for model M1 (snapshot mark) (`TypeGraph.cpp` now has a function-local mutex and an atomic for the dump) and the earlier warning for model M6 (an `atexit` change), then update the manifest | Left untouched at the owner's request on 2026-12-21. The M1 audit entry says no model change is needed; that verdict has not been independently checked. | Canary green |
| T10 | **Done 2026-12-22** (see below). Cut registration time | 5.8 ms for 10,549 types against 0.9 ms for the table; the design estimated under 1 ms. Candidates: emit roots already sorted by key so no sort is needed; reserve tables from the root count; build strings without per-string dedup lookups when a descriptor is seen once. | Startup within 2 ms of the table path on the self-compiled compiler |
| T11 | **Done 2026-12-22** in this container (see below); macOS, Windows and static-musl not checked. Turn `names.typeDescs` on by default | Part 04 requires it: the positional table cannot be rebuilt from cached units. It adds the measured 6 ms to every program's startup unless T10 lands first. | Full gates plus bootstrap with the flag on by default; `full-jvm` on descriptor output; the T8 oracle; startup time; CI on macOS and Windows; one static-musl release build (none of these three platforms or profiles has been measured) |
| T12 | Delete the front end's table output, `type_keys`, `EcoDensifyTypeIds`, marked constants and program info v1. The `eco.type_table` op, its lowering and the descriptor-to-table conversion stay: the JVM driver and the `--type-descs=table` fallback both produce the table from descriptors. | One scheme in the front end. Only after part 01 step N11: with `names.stable` off the front end still emits the dense table. | Bootstrap; `check`; `check-jvm` |
| T13 | `linkonce_odr` plus COMDAT (weak on Mach-O) for descriptors, per-unit root lists, a link-time key-to-content-hash check, and the reachability-pass amendment | Needed only when units are compiled separately (back-end object caching). The registration-time merge already tolerates duplicate copies. | Two units defining the same descriptor link and register once, on ELF, Mach-O and COFF |
| T14 | JVM equality methods named by key instead of rank | Only matters if JVM classes are ever cached per unit | `full-jvm` |

## Steps T8, T10 and T11 (2026-12-22)

Snapshots `p02-base` (before, equal to `p01-n9`), `p02-t8`, `p02-t10` (which already holds the
first front-end edits of T11) and `p02-t11`, uncommitted; patch
`/tmp/stable-ids/patches/t8-t11.patch` (not durable). Outside the snapshot script's coverage:
`test/scripts/check-type-descs-oracle.sh`, `test/scripts/type-descs-oracle-programs.txt`,
`docs/build-targets.md`, `docs/testing.md` and this file.

**T8, the oracle in the repo.** `test/scripts/check-type-descs-oracle.sh [<repo> [<build>]]`,
CMake target `type-descs-oracle` (`test/CMakeLists.txt`; builds Stage 1, `ecoc`,
`eco-boot-native`, `aot-port-host` and the JVM tools first), documented in
`docs/build-targets.md` and `docs/testing.md`. It compiles each program of
`test/scripts/type-descs-oracle-programs.txt` with Stage 1 (or `ORACLE_ECO=<native eco>`) under an
explicit `{ "names": { "typeDescs": false } }` and `true`, so it does not depend on the default,
and compares the registered graph (`ECO_DUMP_TYPE_GRAPH`) and the output under the JIT (plus the
`ECO_TYPE_DESCS=table` fallback), as executables (`aot`), under `aot-port-host` (`host`) and on
the JVM (`jvm`); it also checks that each arm's MLIR (text or bytecode) is of its kind. Modes
whose tools are not built are skipped with a note. Not in `check` or `full`: it takes about 3
minutes (176 s with 6 jobs). Differences from the `/tmp` version: no reference compiler (the
`s4` arm and its byte check are gone), Stage 1 instead of a bootstrapped binary, and the GC
statistics are cut on a signal as well as at exit (`FlagsRecordTest` aborts without host flags,
and its statistics hold a CPU time). Results, before T11 (`t8-t11-oracle-t8.txt`): 100 programs, 3
expected compile errors with equal text; `jit` 97 of 97 equal, `aot` 97 of 97, `host` 19 of 19
(every CHECK line found in both arms), `jvm` 62 of 62. After T11, through the CMake target
(`t8-t11-oracle.txt`): the same counts, 0 failing lines, 180 s.

**T10, registration time.** Two changes in `TypeGraph.cpp`, no layout or ABI change:
- A fast path for the root list compiled code passes (CGEN_115: every descriptor once, in strictly
  ascending key order, closed over children): registration checks that form and numbers the
  roots by position, skipping the closure set, the `std::map` merge and the second lookup per
  descriptor. Any other list (tests, duplicate copies, roots not closed) takes the general path,
  which is unchanged; the ids and the graph are the same (new unit test
  `TypeDesc: sorted closed roots ...`; the graph dump of the self-compiled compiler is
  byte-identical before and after).
- Strings are interned in an open-addressing table that lives only while the graph is built
  (the `std::unordered_map` it replaces was kept with the graph forever), and the graph's arrays
  are reserved exactly. A word-at-a-time hash measured slower than FNV-1a on these short names and
  was dropped. The re-registration check no longer scans the roots on the first call.

Measured (`--version`, 30 interleaved runs, page cache warm, load below 1; registration timed in
gdb from breakpoint to `finish`, 10 runs, gdb overhead in every arm; `eco-tab` is `sid-n9`'s
table compiler lowered with the same back end):

| | table (`eco-tab`) | descriptors before T10 | descriptors after T10 |
|---|---|---|---|
| self-compiled compiler, wall median | 11.50 ms | 17.65 ms | 13.51 ms |
| self-compiled compiler, registration (gdb) | 0.77 ms | 5.98 ms | 2.61 ms |
| small program (`DynamicInspectTest`, 116 types), wall | 8.27 ms | 8.99 ms | 8.10 ms |
| small program, registration (gdb) | 0.72 ms | 0.78 ms | 0.68 ms |
| in-process re-registration, 10,635 types (warm caches, median of 50) | — | 3.77 ms | 1.13 ms |

So the check "within 2 ms of the table path on the self-compiled compiler" holds: 2.0 ms on the
wall median and 1.8 ms on the registration call. The default-on compiler of T11 (`eco-t11b`)
measured 13.94 ms against 12.96 ms in a later run. What remains is building the flat graph
(about 0.9 ms warm: following ~35,000 child pointers and interning ~35,000 names into 4,447
strings) and the dynamic relocations of the 1.6 MB of descriptors. Cutting more needs a layout
change (relative pointers, names shared across descriptors), which is out of scope.

**T11, on by default.** `Config.default` (and so `devDefaults`) has `names.typeDescs = True`.
`Config.typeDescsOn` (`typeDescs && stable`) is what code generation, the census and `hash` read:
with `names.stable` off the switch has no effect, so `{ "names": { "stable": false } }` alone still
gives the legacy output instead of the old crash. The token stays `ntd=1` when in effect, so the
default's `hash` changes and caches written by an older compiler are not reused. Tests that check
the table form now ask for it (`TestPipeline.typeTableConfig`, `runToMlirTable`: `DbgTypeIds`,
`TypeTableMeta`, `PortRegistrationTest`'s table fixtures, `StableNamesLocalityTest`'s type-key
cases, the `TypeDescs` oracle's off arm); `StringSwitchesTest` accepts the `type = @...` form of
`eco.value.eq`. CGEN_114, HEAP_109 and the theory docs (`mlir-generation.md`, `runtime.md`) are
amended.

Reference self-compile output (`proj-base`, the fixed source of `sid-n9`):
`/tmp/stable-ids/impl/t8-t11/ref/sid-t11.mlir`, 17,873,195 bytes (`sid-n9` 16,982,292, +5.2 %). It
is byte-identical to `eco-n9 --config typedescs-on.json` on the same source, to the T11 compiler
built by `eco-n9` (`eco-t11a`) and to the one built from its own output (`eco-t11b`), and cold
equals warm. NAMES census unchanged except `typeDescs=1` (10,549 types, 0 lane-A collisions).
Self-compile of `proj-base`, single runs on an unloaded machine, `eco-n9` (the part 01
compiler, a table inside) against `eco-t11b` (the T11 compiler built by `eco-t11a` with the T10
runtime, descriptors inside):

| | before (`eco-n9`) | after (`eco-t11b`) |
|---|---|---|
| cold wall | 60.08 s | 59.88 s |
| warm wall | 39.77 s | 40.28 s |
| MLIR codegen (cold / warm) | 8.7 s / 8.8 s | 9.2 s / 9.1 s |
| max RSS (cold) | 7.69 GB | 7.84 GB |
| executable | 121,568,328 B | 125,126,544 B (+2.9 %) |

The +0.4 to +0.5 s in MLIR codegen matches the A1 measurement (descriptor text is larger); the
walls are within single-run noise.

Platforms not checked here (macOS, Windows, static musl), read from the code instead:
- No Linux-only assumption found. Descriptors are plain External, 8-aligned, writable globals
  without sections, COMDATs or `llvm.used`; their internal pointers are GEPs on the global
  itself and other types are addresses, so each is one symbol on ELF, Mach-O (leading `_` added
  by the mangler) and COFF. The struct layout is the natural one of every 64-bit target, guarded
  by `TypeDesc.hpp`'s `static_assert`s. Registration is portable C++ (function-local mutex and
  registry, no TLS). The JIT resolves `eco_register_type_descs` through the generated archive
  symbol table like every runtime export.
- Risks, none verified: (1) Under RuntimeDyld (macOS, Windows) the JIT data unit is one object
  (JITLink alone slices it every 2,000 globals), so a program with many types puts many 64-bit
  absolute relocations in one `.data` section; COFF needs the extended relocation count
  (`IMAGE_SCN_LNK_NRELOC_OVFL`) past 65,535, which LLVM writes and `COFFObjectFile` reads, but
  RuntimeDyldCOFF has not been exercised with it. (2) Windows and macOS PIE images get base
  relocations / rebase fixups for every descriptor pointer (Linux: +2.1 MB `.rela.dyn`, ~0.1 ms at
  load); size and load cost not measured there. (3) A Windows embedding DLL registers from its
  static initializer (`eco_embed.cpp` `ensureGraph`), so the graph is now built under the loader
  lock (heap allocation and a `std::mutex`); version 1 only stored a pointer. (4) static musl
  (`-static`, not PIE) resolves all descriptor pointers at link time and was not built. If a
  platform misbehaves, `ECO_TYPE_DESCS=table` / `--type-descs=table` restores the table form at
  lowering with no front-end change, and `{ "names": { "typeDescs": false } }` at the front end;
  no platform default was needed.

**Gates after T11** (each run once, logs `/tmp/stable-ids/logs/t8-t11-*.txt`): Elm tests 918 +
22,964 passed, 0 failed; `full` exit 0 (E2E 3,969 and 158 passed, JS 399 passed, eco-test compat
18 + 18, MAX smoke "OK: 0 failure(s)"); `full-jvm` exit 0 (classfile 82, dialect 37, lowering 48,
JVM E2E 2,002 of 2,002 and stress 115 of 115, eco-test compat 18); oracle as above; bootstrap
exit 0 (all 15 stages, the JS fixed point 4b and the native fixed point 8c, `eco run` CLI 23
cases; Stage 7a 1:13 wall, 7.63 GiB; Stage 7b 0:54.6), the end-of-part bootstrap for parts 01 and 02. The `tla-canary` (warn mode) reports `TypeGraph.cpp` (model M1; the lines it
lists are T3's function-local mutex and dump atomic, T10 adds no synchronisation) and the earlier
`atexit` warning for M6; the manifest was left alone (T9).

## Known limits

- **Descriptor content is not a function of the key alone.** It also depends on whole-program
  representation decisions (wrapper erasure, nullable, tagged). A cached unit is reusable only if
  those facts are part of its key. Part 04's slice includes them.
- **Binary size** grows 3 % (descriptor data 1.73 MB against 0.74 MB, plus 2.15 MB of
  relocations under PIE).
- **Files outside the snapshot script's coverage** changed in this part: four fixtures under
  `test/jvm/`, `test/tla/M1-snapshot-mark/AUDIT.md`, `docs/embedding.md` and
  `design_docs/incremental-builds/11-reuse-mechanics.md`.
