# Runtime type info without a position-dependent table: audit and design

Status: design only, 2026-12-21. Nothing under /work was modified. Builds on design.md §5 (step S4,
`EcoDensifyTypeIds`), CGEN_099, NAME_001.

**Notation.** "id" means today's dense index (`types[id]`). "key" means the stable type key
(`StableNames.typeKey` = 2^32 + 52-bit hash of the layout key). "desc" means a per-type descriptor
global.

---

## Part 1: Audit

### 1.1 Front end (Elm)

| # | Site | What it does | Assumes |
|---|---|---|---|
| F1 | `Context.elm:696-831` `getOrCreateTypeIdForMonoType` | Interns one id per `Mono.layoutKeyOf` (LayoutMap). Dependencies are registered first. With `names.stable` the id is the key, probed `+1` past used keys (`:758-777`, census `typeKeyCollisions`). | Probing is **order-dependent**: the key of the second of two colliding types depends on registration order. Census on self-compile: 10,538 keys, 0 collisions (`timing/on-r1.stderr`). |
| F2 | `Context.elm:347-384` `TypeRegistry` | Descriptor *content* comes from `printShapes`, `erasedKeys`, `nullable`, `tagged` (whole-program repr decisions: EraseWrappers MONO_031, Nullable REP_CONSTANT_003, Tagged HEAP_086). | **The content is not a function of the key alone.** It is a function of (key, program repr facts). This matters for ODR and caching (§2.6). |
| F3 | `TypeTable.elm:231-280` `generateTypeTable`, `:359-419` descriptors, `:465` `lookupTypeId`, `:508` `addTypeMeta` | One `eco.type_table`: flat `types`/`fields`/`ctors`/`func_args`/`strings`/`type_meta`, internal refs as ranks in key order, plus `type_keys`. | Dense ranks, positions shared across all types (first_field/first_ctor/string index). Strings are deduplicated table-wide. |
| F4 | `Backend.elm:230-274` `generateTrailer` | Calls `registerRuntimeTypes` first, then builds the table last. | Whole-program: the table needs every type known. |
| F5 | `Expr.elm:4487-4517` `eco.dbg` `arg_type_ids` | Writes a DenseI64 attribute of keys. | Key fits i64. |
| F6 | `Expr.elm:4631-4653` `Debug.toString_typed*` | i64 constant via `Ops.arithConstantTypeId` (`Ops.elm:885-902`, marker `eco.type_key`). | The marker must survive until densify (runs before CSE). |
| F7 | `Expr.elm:8137-8187` Dynamic `from_typed*` / `witnessFor_typed` | Same marked constant. The type comes from `callInfo.printType` (`Monomorphize/DynamicTypes.elm` ~113, pre-erasure type). | Same. |
| F8 | `Intrinsics.elm:745-758` `withValueEqType` | `eco.value.eq` `type_id` (discardable, JVM only, `valueEqTypes`). | Key or id. |
| F9 | `Functions.elm:98-128, 197-206, 331, 370-381` | Port and flags registration constants (marked); `@main` `eco.flags_type`; `noFlagsType = 0xFFFFFFFF`. | The sentinel is not a key. |
| F10 | `Expr.elm:1032, 6664, 6880, 7882`; `Functions.elm:1718, 1919`; `ParserSpan.elm:623` | Register list/record/tuple/ctor/enum/sequence types and **discard the id**. | Puts types in the table that no code references (this is where the 10.5k self-compile types come from; the compiler has no Debug sites). Needed for completeness (host `eco_type_lookup`, Dynamic child walks). |
| F11 | `StableNames.elm:878-896` `typeKey`; `StableHash.elm:104-113` | 52-bit `finish`, `typeKeyBase` = 2^32. | 52-bit portable hash, a single lane. |
| F12 | JS backend `Eco/Kernel/Dynamic.js:15-51`, `JsonAuto.js:12-14` | No table; stubs (`witnessFor` → `Witness 0`). | Nothing. |

### 1.2 Dialect and lowering (C++)

| # | Site | Assumes |
|---|---|---|
| D1 | `Ops.td:510-522` `eco.dbg` `arg_type_ids` DenseI64; `:529-564` `Eco_TypeTableOp` (+`type_keys`) | One table per module (CGEN_035). |
| D2 | `dialect/EcoTypeKeys.{h,cpp}` (121 lines), `Passes/EcoDensifyTypeIds.cpp` (39 lines); `EcoPipeline.cpp:84` first pass; `jvm/EcoJvmDriver.cpp:234-240` | Rewrites keys to ranks; a no-op without `type_keys`. After it, everything below sees dense ids. |
| D3 | `EcoToLLVMErrorDebug.cpp:56-128` `DbgOpLowering` | Packs `(kind<<30) \| (id & 0x3FFFFFFF)` as an **i32 compile-time constant** stored to an alloca. Needs id < 2^30 and known at compile time. |
| D4 | `EcoToLLVMGlobals.cpp:149-470` `TypeTableOpLowering` | Emits `__eco_types_array` etc. as byte blobs and `__eco_type_graph` (External, constant). Field `type_id` at offset 0 is `types[i].type_id == i`. Nullable name index must fit 20 bits (`:440-447`). If `__eco_type_graph` already exists, the op is erased. |
| D5 | `EcoToLLVMGlobals.cpp:572-634` `__eco_init_globals` | Calls `eco_register_type_graph(&__eco_type_graph)` **once**, first. |
| D6 | `EcoToLLVMGlobals.cpp:636-660` `createProgramInfo`; `EcoToLLVM.cpp:337-345, 778` | `__eco_program_info = {&__eco_type_graph, u32 flags_type, 0}` is a **static constant** read at load time (embed), so the flags id must be known at compile time. |
| D7 | `EcoSplit.cpp:702-860` | A global goes to its first placed referrer's partition, else partition 0. Cross-partition references become External declarations (`:636-652`). `externalizeAllLocals` (`EcoBackend.cpp:875-897`) relies on whole-program-unique names. |
| D8 | `EcoReachability.cpp:111-138, 157-172` | **Rejects** any linkage other than External/Internal/Private on a reached definition, and hidden definitions. Internalizes non-root External definitions. Roots are `main` and `__eco_init_globals`. |
| D9 | Codegen overall | **No linkonce/linkonce_odr/weak/COMDAT/custom sections/`llvm.used`/`global_ctors` anywhere** (only classifiers treat weak as interposable: `EcoSymbolGraph.cpp:181-184`, `EcoGcFreePropagation.cpp:201-204`). |
| D10 | `EcoUnitPlan.h:1-23, 77-80`; `EcoUnitLowering.{h,cpp}` | JIT: unit 0 is `__eco_init_globals`, unit 1 is `main`, and one **data unit** holds every global (sliced every 2000 globals under JITLink, `EcoUnitLowering.cpp:245-290`). Tier-1 objects may define **only bodies**: no data, no other symbols (`EcoUnitLowering.h:178-195`, `.cpp:172-211`). |
| D11 | `jit/EcoRunCache.h:13-21`, `EcoUnitDigest.h:6-13`, `EcoUnitCache.h:45` | **A per-unit object cache exists today (JIT)**, keyed by BLAKE3 of the unit's MLIR. Code-unit digests contain the dense id constants, so renumbering invalidates every unit that uses a shifted id. The table is only in the data unit's digest. |
| D12 | `jit/EcoLazyEngine.cpp:1170-1178`, `EcoProgramLoader.cpp:150-200, 311`, `EcoJIT.cpp:580-840` | One program per process, one JITDylib. The data unit is linked first. `initGlobals` is called once. ORC drops weak duplicates, but `checkComplete(1)` fails on an object that materializes nothing; RuntimeDyld (macOS, Windows) records weak losers. |
| D13 | `EcoNativeDriver.cpp:190-260, 569-1462`, `eco-boot.cpp:884` | AOT has **no per-unit object cache** (partitions go to temporary files). Linux runs ld.lld or bfd directly (musl `-static`, host `-pie`, shared; `--allow-multiple-definition` in host-static at `:1294`). macOS uses clang→ld64. Windows uses clang-cl→lld-link `/WHOLEARCHIVE`, and weak declarations are avoided there (`eco_order_weak_stub_win32.cpp`, `eco_entry.cpp:60-71`). |

