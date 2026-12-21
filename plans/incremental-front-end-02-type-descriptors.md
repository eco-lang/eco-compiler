---
status: partial
updated: 2026-12-21
remaining: "Steps T1 to T7 are implemented in the working tree (snapshot sid-t3, on top of sid-s4), gated and measured, behind names.typeDescs (default off), not committed. Open, in order: commit; T8 oracle into the repo; T9 TLA+ canary review (warnings left untouched at the owner's request); T10 startup cost; T11 default on; T12 delete the front end's table output, after part 01 step N11. T13 and T14 belong to later back-end work and do not hold this part open."
---

# Part 02: type descriptors

Part of `incremental-front-end-00-master.md`. Audit and design:
`design_docs/incremental-builds/stable-ids/type-descriptors-design.md`. Measurements:
`.../measurements.md`. Invariants: CGEN_109, CGEN_110, HEAP_107, FORBID_DBG_002.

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
- **Flag:** `names.typeDescs`, off by default, requires `names.stable`, cache token `ntd=1`.

## What was built

| Step | What | Where |
|---|---|---|
| T1 | Descriptor struct (72 bytes, 16 per field, 24 per constructor) and `eco_register_type_descs`, with unit tests against the table-built graph | `runtime/src/allocator/TypeDesc.hpp`, `TypeGraph.cpp` |
| T2 | Dialect: `eco.type_desc`, `eco.type_id`, symbol forms on `eco.dbg`, `eco.value.eq`, `eco.flags_type`; verifier (symbol must equal the name derived from its key; never table and descriptors together) | `runtime/src/codegen/dialect/Ops.td`, `EcoOps.cpp` |
| T3 | Descriptor-to-table conversion `eco::lowerTypeDescsToTable` | `dialect/EcoTypeKeys.cpp` |
| T4 | JVM driver calls the conversion first | `jvm/EcoJvmDriver.cpp` |
| T5 | Native lowering: one global per descriptor, `__eco_type_roots`, registration from `__eco_init_globals`, program info v2 and the embedding path, descriptors pinned to partition 0 and the JIT data unit, graph dump `ECO_DUMP_TYPE_GRAPH` | `EcoToLLVMGlobals.cpp`, `EcoToLLVM.cpp`, `EcoSplit.cpp`, `embed/eco_embed.cpp` |
| T6 | Front end: flag, second hash lane, descriptor emission, symbol use forms at every type-id site | `Config.elm`, `StableHash.elm`, `StableNames.elm`, `GenerateMlir/TypeTable.elm`, `Context.elm`, `Expr.elm`, `Functions.elm`, `Intrinsics.elm` |
| T7 | On/off oracle over 100 Debug, Dynamic, Json.Auto, port and flags programs | scripts kept in `/tmp/stable-ids/t3/` (not durable; see T8) |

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
| T8 | Move the on/off oracle into the repo as a local gate script | It is the proof that type info is preserved; it lives in `/tmp` today | The script runs from a clean checkout |
| T9 | TLA+ canary (`test/tla/README.md`): review the warning for model M1 (snapshot mark) (`TypeGraph.cpp` now has a function-local mutex and an atomic for the dump) and the earlier warning for model M6 (an `atexit` change), then update the manifest | Left untouched at the owner's request on 2026-12-21. The M1 audit entry says no model change is needed; that verdict has not been independently checked. | Canary green |
| T10 | Cut registration time | 5.8 ms for 10,549 types against 0.9 ms for the table; the design estimated under 1 ms. Candidates: emit roots already sorted by key so no sort is needed; reserve tables from the root count; build strings without per-string dedup lookups when a descriptor is seen once. | Startup within 2 ms of the table path on the self-compiled compiler |
| T11 | Turn `names.typeDescs` on by default | Part 04 requires it: the positional table cannot be rebuilt from cached units. It adds the measured 6 ms to every program's startup unless T10 lands first. | Full gates plus bootstrap with the flag on by default; `full-jvm` on descriptor output; the T8 oracle; startup time; CI on macOS and Windows; one static-musl release build (none of these three platforms or profiles has been measured) |
| T12 | Delete the front end's table output, `type_keys`, `EcoDensifyTypeIds`, marked constants and program info v1. The `eco.type_table` op, its lowering and the descriptor-to-table conversion stay: the JVM driver and the `--type-descs=table` fallback both produce the table from descriptors. | One scheme in the front end. Only after part 01 step N11: with `names.stable` off the front end still emits the dense table. | Bootstrap; `check`; `check-jvm` |
| T13 | `linkonce_odr` plus COMDAT (weak on Mach-O) for descriptors, per-unit root lists, a link-time key-to-content-hash check, and the reachability-pass amendment | Needed only when units are compiled separately (back-end object caching). The registration-time merge already tolerates duplicate copies. | Two units defining the same descriptor link and register once, on ELF, Mach-O and COFF |
| T14 | JVM equality methods named by key instead of rank | Only matters if JVM classes are ever cached per unit | `full-jvm` |

## Known limits

- **Descriptor content is not a function of the key alone.** It also depends on whole-program
  representation decisions (wrapper erasure, nullable, tagged). A cached unit is reusable only if
  those facts are part of its key. Part 04's slice includes them.
- **Binary size** grows 3 % (descriptor data 1.73 MB against 0.74 MB, plus 2.15 MB of
  relocations under PIE).
- **Files outside the snapshot script's coverage** changed in this part: four fixtures under
  `test/jvm/`, `test/tla/M1-snapshot-mark/AUDIT.md`, `docs/embedding.md` and
  `design_docs/incremental-builds/11-reuse-mechanics.md`.