### 1.3 Runtime (C++)

| # | Site | Assumes |
|---|---|---|
| R1 | `TypeInfo.hpp` (whole file) | Flat arrays, u32 indices everywhere (`elem_type_id`, `fields[].type_id`, `first_field`, `first_ctor`, `name_index`, `meta_items`). `type_id == index` (`:155-158`). |
| R2 | `TypeGraph.hpp:39` `kNoType=0xFFFFFFFF`; `:45-65` one `std::atomic<const EcoTypeGraph*> g_graph`; `valid(id)` = `id < type_count`; `info(id)` = `types[id]`; `:68-171` accessors by global index | Dense, a single graph, bounds-check validity (needed for sentinels and host-supplied ids). |
| R3 | `TypeGraph.cpp:17-24, 145-151, 568-570` `setGraph` / `eco_register_type_graph` | Publish-only and thread-safe. A different pointer replaces the graph and bumps `graphGeneration`, which no production code reads. No merging. |
| R4 | `TypeGraph.hpp:178-275` `Slot{u32 type}`, `View`, cursors | u32 ids flow through every walk. |
| R5 | `RuntimeExports.cpp:4042-4056` `eco_dbg_print_typed(u64*, u32* type_ids, u32)`; `:4871-4893` `eco_value_to_string_typed(_slot)(…, i64)` | 30-bit id + 2-bit kind. |
| R6 | `DynamicHeap.hpp:40-58, 75, 95-104` | The **id is stored in heap objects** (Dynamic slot 0, Witness slot 0) as an unboxed Int, `(i64)u32`. |
| R7 | `JsonMapping.cpp:83-91, 248-260, 296, 366, 751-769` | The id is stored in the `kView` 0xFFF5 heap object. A thread_local `unordered_map<u32,string>` cache is never invalidated. |
| R8 | `DynamicBuilder.{hpp,cpp}` (`:176, 226-314, 544-752`), `DirectStore.hpp:111`, `SnapshotStore.cpp:413-420` | Equality `e == *typeId`; `kJsonAny = 0xFFFFFFFE`; ids written into in-memory snapshots. |
| R9 | `ElmCoreContainers.cpp:51-67` `compareComparable` | `tg::valid`/`info`. |
| R10 | `SnapshotSpace.hpp:62-63`, `PortRuntime.hpp:106-113, 155-162, 315`, `PortRuntime.cpp:377-409, 577-624, 713-727`, `PlatformRuntime.cpp:854-865` | Port, flags and snapshot store `(graph*, u32 id)` and compare both. In-process only. |
| R11 | `embed/eco_embed.cpp:72-87, 287, 301` | `ensureGraph()` runs **at load time** from `__eco_program_info.graph`. |
| R12 | `include/eco/eco_embed.h:231-297` | **Public ABI**: `typedef uint32_t eco_type`, `ECO_TYPE_NONE`, `eco_type_count()` ("ids are 0 to count-1"), `eco_type_generation`, `eco_type_lookup(printed)`, field/ctor accessors. |
| R13 | `embed/EcoValue.cpp:824-835, 1071-1085`; `EcoBuilder.cpp:126-287` | Lookup by name scans `0..type_count-1` and is cached by graph pointer. |
| R14 | `embed/eco_node_addon.cpp:170, 467-475, 914-925` | Crosses to JS **by printed name**, not by id. |
| R15 | GC (`allocator/` collector files) | Never consults type info (grep: no `tg::` in GC code). |

### 1.4 Kernels

| # | Site | Assumes |
|---|---|---|
| K1 | `elm-kernel/src/core/DebugExports.cpp:59-82`, `KernelExports.h:519-524` | `toString_typed*(…, i64 type_id)`; -1 means untyped. |
| K2 | `elm-kernel/src/core/PlatformExports.cpp:155-167`, `KernelExports.h:552-556` | `registerIncoming/OutgoingPort(name, i64)`, `registerFlagsType(i64)`, narrowed to u32. |
| K3 | `experimental-kernel/src/eco-experimental/Dynamic/DynamicExports.cpp:246-297` | `Eco_Kernel_Dynamic_from_typed{,_Int,_Float,_Char}(v, i64)`, `witnessFor_typed(unit, i64)`, `typeIdOf → i64(u32)`. Narrowed to u32. |
| K4 | `DynamicExports.cpp:44-227, 348-465` | Structural walk: kind, prim, builtin, opaque flags, ctors (names, tags, fields, Nullable bit-decoding), `meta_items` type args, record name order, function args/result, type name. `intList` maps kNoType to **-1, which round-trips through Elm** back into kernels (`:223-228`). |
| K5 | `experimental-kernel/src/Dynamic.elm:107`, `Dynamic/Internal.elm:43-76, 199-291` | `toAs`: `witnessId w == typeIdOf d` (**Int equality**). `type Type = Type Int`, `type Witness a = Witness Int`. `Debug.toString` of either prints the number. |
| K6 | `elm-kernel/src/json/JsonExports.cpp:663-674, 1236-1283, 1296-1665, 2454, 2695`; `JsonAutoExports.cpp:32-34` | Json.Auto: the id is stored in the `kDecAuto` decoder node. Fast path `view.id == typeId` (`:1651`). A thread_local `unencodable` cache keyed by id is never invalidated. |
| K7 | `test/eco-system/src/DynamicEqualityTest.elm`, `DynamicRoundTripTest.elm:211-216`, `DynamicInspectTest.elm:55,91`, `PortDynamicEchoTest.elm`; `test/allocator/TypeGraphTest.cpp:647-662` | Require: the same type from two sites gives `==` Dynamics; `from 1 /= from 1.0`; a hashed set of equal Dynamics dedups; **an id reached by a graph walk equals a witness constant emitted in code**. |

**What Dynamic needs.**
- (a) An i64 handle that fits an unboxed Int heap slot and is an Elm `Int`.
- (b) O(1) equality.
- (c) A structural walk yielding more handles.
- (d) A validity test for arbitrary handles, including the sentinels -1, `kNoType` and `kJsonAny`.
- (e) name → handle for hosts.

The identity it needs: canonical within one process and program (same layout key ⇒ same handle, whether emitted or reached by a walk; distinct types differ); per-build only. Nothing persists ids or compares them across programs (`plans/dynamic.md:617`, `Dynamic.elm:48-49`). Ordering is never used.

Implicit requirement: hashes of Dynamics and `Debug.toString (Type …)` are deterministic run to run today. **A raw pointer handle would make them ASLR-dependent.**

### 1.5 JVM

| # | Site | Assumes |
|---|---|---|
| J1 | `EcoJvmDriver.cpp:234-240` | Densify first. |
| J2 | `JvmTypeTable.cpp:53-114` | `ecotypetable 1` text payload, position = id. |
| J3 | `EcoToJvmModule.cpp:200-221, 304-329` | Exactly one table; `<clinit>` of the main class calls `TypeTable.register(String[])` in 65,535-byte chunks, **once**. `:33-34` ignores `eco.flags_type`. |
| J4 | `EcoToJvmEquality.cpp:75-95, 137-347, 554, 582, 643, 680, 730` | `eq$<id>`, `eq$<id>$<tag>`; walks `types[id]`/`fields`/`ctors`/`strings`/`type_meta` by index; methods in id order; `std::map<int64_t,…>`. |
| J5 | `EcoToJvmHeap.cpp:383-420, 563-580, 609-677, 693` | `primitiveTypeId` rescans the table (`id < types.size()`); `eco.dbg` `lconst(id)` (no kind packing on the JVM). |
| J6 | `EcoToJvmShapes.cpp:219-288` | Walks the table by index; shape names come from layout letters, not ids. |
| J7 | `EcoToJvmHash.cpp:59, 110, 164` | Ignores `type_id`. |
| J8 | `runtime/jvm/.../TypeTable.java:51-61, 67, 111-194, 260-292, 375, 406-483`; `Printer.java:33-165, 374-1160` (30-bit word `:52-89, 470`); `Rt.java:465-531`; `platform/Flags.java:53-60, 104-300`; `Ports.java:74-134, 212-215, 297-299, 396-405`; `PortJson.java:99-280`; `elm-kernel/jvm/.../Debug.java:38-50`, `Platform.java:80-93`, `json/JsonValue.java:32,107`, `html/JsonRead.java:22`; `experimental-kernel/jvm/.../Dynamic.java:63-90, 288-325`, `JsonAuto.java:44,66`, `dynamic/TypeGraph.java:17-35`, `Walker.java`, `AutoDecode.java:263`, `JsonMapping.java:188, 494, 703-719` | **Java `int` dense ids** everywhere. `(int)` casts would silently truncate a 64-bit key (`Flags.java:105`, `PortJson.java:101,249`, `Printer.java:52-89,470`, Dynamic). One global table. |
| J9 | Output shape | One jar per program; **no per-unit classes, no class caching**. Stable keys give the JVM no incremental benefit today. |

### 1.6 Tests and tools that hard-code ids or layout

- **Codegen:** `test/codegen/` `type_table_meta_llvm.mlir`, `type_table_wrapper_nullable_{llvm,print}.mlir`, `typetable_polymorphic_constraint.mlir`, `dbg_{all_values,multiple_args,unboxed_types}.mlir`, `list_cursor_{fused_walk,escape_slot}.mlir`, `gcfree_plan_list_pos_view.mlir`, `densify_type_ids{,_unknown_key}.mlir`, `jit_flags_bad.mlir`, `jit_spec_flags_bad.mlir`.
- **JVM lowering:** 20 of 47 files in `test/jvm/lowering/` carry hand-written dense tables (`value-eq-program.mlir` pins "26 eq$ methods", `heap.mlir:41-126`). `test/jvm/dialect/{value-eq-types,type-table-layouts,shapes}.mlir`.
- **JVM selftests:** `TypeTableTest`, `PrinterTest`, `PrinterRawSlotsTest`, `support/Programs.java:15`, `PlatformTest.java:189-193`, `PortJsonValueTest.java:19`, `DynamicFixture`.
- **Runtime:** `test/allocator/TypeGraphFixture.hpp` (builds flat graphs, `setGraph`), used by `TypeGraphTest`, `SnapshotTest`, `ExternalBodyTest`, `TensorObjectTest`, `test/platform/PortDirectTest`, `test/kernel/JsonKernelTest`, `test/embed/Eco{JsonDriver,Builder,Cpp,Value}Test`.
- **Compiler:** `compiler/tests/.../CodeGen/{DbgTypeIds,TypeTableMeta,TypeTableUniqueness,Invariants}.elm`, `GenerateMlir/{PortRegistrationTest,StableNamesLocalityTest,BackendModule}.elm`, `IR/Typed/TypeTableTest.elm` (the `.ecot` table, unrelated).

### 1.7 Summary table

- **Option 1 (pure)** = ids become descriptor pointers everywhere.
- **Option 1R** = per-key descriptor globals referenced by symbol from code, with runtime-assigned dense ids (recommended, §2.2).
- **Option 2** = dense table kept, with a per-key id slot defined by the link step.

| Site | Assumes | Breaks, opt 1 (pure) | Breaks, opt 1R | Breaks, opt 2 |
|---|---|---|---|---|
| F1 probing | order-dependent keys | yes (cross-unit) | replaced by a 2-lane key, no probing | yes (cross-unit) |
| F2 content = f(key, repr facts) | whole-program repr | ODR hazard | ODR hazard, guarded by `shape_hash` | no (link builds the table) |
| F3/F4 one table, built last | whole program | yes | replaced by per-type ops | table moves to the link unit |
| F5-F9 emitted ids | compile-time constant | yes | yes: become symbol refs | yes: become slot loads |
| F10 discarded registrations | must be in the table | needs a root list | root list | link list |
| D1/D2 op + densify | one table | replaced | kept for flag off; new ops | kept |
| D3 dbg packing | id known at compile time | yes | load + OR at run time | load + OR |
| D4 table lowering | flat blobs | replaced | new desc lowering | moves to link |
| D5 init registers once | one graph | changed | `eco_register_type_descs` once | unchanged |
| D6 program_info static id | compile-time id | yes | desc pointer in info | slot pointer |
| D7 EcoSplit placement | first referrer | — | pin descs to the data partition | pin slots |
| D8 Reachability linkage | Ext/Int/Priv only | blocks linkonce | blocks only the later linkonce step | no |
| D9 no comdat anywhere | — | new ground | new ground (follow-up) | none |
| D10 tier-1 no data | — | descs only in data unit | same | same |
| D11 JIT unit cache | ids in digests | fixed | **fixed** | fixed |
| D13 platform linkers | — | COMDAT/weak per platform | only for future separate compilation | none |
| R1/R2/R4 flat u32 graph | dense | **rewrite** (~1-2k lines) | **unchanged** (rebuilt at start-up) | unchanged |
| R5 dbg 30-bit | dense id | yes | unchanged | unchanged |
| R6/R7/R8 ids in heap | u32 in Int slot | pointer fits i64 but **ASLR-dependent hash/print** | unchanged | unchanged |
| R10/R11 graph+id pairs | one graph | changed | unchanged | unchanged |
| R12/R13 public `eco_type` u32, count, scan | dense | **ABI break** | unchanged | unchanged |
| K1-K3 kernel i64 → u32 | dense | yes | **unchanged ABI** | unchanged |
| K4/K5 -1 sentinel, Int equality | dense, canonical | yes | unchanged | unchanged |
| K6 Json.Auto | u32 in heap | yes | unchanged | unchanged |
| J1-J8 JVM | `int` dense | **rewrite** (1.5-2.5k lines) | eco-jvmc densifies descs at compile time (~150 lines) | same as today |
| Tests | dense literals | most | only front-end text/lit fixtures | link fixtures |

---

## Part 2: Design

### 2.1 Why pure option 1 is the wrong runtime model

1. Pointers as Elm-visible handles make `==`-hash of Dynamic and `Debug.toString (Type n)` ASLR-dependent (K5, R6).
2. They break the public `eco_type` u32 ABI and `eco_type_count`/scan (R12).
3. They break the -1 sentinel round trip through Elm (K4) and the `valid(id)` bounds check that protects against host-supplied garbage (R2).
4. They need a rewrite of every walker (TypeGraph, DynamicBuilder, JsonMapping, JsonExports, EcoValue) and of the whole Java runtime, which cannot hold native pointers (J8).

None of this buys locality. **Locality is decided entirely by what the object code of a function contains**, not by what handle the runtime uses internally.

### 2.2 Recommended: Option 1R, per-key descriptors at code/link level with runtime-dense ids

- **Code and link level: exactly option 1.** Every type is its own global `__eco_type_<A>_<B>`, named by its stable key and self-contained. Descriptors refer to each other by symbol. Code refers to a descriptor by symbol. There is no position-dependent table in any compiled artifact.
- **Runtime level: interning.** `eco_register_type_descs` (once, from `__eco_init_globals` / embed `ensureGraph`) takes the root list:
  1. It closes it over child pointers and dedups by key, checking `shape_hash`.
  2. It sorts by key and assigns `runtime_id = rank`.
  3. It **writes the id into each descriptor's first word**.
  4. It builds today's flat `EcoTypeGraph` from the descriptors and calls `setGraph`.

  From then on every reader (R1-R14, K1-K7) is unchanged. Ids are dense, canonical per key, deterministic run to run, never persisted. Since the ids are ranks in key order, as in s4, **the run-time graph is identical to the s4 table**: this gives an exact A/B oracle (§2.10 step 7).
- **A use site** loads `i32 [@__eco_type_K + 0]` and passes it to the unchanged kernel ABI. This is one PC-relative load instead of an immediate.

#### 2.2.1 Descriptor layout (`runtime/src/allocator/TypeDesc.hpp`, new)

```c
struct EcoTypeDesc {              // one LLVM global per type; align 8; WRITABLE (.data): word 0 is filled at registration
  uint32_t runtime_id;            // 0xFFFFFFFF in the image; the dense id after eco_register_type_descs
  uint8_t  kind;                  // EcoTypeKind (unchanged numbering)
  uint8_t  builtin;               // EcoBuiltin (type_meta.builtin)
  uint8_t  flags;                 // kTypeOpaque | kTypeFunctionBearing | kDescHasMeta(0x80)
  uint8_t  version;               // 1
  uint64_t key_a, key_b;          // stable key: two independent 52-bit StableHash lanes (identity)
  uint64_t shape_hash;            // hash of this descriptor's own content, children written by key (checks)
  const char* name;               // type_meta name "Module.Name", or null for a structural type
  uint32_t n;                     // Primitive: EcoPrimKind; Tuple: arity; Record: field count; Custom/Wrapper/
                                  // Tagged: ctor count; Function: arg count; Polymorphic: constraint;
                                  // Nullable: null word bits (bit 0 null-cons, bits 1-10 word index, HEAP_085)
  uint32_t n_items;               // type_meta item count
  const void* a;                  // List: elem desc; Tuple/Record: EcoFieldDesc[n] (record in heap-layout order);
                                  // Custom*: EcoCtorDesc[n] by tag; Function: const EcoTypeDesc*[n];
                                  // Nullable: the field's desc
  const void* b;                  // Function: result desc; Nullable: const char* names[2] {null ctor, value ctor}
  const void* items;              // Custom*: const EcoTypeDesc*[n_items] type args;
                                  // Record: const uint32_t[n_items] slot indices in field-name order
};
struct EcoFieldDesc { const char* name; const EcoTypeDesc* type; };             // 16 B; name null for tuples
struct EcoCtorDesc  { uint32_t tag; uint32_t field_count; /* bit 31 = bare (Tagged) */
                      const char* name; const EcoFieldDesc* fields; };          // 24 B
```

**Every field of `EcoTypeInfo`, `EcoFieldInfo`, `EcoCtorInfo`, `EcoTypeMeta` and `meta_items` has a home.** Nothing is dropped. The 20-bit Nullable name-index limit (D4) disappears from codegen: the runtime assigns string indices.

**Self-containment.** Each descriptor is **one** LLVM global with a literal struct initializer:

```
{ header, [k x FieldDesc], [m x CtorDesc], [p x ptr], [q x i32], [bytes of NUL-terminated names] }
```

- Its internal pointers are `getelementptr` constant expressions on **itself**.
- Pointers to other types are `addressof @__eco_type_X`.

So one type is one symbol, one section, and (later) one COMDAT. There are no auxiliary private globals; that matters on Mach-O, where only whole symbols are coalesced.

**Recursion.** Recursive and mutually recursive types are ordinary cyclic relocations between globals, with no ordering constraint. Today's `Context.elm:715-720` rule that drops self-fields from the registration worklist is unaffected.

**Size.** Pointers are 8 B where indices were 4 B, and strings are no longer shared across types (ctor field names `field0…`). Estimate ~2-3× today's table bytes. Self-compile: 10,538 types, about +1-2 MB on a 118 MB binary (to be measured, §2.11). Optional later saving: write ctor field names as null and let the runtime synthesize `fieldN`.

#### 2.2.2 Key and collisions

- `key_a = StableHash` of the layout-key walk (today's `typeKey - 2^32`). `key_b` = the same walk from a second seed.
- The symbol is `__eco_type_<13 hex of a>_<13 hex of b>`: 104 bits. For n = 10^5 types the collision probability is ~ n²/2^105 ≈ 2.5·10^-22.
- **There is no probing.** Probing is order-dependent and cannot be coordinated across separately built units.
- Front end, whole program, today: `Context` crashes on two layout keys with equal (a,b) ("stable type key clash"). The census `typeKeyCollisions` counts a-lane-only clashes for information.
- Registration: two distinct addresses with an equal key must have an equal `shape_hash`, else `eco_fatal("type descriptor ODR clash <key>")`. This covers JIT duplicates and future unit lists without linker dedup.
- Future thin link: the per-unit summary lists key → shape_hash, and the link fails on a mismatch. This is the only check that sees linker-deduplicated AOT copies, because after linkonce dedup only one copy survives.
- **ODR rule (F2).** The descriptor content depends on whole-program repr facts, so a unit's cache key must cover the repr facts of every type it emits a descriptor for. Its code depends on the same facts already, so this adds no new key component, but it must be written down (invariant below).

#### 2.2.3 MLIR before lowering

```mlir
eco.type_desc @__eco_type_0a1b…_77c2… <{key = array<i64: A, B>, shape = H : i64, kind = 4 : i32,
    name = "Main.Tree", builtin = 0 : i32, flags = 0 : i32,
    ctors = [[0, "Leaf", 0, []], [1, "Node", 0, [["field0", @__eco_type_…], ["field1", @__eco_type_…]]]],
    type_args = [@__eco_type_…]}>                 // per kind: prim / elem / elems / fields+name_order / ctors /
                                                   // nullable {field, null_word, null_name, value_name} / args+result
%t = eco.type_id @__eco_type_K : i64               // Pure; no operands
eco.dbg %a, %b <{arg_types = [@__eco_type_S, @__eco_type_K]}>   // replaces arg_type_ids under the flag
eco.value.eq … {type = @__eco_type_K}              // discardable, JVM only
func.func @main … attributes {eco.flags_type = @__eco_type_K}   // or 0xFFFFFFFF (int) for none
```

- **Front-end text locality.**
  - A function body names descriptors only by key-derived symbols.
  - A descriptor's text depends only on its own type, its repr facts and its children's keys.
  - The trailer emits descriptors sorted by key, so adding a type inserts one op and changes no other text.
  - There is no `type_keys` attribute, no root op and no ranks anywhere in front-end output.
  - The root list is derived by the lowering from "all `eco.type_desc` in the module".
- **`eco.type_id` is a new op**, against the "no dialect ops for small primitives" memory. The reason: s4's marked-`arith.constant` trick depends on running before CSE/folding, and a symbol-carrying constant would be folded or merged incorrectly. A symbol op is the robust form. It is not a small primitive, and it lowers to one load.
  - Fallback if we want zero new value ops: a gc-leaf call `eco_type_id(ptr)` on an `llvm.mlir.addressof`. This costs a call and needs eco-level `addressof`, so it is not recommended.

#### 2.2.4 Lowering (native)

- **`TypeDescOpLowering`** (new, in `EcoToLLVMGlobals.cpp` next to `TypeTableOpLowering`). It emits one global per descriptor, `isConstant=false`, External, hidden in JIT/library outputs, in one-module builds.
  - Later, for separately compiled units: `linkonce_odr` + `comdat any` (ELF, COFF) / `weak_odr` (Mach-O).
- **Roots.** It emits `__eco_type_roots` = `[N x ptr]` of every descriptor (key order) and `__eco_type_root_count`.
  - Future: per-unit `__eco_type_roots$u`; the link unit holds the list of lists, which matches `10-thin-link-design.md` §5.5's `__eco_init_globals$u` pattern.
- **`__eco_init_globals`** calls `eco_register_type_descs(&__eco_type_roots, N)` instead of `eco_register_type_graph`.
- **`createProgramInfo`** becomes `{u32 version=2, u32 root_count, ptr roots, ptr flags_desc-or-null}`. `eco_embed.cpp:74-87` `ensureGraph()` registers from it at load time. A flags id is `flags_desc->runtime_id` after registration. Version 1 (old layout) is still accepted while the flag exists.
- **`eco.type_id`** lowers to `llvm.load i32 (addressof @K)` + `zext` to i64.
- **`DbgOpLowering`** (`EcoToLLVMErrorDebug.cpp:81-128`): with `arg_types`, each word is `load i32 @K | (kind<<30)` stored to the same alloca. The runtime is unchanged.
- **`EcoSplit`**: pin every `__eco_type_*` and `__eco_type_roots` to partition 0 (data). Without this, placement follows the first referrer and moves with edits (D7).
- **JIT**: descriptors are globals, so they go in the data unit (D10). Tier-1 objects only reference them, which is allowed.
- **`EcoReachability`**: no change for External. The roots array keeps unreferenced descriptors alive through `__eco_init_globals`.

#### 2.2.5 Runtime API

| Today | New |
|---|---|
| `eco_register_type_graph(const void*)` (`TypeGraph.cpp:568`) | Kept, for hand-written tables and tests. New: `eco_register_type_descs(const EcoTypeDesc* const* roots, uint32_t n)`, idempotent (`std::call_once` per roots pointer). It closes over children, dedups and checks by key, sorts, assigns ranks, writes `runtime_id` into every copy, builds the flat `EcoTypeGraph` (strings deduplicated by content) and calls `setGraph`. ~250 lines. |
| Kernels with `i64 type_id` (K1-K3), `eco_dbg_print_typed`, `eco_value_to_string_typed*`, port/flags registration, `eco_type` public API, SnapshotStore, Dynamic heap slots | **Unchanged.** They receive the runtime id. |
| `__eco_program_info.flags_type` (static) | `flags_desc` pointer; the id is read after registration. |
| Caches keyed by id (`JsonMapping.cpp:248`, `JsonExports.cpp:663`) | Unchanged. Still one graph per process; they could read `graphGeneration` as a hygiene fix. |

- **Does anything still need a registry?** Yes: `eco_type_count`, `eco_type_lookup`, Dynamic graph walks, and host builders need *all* types, including F10's discarded registrations.
  - The root list provides it, built by the compiler and not by the linker.
  - Linker-section collection (`__start_`/`section$start$`/`.CRT$`-style grouping) is not needed and would be platform-specific. Lazy registration would make `eco_type_lookup` incomplete.
- **Thread safety.** Registration happens before the eco thread or at load time (embed). `runtime_id` is written once before any Elm code runs, then published by `setGraph`'s release store.

#### 2.2.6 Type equality (Dynamic)

Equality stays **integer equality of runtime ids**, and ids are canonical per key by construction.

- **AOT, one module:** one definition per key.
- **AOT, later linkonce:** the linker keeps one copy, and the roots of all units point at it.
- **JIT:** one data unit, one copy. Even if two copies were ever loaded (several tiers or modules), registration dedups by key, and writing the same id into every copy makes their `runtime_id` loads agree.

So pointer equality of descriptors is **never** relied on. That makes it valid everywhere, including RuntimeDyld platforms where weak dedup is shaky (D12). The tests in K7 (a walked id equals an emitted witness id; the same type at two sites is `==`) hold by construction.

#### 2.2.7 JVM

- eco-jvmc gets one new step in place of densify (`EcoJvmDriver.cpp:234`): `eco::lowerTypeDescsToTable(module)`, shared C++ in `dialect/EcoTypeKeys.cpp`. It:
  1. collects the `eco.type_desc` ops in key order;
  2. synthesizes today's dense `eco.type_table` (same attributes, ranks);
  3. rewrites `eco.type_id` to `arith.constant rank`, `arg_types` to `arg_type_ids`, `type` to `type_id`, and `eco.flags_type @K` to the rank.
- Everything downstream (J2-J8) and **all Java code are unchanged**. The payload is byte-identical to s4 for the same program, which gives a test oracle.
- Rationale: the JVM output is one jar with no unit caching (J9), so compile-time ranks cost no locality.
- Optional follow-up: `eq$<A>` method names for diff-stable class files.
- The same function is the **native fallback**: a backend flag `--type-descs=table` runs it first and lowers exactly as s4. This is the escape hatch if a platform's descriptor lowering ever misbehaves.

#### 2.2.8 Platforms and linkers

No linkonce is needed for the minimal version: today every AOT and JIT build lowers one whole-program module (D7, D12), so External single definitions plus symbol references already give object-level locality. Linkonce is needed only when units are compiled and cached separately (AOT has no object cache yet, D13).

| Target | Minimal (External, one module) | Later (separately compiled units) |
|---|---|---|
| ELF glibc (lld/bfd, `-pie`) | OK. Descriptor pointers need relative relocations in `.data` (startup cost ~µs) | `linkonce_odr` + `comdat any`, hidden. Change `EcoReachability.cpp:111-172` to accept linkonce_odr hidden. `--allow-multiple-definition` (host-static) hides mistakes, so keep the thin-link key/shape check. |
| ELF musl `-static` (bundled lld) | OK. No dynamic relocations | Same COMDAT; no interposition. |
| Mach-O arm64 (ld64) | OK | `weak_odr`/`linkonce_odr` becomes a weak definition, coalesced by ld64. Works **because** each descriptor is a single symbol (§2.2.1). |
| COFF (lld-link `/WHOLEARCHIVE`) | OK | `comdat any` (not weak externals, which collide, `eco_order_weak_stub_win32.cpp`). |
| JIT (ORC, JITLink Linux / RuntimeDyld mac/win) | OK. Data unit only; tier-1 references only | Keep descriptors in the data unit; never linkonce in the JIT (avoids `checkComplete(1)` and RuntimeDyld duplicate records, D12). |

**Verdict:** option 1 is feasible on every shipped target. The only "not now" is linkonce, which is not needed until separate compilation exists; the fallback (`--type-descs=table`) exists regardless.

#### 2.2.9 Cost

- **Per use:** `mov K(%rip),%esi` (one L1 load, PC-relative, hidden) instead of `mov $imm,%esi`. eco.dbg adds one `or` per argument. Kernels are unchanged. This is equal or cheaper than an indexed table load: the runtime still does `types[id]` exactly as today.
- **Start-up:** O(types + fields + ctors) once. Self-compile has 10.5k types: estimated <1 ms and ~0.5 MB malloc, to be measured.
- **Binary:** +descriptor bytes −flat tables. Estimate +1-2 MB on self-compile (§2.11 (4)).

### 2.3 Option 2: dense table, link-step-filled per-key slots

**Mechanism.**
- Code loads `@__eco_tyid$K` (external i32). This is `11-reuse-mechanics.md` §5.1's proposal.
- Today's whole-program module defines the slots as constants (`= rank`) next to the dense table, in partition 0 / the data unit.
- Later, the link unit merges the per-unit type lists, numbers them, emits the table and the slot definitions.
- Absolute symbols (address = id) do not work with PIC/small code model: the address would need a GOT load anyway, and PE/Mach-O absolute symbols are awkward. So slots are data.

**Cost.** Runtime: one load (same as 1R). Kernels and runtime are unchanged. JVM: as 1R.

**What changes on an edit.** Function objects do not change; the data unit/link unit does. In the future the link unit needs every unit's full type contents (a summary channel of descriptor content), and the table is still one global artifact rebuilt each link (cheap).

**Versus 1R.** Similar size (front end the same; the backend emits slots instead of descriptors). Type information lives in the link unit instead of in units, so separate compilation needs a content-carrying summary. It is not what the user asked for. 1R gets the same object locality and keeps content in the units.

### 2.4 Other options

- **(c) Per-unit local tables + `(unit table, local index)` or a per-unit local→global map filled at start-up.** Code loads `@__eco_unit_tyids$u[local]`. Adding a type to unit U shifts only U's local indices, and U changes anyway. It needs a unit-aware front end, which does not exist (units are cut after codegen, D7/D10), plus per-unit table lowering and runtime merging by key. **Reject now.** It is 1R with extra indirection.
- **(d) Lazy registration by key on first use, cached per site or per unit.** Each use costs a branch plus a slow path. Without roots, `eco_type_count`/`lookup` and child walks would see a partial graph, which violates "same full information"; it also needs concurrent graph growth. **Reject as primary.** It is useful only if the JIT ever materializes data lazily; it composes with 1R (the `runtime_id == 0xFFFFFFFF` check is already the slow-path test).
- **(e) Keep keys (64-bit) as runtime ids with a hash-keyed runtime table.** This is s4's rejected (a): it breaks the u32 ABI (R12, K1-K3, J8 `(int)` truncation) and costs a lookup on every use. **Reject.**

### 2.5 "Add one type" by level

| Level | s4 (today) | 1R | 2 | (c) | Pure 1 |
|---|---|---|---|---|---|
| Front-end MLIR, per function | unchanged (keys) | unchanged | unchanged | unchanged except own unit | unchanged |
| Front-end MLIR, table/descs | table ranks shift | +1 `eco.type_desc` op | table shifts | own unit's table | +1 op |
| Per-unit object (function code) | **every function using an id ≥ insertion point** | **unchanged** | unchanged | own unit only | unchanged |
| Data unit / link output | table | +1 global, roots array | table + slots | merged | +1 global |
| JIT cache (D11) | invalidates code units with shifted ids | data unit only | data unit only | own unit | data unit |
| Runtime | ids shift | ids (ranks) shift, internal only | same | same | addresses |

### 2.6 Implementation size and risk

| Option | Files | Lines (rough) | Risk | Runtime cost |
|---|---|---|---|---|
| 1R | front end 5 (Context, TypeTable or a new TypeDescs, Expr, Functions, Intrinsics, Ops), Config 1; dialect 2 (Ops.td, EcoOps.cpp verifier); lowering 3 (EcoToLLVMGlobals, ErrorDebug, EcoToLLVM, plus EcoSplit pinning); runtime 3 (TypeDesc.hpp, TypeGraph.cpp, eco_embed.cpp); JVM 1 (driver) + shared EcoTypeKeys.cpp | Elm ~450, C++ ~900, tests ~600 | Medium: new data layout (no static checking between emitter and struct, as today), program-info version | = today (+1 load per use, ~1 ms start-up) |
| 2 | similar front end; backend slots + table kept | Elm ~350, C++ ~400 | Low to medium | = today |
| (c) | needs a per-unit front end | large | High | +1 indexed load |
| Pure 1 | all runtime walkers, embed ABI, Java runtime | 3-5k | High (ASLR hashes, ABI) | ≈ |

### 2.7 Recommendation and flag

**Implement 1R.** Gate it with its **own EcoConfig flag, `names.typeDescs`** (config hash token `ntd=1`, default off at first). It requires `names.stable` (a crash or warning if `typeDescs` is on with `stable` off). It needs its own flag because `names.stable` already has a measured A/B (s1-s4), and 1R has independent costs (binary size, start-up) that need their own A/B.

- The backend needs no flag: it dispatches on the module's content (`eco.type_desc` vs `eco.type_table`) and rejects both in one module.
- `--type-descs=table` (lowering option) forces the compile-time-ranks fallback for diagnosis.
- Flag off keeps the s4 path byte for byte until deletion.

### 2.8 Invariants (proposed wording)

- **CGEN_114 (new) TYPE DESCRIPTORS.** With `names.typeDescs` on (which requires `names.stable`):
  - The front end emits no `eco.type_table`. It emits one module-level `eco.type_desc @__eco_type_<A>_<B>` per registered type, in ascending (A,B) order. (A,B) are two independent 52-bit StableHash lanes of the type's layout-key walk (`StableNames.typeKeyPair`); there is no probing, and an equal pair for two layout keys crashes code generation.
  - A descriptor holds every fact the s4 table held for that type: kind, prim/constraint, builtin, flags, name, type args, record fields in heap-layout order with names and field-name order, ctors by tag with names, bare bit and fields, Nullable null word and names, function args and result.
  - It refers to other types only by descriptor symbol, never by number.
  - Every type id that code generation emits is a symbol reference: `eco.type_id`, `eco.dbg` `arg_types`, `eco.value.eq` `type`, `@main` `eco.flags_type` (or 0xFFFFFFFF).
  - `shape` is the hash of the descriptor's own content, children by key.
  - The content of a descriptor is a function of its key and the program's repr facts for that type (EraseWrappers, Nullable, Tagged, record layout). A cached unit is reusable only if those facts are part of its key.
- **CGEN_099 (amend).** Prefix: "With `names.typeDescs` off, …" (the rest unchanged). Add: "With it on see CGEN_114; no dense id or key appears in front-end output."
- **CGEN_035 (amend).** "… at most one `eco.type_table`, and never together with `eco.type_desc` ops."
- **CGEN_036 (amend).** Add: "or, with `arg_types`, each symbol names an `eco.type_desc` of the module."
- **CGEN_101 (amend).** "Every port/flags type id is an `eco.type_id` (typeDescs on) or a marked constant. `__eco_program_info` version 2 is `{2, root_count, roots, flags_desc}`."
- **CGEN_115 (new) DESCRIPTOR LOWERING.**
  - Each `eco.type_desc` lowers to one writable global of the same name (EcoTypeDesc, TypeDesc.hpp), self-contained: internal arrays and names are GEPs into itself; other types are addresses of their globals. Word 0 is 0xFFFFFFFF.
  - All descriptors and `__eco_type_roots` are placed in partition 0 / the JIT data unit, never in a tier-1 object.
  - `eco.type_id` and `arg_types` lower to a 32-bit load of word 0; no dense id is ever a code constant.
  - Linkage is External; linkonce_odr/COMDAT only once units are compiled separately, together with an EcoReachability amendment.
- **HEAP_109 (new) RUNTIME TYPE IDS.**
  - `eco_register_type_descs` runs once, before any Elm code and before the eco thread (or at embed load time). It closes the roots over children, merges descriptors with equal keys (a different `shape_hash` is fatal), numbers them densely in ascending key order, writes each number into word 0 of every copy, and publishes the equivalent flat EcoTypeGraph by `setGraph`.
  - Runtime type ids are process-local and per build: never persisted, never sent across a process boundary (hosts use printed names), never compared across programs.
- **FORBID_DBG_002 (new).**
  - With `names.typeDescs` on, no pass may fold, CSE across or duplicate-merge `eco.type_id` with constants; nothing may store a descriptor address into a heap object or an Elm-visible Int (handles are runtime ids only).
  - No code may embed a dense type id as an immediate.
- **NAME_001 (amend, kind 5).** "With `names.typeDescs` on a type is named by its descriptor symbol `__eco_type_<A>_<B>`; nothing in front-end or object output is positional (CGEN_114/115)."
- **JVM_DBG_001, JVM_EQ_002 (amend).** "eco-jvmc first rebuilds the dense table from `eco.type_desc` ops in key order (`eco::lowerTypeDescsToTable`), or densifies `type_keys`; the payload equals the s4 payload for the same program."

### 2.9 Theory docs to amend

- `design_docs/theory/compiler/mlir-generation.md` (type table → descriptors).
- `backend/eco-dialect.md` (new ops and attributes).
- `backend/lowering-passes.md` (TypeDescOpLowering, roots, EcoSplit pinning).
- `backend/jvm-backend.md` (desc→table step).
- `runtime/runtime.md` (registration, runtime ids).
- `verification/codegen-tests.md` (new lit tests).
- `docs/embedding.md` (program info v2; `eco_type` semantics unchanged).
- `design_docs/incremental-builds/11-reuse-mechanics.md` §5.1 (replace the "tyid slot" row with 1R).

### 2.10 Step list (each step builds and is testable alone)

**Minimal correct version: steps 1-7.** Steps 8-12 are follow-ups.

1. **Runtime: descriptors and registration.**
   - `runtime/src/allocator/TypeDesc.hpp` with `static_assert` sizes.
   - `eco_register_type_descs` in `TypeGraph.cpp` (dedup, shape check, sort, rank, write ids, build flat graph, `setGraph`).
   - Test: `test/allocator/TypeDescTest.cpp` hand-builds recursive, mutually recursive, Nullable, Tagged, record name-order and function descriptors, including a duplicate copy; registers them; asserts equality with the same graph built by `TypeGraphFixture`; asserts that the duplicate copies get equal ids and that a shape mismatch is fatal (death test).
2. **Dialect.**
   - `eco.type_desc` (symbol op, module-level, verifier: refs resolve, kinds consistent), `eco.type_id` (Pure), optional `arg_types` on `eco.dbg`, discardable `type` on `eco.value.eq`, symbol-valued `eco.flags_type`. Verifier forbids table + descs together.
   - Watch the stale `Eco*.inc` gotcha.
   - Lit: `test/codegen/type_desc_verify.mlir` (parse, verify, errors).
3. **Shared desc→table conversion** `eco::lowerTypeDescsToTable` (EcoTypeKeys.cpp).
   - Lit: `type_desc_to_table.mlir`. FileCheck the synthesized table against the hand-written s4 equivalent of `type_table_meta_llvm.mlir`.
4. **JVM.** Call step 3 in `EcoJvmDriver.cpp` before `fuseUncons`.
   - Lit: `test/jvm/lowering/type-desc-payload.mlir` (payload identical to the table form); `test/jvm/dialect/value-eq-types-desc.mlir`. `check-jvm`.
5. **Native lowering.**
   - `TypeDescOpLowering`, roots, `__eco_init_globals` call, program info v2 + `eco_embed.cpp` `ensureGraph`, `eco.type_id`/`arg_types` lowering, EcoSplit pinning, `--type-descs=table` fallback.
   - Lit:
     - `type_desc_llvm.mlir` (global layout, self-GEPs, no rank constants in functions);
     - `type_desc_print.mlir` (JIT run: Debug.log of a recursive custom type, a record, Maybe/Nullable, a Tagged union; same expected output as `type_table_wrapper_nullable_print.mlir`);
     - `dbg_unboxed_types_desc.mlir`;
     - `jit_flags_desc.mlir`.
   - `cmake --build build --target check`.
6. **Front end.**
   - `Config.elm` `names.typeDescs` + hash token.
   - `StableNames.typeKeyPair` (second lane).
   - `Context` registry keyed by pair, with a clash crash.
   - `TypeTable.generateTypeDescs` (reuses the `processType` classifiers per type, children by symbol).
   - The sites F5-F9 emit symbol forms.
   - Census `typeDescs` on the NAMES line.
   - Elm tests:
     - `TypeTableMetaTest`, `DbgTypeIdsTest`, `PortRegistrationTest` and `TypeTableUniquenessTest` get a typeDescs variant;
     - `StableNamesLocalityTest`: add a type and assert that every function's text and every other descriptor's text are unchanged;
     - a `StableNamesTest` case for lane independence.
   - `elm-tests`.
7. **E2E A/B oracle.**
   - Env `ECO_DUMP_TYPE_GRAPH=path` makes the runtime dump the registered flat graph. For each Debug/Dynamic/port E2E program, the dump with typeDescs on must equal the dump with it off (both are key-ranked). Restrict this to a CI-free local gate if it needs two builds.
   - `full`, `TEST_FILTER=` for the eco-system Dynamic/port tests, the embed tests, `full-jvm`.
   - **The minimal version is complete here.**
8. **Measure (§2.11), then flip the default to on**, with a NAME_001/CGEN_114 status update.
9. **Delete the old path:** the `eco.type_table` front-end output, `type_keys`, `EcoDensifyTypeIds`, marked constants, program info v1. Keep `eco.type_table` in the dialect only for hand-written fixtures, or port the fixtures.
10. **Separate compilation** (with the incremental build work): per-unit roots `__eco_type_roots$u`, `linkonce_odr` + COMDAT/weak_odr emission, EcoReachability acceptance, thin-link key→shape check.
11. **JVM `eq$<A>` names** (diff-stable classes). Ports `Flags.java:105`/`PortJson.java:101,249` `(int)` casts to guarded ones regardless.
12. **Optional:** ctor field names as null (`fieldN` synthesized) for size; `graphGeneration` invalidation in the two never-invalidated thread_local caches (R7, K6).

### 2.11 Measurement plan

1. **Locality.**
   - Program: a new `test/eco-system/src/TypeLocalityProbe.elm` that uses Debug.log/toString on records, customs and lists, Dynamic `from`/`to`/witness, an incoming and an outgoing port and flags. Edit: add one new record type used in one new `Debug.toString` call.
   - Compile `--optimize --debug` before and after, for three arms: s4 (`typeDescs` off), 1R, and 1R `--type-descs=table`.
   - Per function, compare the post-lowering LLVM IR (dump the per-function LLVM dialect after EcoToLLVM) and the per-function object bytes with relocations (`-ffunction-sections`; reuse `design_docs/incremental-builds/experiments/x11-compare-objects.py`).
   - Also run `eco run` twice and count JIT unit cache hits (EcoRunCache): expect only the data unit and the edited function's unit to miss under 1R, against every unit with an id at or above the insertion rank under s4.
   - Expected: 1R changes 1 descriptor, the roots array, and the functions actually edited.
2. **Runtime.** On an unloaded machine, no gate timings:
   - Elm micro-benchmarks: 10^6 × `Debug.toString` of a small record; 10^7 × `Dynamic.from`+`Dynamic.to` round trip; Json.Auto decode of 10^5 records. AOT and JIT, interleaved arms, 5 rounds.
   - Start-up: `ECO_STATS` time of `eco_register_type_descs` on the self-compiled compiler (10.5k types) and on a small program.
3. **Compile time.**
   - `/tmp/stable-ids/timing/run.sh` with `ARMS` extended by an arm whose config JSON sets `names.typeDescs` (5 rounds, rotated order).
   - Lowering: the phase2 loop with `eco-boot-native` over each arm's `.mlir`.
   - Report the front-end NAMES census and the `LoweringStats` time of TypeDescOpLowering and of EcoDensifyTypeIds (which disappears).
4. **Binary size.**
   - `stat -c %s` of the self-compile executable for each arm; `size -A` (`.data`, `.data.rel.ro`, `.rodata`, `.rela.dyn` under PIE); `nm | grep -c __eco_type_`; descriptor bytes against today's table bytes.
   - The same on a musl-static and a macOS build when available.

### 2.12 Top risks

1. **Emitter/struct layout drift.** As today, nothing statically ties the LLVM struct to `TypeDesc.hpp`. Mitigation: a version byte, the step 1 tests and the step 7 dump oracle.
2. **ODR under future caching.** Descriptor content depends on whole-program repr facts (F2). Mitigation: `shape_hash`, a registration check and a thin-link check; repr facts in the unit key.
3. **Program-info v2 / embed load-time registration ordering** (R11). Mitigation: idempotent `call_once` registration; embed tests.
4. **The new op versus the "no new dialect ops" preference.** Justified by CSE safety (§2.2.3); the user may prefer the gc-leaf call fallback.
5. **linkonce on Windows/RuntimeDyld and EcoReachability** (deferred; the fallback path exists).
6. **Binary size** (+~1-2 MB on self-compile, estimated); measure before flipping the default.
