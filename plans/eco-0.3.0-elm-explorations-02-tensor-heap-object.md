---
status: done
updated: 2026-12-16
---

# eco 0.3.0 explorations 02: the `Tag_Tensor` heap object

Part of the series indexed in `plans/eco-0.3.0-elm-explorations.md` (outline B1, decision D5).

**Depends on:** nothing in the series. It touches only the runtime (`runtime/src/allocator/`,
`runtime/src/codegen/Passes/EcoToLLVMInternal.h`, `elm-kernel/src/core/Utils.cpp`) and the JVM runtime
(`runtime/jvm/src/eco/runtime/`). It can land before 01.

**Depended on by:** 03 (linear-algebra on Tensor) and 04 (the `Tensor` module) build every value
through the allocation helper and the accessors defined here; 13 (MAX study) hands the inline
element data to MAX.

> **Rulings applied (M5, 2026-12-16).**
> - `header.size` is **the number of 8-byte words after the 16-byte fixed part** (the `rank`
>   dimension words plus the element bytes rounded up to a word), not D5's element count. The
>   reason: an object's footprint must be a function of its header word alone.
>   `getObjectSizeFromHeader` (`runtime/src/allocator/AllocatorCommon.hpp`) reads nothing past the
>   header, and the parallel and region minors size an object from a saved copy of its header word
>   (`NurseryParallel.cpp`, `NurseryRegion.cpp`, the old-gen walks in `OldGenSpace.cpp`). The 6-bit
>   `header.unboxed` cannot hold both dtype (3 bits) and a rank of 0 to 8 (4 bits). The element
>   count is the product of `dims` (1 for rank 0). `initHeaderForTag` writes the final
>   `header.size` from the byte size at allocation, so the header is valid from the first instant,
>   and no kernel writes it.
> - Tags: `Tag_Tensor` = 26, `Tag_Free` = 27, `Tag_Forward` = 28.
> - Large tensors do **not** use ByteBuffer's split large-object path. A large Bytes value is not
>   one object: it is a nursery `Tag_LargeByteHeader` plus a header-less pinned body (HEAP_026,
>   HEAP_081), which would contradict D5's "elements inline". A large tensor is one object placed by
>   the existing one-object rule for large allocations (Design 3). In the production configuration
>   that rule puts every tensor of `large_object_threshold` (8 KiB) or more in the young
>   large-object space (YLOS, HEAP_062). That counts towards the HEAP_079 debt and is freed at the
>   first minor collection that does not reach it. No new allocator mechanism is needed.

## Current state (verified 2026-12-16)

### Tags and the header

- `runtime/src/allocator/Heap.hpp`: `#define TAG_BITS 5`. `enum Tag` runs `Tag_Int` = 0 to
  `Tag_ListBacking` = 24, then `Tag_Hashed` = 25, `Tag_Free` = 26, `Tag_Forward` = 27 (28 of 32
  values). The comment above the enum: "`Tag_Forward` must be last and `Tag_Free` just before it".
- `Header` is one 64-bit word: `tag : TAG_BITS`, `color : 2`, `pin : 1`, `age : 2`,
  `unboxed : 6`, `refcount : 15`, `builder : 1`, then `u32 size` ("Size in the unit the tag
  decides").
- Literal copies of `Tag_Forward`:
  - `runtime/src/codegen/Passes/EcoToLLVMInternal.h`: `value_enc::TagForward = 27`, checked by
    `static_assert(eco::detail::value_enc::TagForward == Elm::Tag_Forward, ...)` in
    `runtime/src/codegen/Passes/EcoToLLVMHeap.cpp`.
  - `runtime/src/allocator/MinorWork.hpp`: `constexpr uint64_t kTagForward = 27;` (the header
    "cannot check" it; `static_assert(mw::kTagForward == static_cast<uint64_t>(Tag_Forward), ...)`
    in `NurseryParallel.cpp` does). **`MinorWork.hpp` is a whole-file TLA+ pin** (`test/tla/manifest.txt`:
    `file ... runtime/src/allocator/MinorWork.hpp - M3,M4,W3,W5`), so this one edit fires the canary.
  - `runtime/src/codegen/EcoBackend.cpp` uses `Elm::Tag_Forward` symbolically (`eco.fwdseen`).
  - `test/allocator/LargeObjectSpaceTest.cpp`, `testLosHeaderlessForwardingHazard`:
    `static_assert(Tag_Forward == 27, "the hazard needs Tag_Forward == 27")`, with payload bytes
    `'['` (0x5B), `0x1B`, `0x3B` chosen so their low 5 bits are 27.
  - `test/allocator/NurserySpaceTest.cpp`, `testPromotedBoxedIntsValidateWalk`: boxed Ints of value
    26 "decode as Tag_Free (enum value 26)".
  - The `design_docs/invariants.csv` text of HEAP_081 says "Tag_Forward = 26" (already stale
    since `Tag_Hashed`).
- Tables indexed by tag: `GCStats.hpp` `NUM_ALLOC_TAGS = static_cast<int>(Tag_Forward) + 1`
  (symbolic, grows by itself); the name table `GCStats.cpp` (`case Tag_Hashed: return "Hashed";`,
  `default: return "<unknown>"`). No other array is sized by a literal tag count
  (`grep` over `runtime/src`, `elm-kernel/src`, `test/`).
- Every validity check compares symbolically (`hd.tag > Tag_Forward`, `tag == Tag_Free`), so
  they follow the renumbering.

### Variable-size pointer-free objects today

- `ByteBuffer` (`Heap.hpp`): `Header header; u8 bytes[];`, `header.size` = byte count.
  `getObjectSizeFromHeader`: `sizeof(ByteBuffer) + hdr->size`, rounded to 8.
- `initHeaderForTag` (`ThreadLocalHeap.hpp`) writes `header.size` = the byte size for every tag
  for which `headerSizeIsBytes(tag)` is true (its default); the allocator's callers then overwrite
  it (`allocByteBuffer` sets `buf->header.size = length`). `initHeaderForTagSlow`
  (`ThreadLocalHeap.cpp`) has explicit cases (`Tag_String`, `Tag_Hashed`, `Tag_Custom`, ...).
  Every allocation path (nursery, `allocateSlow`, `OldGenSpace::allocateYoungLarge`,
  `allocateOldLarge`, `eco_alloc_with_roots`) calls `initHeaderForTag`.
- HEAP_071: every live heap object is at least 16 bytes.

### Large objects

- `LARGE_OBJECT_THRESHOLD = 8 * 1024` (`AllocatorCommon.hpp`; `HeapConfig::large_object_threshold`).
- Large Strings and Bytes are split (HEAP_026, HEAP_081): a 16- or 24-byte header object in the
  nursery and a header-less pinned body in a raw LOS block, freed at the first minor that does not
  reach the header.
- Every other large allocation goes through `ThreadLocalHeap::placeLargeFor` (HEAP_062, HEAP_080):
  - `!tagMayHoldPointers(tag)` → `PointerFree` → `allocateLargePinned` → `OldGenSpace::allocateOldLarge`:
    a pinned old object, index entry kind 2, freed only at the end of a major mark.
  - otherwise `Nursery` (size up to `nursery capacity / large_ptr_nursery_divisor`, capped) or
    `Ylos` (`allocateYoungLarge`: a pinned, young LOS cell, kind 1, freed at the minor end that does
    not reach it, promoted in place otherwise).
  - `ThreadLocalHeap::placeLarge` also caps the nursery size at
    `min(nursery_.regionLargeCap(), old_gen_.largestUniformClassBytes())`. The largest uniform class
    is the last medium class not above `large_object_threshold` (`computeNumSizeClasses`,
    `OldGenSpace.cpp`: 512, 1 Ki, ... 8 Ki). So with the default 8 KiB threshold, only an object of
    exactly 8,192 bytes can go to the nursery, and **every larger pointer-bearing-tag allocation goes
    to the YLOS**. A YLOS object is never copied: it is promoted in place (kind 1 -> 2).
  - Both direct paths call `noteDirectAlloc` (the HEAP_079 debt).
  - The nursery-full fallback in `allocate`/`allocateSlow` also goes to the YLOS for a large object.
    A YLOS or pinned cell is bounded only by the old generation (`allocateTrackedCell`, the huge
    tier above one LOS block, HEAP_080). Failure runs one major collection, then `heapExhausted`.
- `tagMayHoldPointers` (`AllocatorCommon.hpp`): only Int, Float, Char, String and ByteBuffer are
  pointer-free "by their tag. Every other tag counts as pointer-bearing".

### Per-tag sites (grep of `case Tag_ByteBuffer`, `Tag_Hashed`, `case Tag_StringSlice` over
`runtime/src`, `elm-kernel/src`, `eco-kernel/src`, `system-kernel/src`, `experimental-kernel/src`, `test/`)

| Site | What it does today with an unknown tag | Tensor needs |
|---|---|---|
| `AllocatorCommon.hpp` `getObjectSizeFromHeader` | `default: size = sizeof(Header)` | **a case** (size) |
| `AllocatorCommon.hpp` `tagMayHoldPointers` | true (placement as pointer-bearing) | no code change; a comment (Design 3) |
| `ThreadLocalHeap.hpp` `headerSizeIsBytes` | true | **add to the false list** |
| `ThreadLocalHeap.cpp` `initHeaderForTagSlow` | `default: h.size = size` | **a case** (word count) |
| `HeapChildWalk.hpp` `visitHeapChildren` | `default: return false` (declined) | **`return true`, no call** |
| `NurseryChildWalk.hpp` `nurseryTagHasChildren`, `forEachChildSlot` | false / no visit | none |
| `NurseryParallel.cpp` `tagHasChildren`, `scanEntryP` (TLA region `NP.scanEntryP`) | false / default | none |
| `NurserySpace.cpp` serial evacuate scan, the two `ECO_HEAP_VALIDATE` pre-walk switches | `default: break` | none |
| `OldGenSpace.cpp` mark children (`// Tag_ByteBuffer: No pointers to mark`), compaction fix-up | `default: break` | none (comment only, outside any TLA region) |
| `ListKindCheck.hpp` G1 check | `default: return` | none |
| `TypeGraph.cpp` `Custom` slot reader | `isOpaque(s.type)` → `Form::Opaque` | none, if the type is in `opaqueTypes` (Vec2/3/4, Mat4 already are; 04 adds Tensor) |
| `SnapshotSpace.cpp` `retain` / `materialize` | `visitHeapChildren`, `getObjectSize` | none beyond `HeapChildWalk` |
| `SnapshotStore.cpp` | builds port values by type; opaque types are rejected | none |
| `PermanentSpace.cpp` CAF promotion | declines when `visitHeapChildren` returns false | none beyond `HeapChildWalk` |
| `GCStats.cpp` tag names | `"<unknown>"` | **`"Tensor"`** |
| `elm-kernel/src/core/Utils.cpp` `eqHelpGeneral` | `default: return false` (after `if (a == b) return true`) | **an arm** |
| `ValueHash.cpp` `Hasher::boxed` | depth-bounded `kOther; tag` | **a row** (definition v7) |
| `ValueHash.cpp` `eco_hash_value` | walker | none (the row covers it) |
| `RuntimeExports.cpp` `print_value` | `default: <unknown_tag_N>` | **a case** |
| `RuntimeExports.cpp` `print_typed_value`, `EcoTypeKind::Custom` | `<internals>` | **an arm before the constructor checks** |
| `test/allocator/StringFormsCompareTest.cpp` tag-name helper | default | optional |
| `elm-kernel/src/core/Utils.cpp` `cmp` (`compare`, `<`, ...) | `default: return 0` | none: `Vec2`..`Mat4` and `Tensor` are not `comparable`, so the type checker rejects `compare`/`<` on them and well-typed code never reaches `cmp` with a tensor (review 2026-12-16) |
| `runtime/src/codegen/EcoBackend.cpp` `expandValueEqFastPath` | `==` is `a == b` word test, then a call of `Elm_Kernel_Utils_equal` | none. But that declaration may be stamped **gc-leaf** (`valueEqGcLeafEnabled`, `planVeq`, CGEN_072), so the Tensor arm of `eqHelpGeneral` **must not allocate or collect** (it does not: Design 5) |
| `runtime/src/allocator/NurseryRegion.cpp` prefetch switch and `scanEntryR` | `default: break` / `forEachChildSlot` | none |
| `ThreadLocalHeap.cpp`, `NurserySpace.cpp`, `NurseryParallel.cpp`, `NurseryRegion.cpp`, `OldGenSpace.cpp` callers of `visitHeapChildren` (validation walks, CAF and snapshot copies) | see `HeapChildWalk.hpp` | covered by the `HeapChildWalk.hpp` case |
| `compiler/src/Compiler/Monomorphize/PortTypes.elm` | a type in `opaqueTypes` is rejected at compile time | none (the four MJS types are listed; 04 adds `Tensor`) |
| `ValueHash.cpp` `kOther` arm mixes `hdr->tag` | -- | renumbering changes no v6 hash: only tags above 25 move, and no live object has one today |
| JVM `Structural.heapTag` (`otherTag` = 31), `EcoToJvmEquality.cpp` (a type whose constructors are all nullary, such as `type Vec3 = Vec3`, gets no typed method: `K::Plain`, so `Structural.equal`) | -- | none |

`StringOps.cpp`, `StringOps.hpp` and `Heap.hpp` `stringHashSlot` switch only over String forms.
`runtime/src/embed/EcoValue.cpp` tests only `Tag_Int`, `Tag_Float` and `Tag_Char`, by name.
`runtime/src/codegen/Passes/EcoToLLVMInternal.h` copies only tags below 25 besides `TagForward`, and
none of those moves.

### The JVM runtime

- `runtime/jvm/src/eco/runtime/StructuralValue.java`: "Implemented by runtime objects of kernel
  value types that Elm's `==` compares by content"; `Structural.equal` reaches it in its default
  branch (`case StructuralValue sv ->`). `eco.kernel.elm.bytes.ElmBytes` implements it.
- `DebugRender.java`: the untyped printer's `case DebugRender r -> out.append(r.debugRender())`
  (`Printer.java`).
- `Printer.typedCustom`: `ctorCount == 0` → `<internals>`; then builtins; then
  `v instanceof TypedWrapper` (Hashed). A Vec3 is declared `type Vec3 = Vec3` (one constructor), so
  today it would reach the constructor checks.
- `ValueHash.java`: "a port of the walker in runtime/src/allocator/ValueHash.cpp (definition v6)",
  same numbers; markers `K_JSON_OBJECT = 20` is the last; Bytes are hashed in `otherLeaf`,
  unbounded, with `java.util.zip.CRC32C`.
- `TypeTable.java` `typeName(int)` returns the same `"Module.Name"` string as native
  `tg::typeName` (the compiler writes `moduleName ++ "." ++ name`, `TypeTable.elm` `addTypeMeta`).
- `HashOps.java` (typed hash chains) needs nothing: a custom type is hashed by the walker.
- `TypedWrapper.java` is for wrappers that print as their value; a tensor is not one.

### Licenses and pins

- `compiler/src/Compiler/Monomorphize/Solver/kernel-license-files.csv` pins
  `elm-kernel/src/core/Utils.cpp` for 9 kernels (`Elm.Utils.equal`, `notEqual`, `compare`, `lt`,
  `le`, `gt`, `ge`, `append`, `Elm.List.sortBy`) and `runtime/src/allocator/ValueHash.cpp` for
  `Eco.FNV.hash` and `Eco.FNV.hashed`. Heap.hpp, RuntimeExports.cpp and AllocatorCommon.hpp are not
  pinned. `test/scripts/check-kernel-license-manifest.sh` fails until those 11 get re-audit rows.
- `design_docs/theory/runtime/value-hash.md`: definition v6 is current (since 2026-12-07); markers
  run to `kJsonObject = 20`.
- `design_docs/invariants.csv`: the last HEAP row is HEAP_098; HEAP_099 is free.

## Design

### 1. Tag number

`Tag_Tensor` = 26, inserted after `Tag_Hashed`. `Tag_Free` 26 → 27, `Tag_Forward` 27 → 28. 29 of
32 values used; 29, 30 and 31 stay free. Compiled code writes only live tags below 26, which do
not move; it reads `Tag_Forward` through `value_enc::TagForward`, which becomes 28.

### 2. Layout (`ElmTensor`, `Heap.hpp`)

```c
// The element type of an ElmTensor (HEAP_099). The numbers are stored in objects and passed
// to kernels; they never change.
enum TensorDType : u8 { TDT_F64 = 0, TDT_F32 = 1, TDT_I64 = 2, TDT_I32 = 3, TDT_U8 = 4, TDT_Bool = 5 };
constexpr u32 kTensorMaxRank = 8;
// The most elements any backend can hold: the JVM's largest safe array length,
// Integer.MAX_VALUE - 8 (the JDK's ArraysSupport.SOFT_MAX_ARRAY_LENGTH; HotSpot refuses
// Integer.MAX_VALUE itself, "Requested array size exceeds VM limit") (HEAP_099).
constexpr i64 kTensorMaxElements = 2147483639;

struct ALIGN(8) elm_tensor {
    Header header;   // tag Tag_Tensor; size = the 8-byte words after this 16-byte fixed part;
                     // unboxed, refcount, builder 0
    u8  dtype;       // a TensorDType
    u8  rank;        // 0 to kTensorMaxRank
    u16 flags;       // 0 (reserved)
    u32 reserved;    // 0
    i64 dims[];      // rank entries, each >= 0; the elements follow, row-major, at dims + rank
};
typedef struct elm_tensor ElmTensor;
static_assert(sizeof(ElmTensor) == 16, "ElmTensor's fixed part must be 16 bytes");
static_assert(offsetof(ElmTensor, dims) == 16, "dims must follow the fixed part");
```

- Element widths: F64, I64 8 bytes; F32, I32 4; U8, Bool 1 (Bool holds 0 or 1).
- The elements start at byte `16 + 8*rank`, so they are 8-byte aligned. The allocator does **not**
  zero a new object: `zeroNewObject` (`ThreadLocalHeap.hpp`) clears only the header word, unless
  `ECO_PERSITE_ZERO=1` is set in a validate build. So `allocTensorBlank` writes `flags = 0` and
  `reserved = 0` itself, and zeroes the last word of the object before handing it out (as
  `initHeaderForTagSlow` does for `Tag_String`). The padding after the last element is then 0, so a
  tensor's bytes are deterministic (snapshots, `memcmp` in tests). No reader depends on it: `==`
  and the hash read elements only.
- `header.size` = `rank + ceil(count * width / 8)`. The footprint is
  `sizeof(ElmTensor) + 8 * header.size`, a function of the header word alone.
- Accessors, inline in `Heap.hpp` beside the struct:
  `tensorElemWidth(u8 dtype)`, `tensorCount(const ElmTensor*)` (product of dims, 1 for rank 0),
  `tensorData(ElmTensor*)` / `tensorData(const ElmTensor*)` (`reinterpret_cast<u8*>(t->dims + t->rank)`),
  `tensorTailWords(u8 rank, i64 count, u8 dtype)`.
- Rank 0 with one element is 24 bytes; any tensor is at least 16 bytes (HEAP_071 holds; a tensor
  with a zero dimension has no elements and is `16 + 8*rank` bytes, rank >= 1).

**Limits that follow.**
- `header.size` is a `u32` of words: at most about 32 GiB of dims and data per object. The heap
  bound (`HPOINTER_ADDRESS_LIMIT`, 8 TB) and the configured `max_heap_size` are lower in practice.
- The JVM backs elements with one Java array, indexed by `int`. HotSpot cannot allocate an array
  of `Integer.MAX_VALUE` elements; the JDK's own safe limit is `Integer.MAX_VALUE - 8`
  (2,147,483,639). That is `kTensorMaxElements`, the limit every backend enforces, so a program
  fails the same way everywhere. (Corrected in review: the draft said 2^31 - 1.) The JS limit for
  one typed array is engine-dependent and at least this large on 64-bit node (to be confirmed in
  04's tests).
- `allocTensorBlank` aborts with a fatal message above `kTensorMaxElements` or `kTensorMaxRank`, or
  on a negative dimension or an overflowing product. Kernels (03, 04) check first and fail in Elm
  terms (`Nothing` or a crash naming the shape, as 04 decides); the abort is a backstop.

### 3. Allocation and placement

- One helper, in `runtime/src/allocator/HeapHelpers.hpp`, namespace `Elm::alloc`:

  ```cpp
  // A new tensor whose elements are not written yet (HEAP_099). A GC point: the caller roots every
  // HPointer it holds across it. `data` points into the object and is valid until the next
  // allocation on this thread; the caller writes every element before anything else allocates or
  // re-resolves `hp` afterwards.
  struct BlankTensor { HPointer hp; ElmTensor* obj; u8* data; };
  BlankTensor allocTensorBlank(u8 dtype, u32 rank, const i64* dims);
  // Returns the ElmTensor `v` refers to; `v` must be a tensor (asserted).
  const ElmTensor* tensorOf(HPointer v);
  ```

  It computes the byte size, calls `eco_alloc_with_roots(Tag_Tensor, bytes, nullptr, 0, 0)`, writes
  `dtype`, `rank`, `dims`, and returns. `header.size` is already right (Design 4). Callers with
  operands use `eco_alloc_with_roots` through a rooted variant or re-resolve from `RootedSlots`
  (`runtime/src/allocator/RootedSlots.hpp`), as every kernel does.
- **Placement of a large tensor: young, not pinned old.** `Tag_Tensor` is *not* added to the
  pointer-free list of `tagMayHoldPointers`, so `placeLargeFor` puts a tensor at or above the
  threshold in the nursery when it fits the nursery cap, and otherwise in the YLOS. With the
  production configuration the cap is the largest old-generation size class, 8 KiB, which equals the
  threshold, so in practice **every tensor of 8 KiB or more (about 1,000 F64 elements) is a YLOS
  object**. Smaller tensors are ordinary nursery objects. Reasons:
  - It is one object with inline elements (D5), so the split path of Bytes does not apply.
  - A YLOS cell is freed at the first minor that does not reach it, as a dead split Bytes body is;
    the pinned path (`allocateLargePinned`, index kind 2) would keep every dead large temporary until
    the next major mark. Tensor code makes many large temporaries.
  - YLOS cells are pinned and never copied: not at a minor, not at promotion (in place, kind 1 -> 2),
    and not by compaction. So a multi-megabyte tensor costs no copy, and its address is stable while
    it is live. (13 must still not let MAX write into it: Elm values are immutable.) A small nursery
    tensor *does* move at every minor collection until it is promoted.
  - A large tensor never exceeds a nursery or region: it never enters one. Its only bound is the old
    generation's cap (`max_heap_size`). Past that, `allocateYoungLarge` runs one major collection and
    then aborts with "eco: out of memory" (`heapExhausted`), as any large allocation does.
  - Both paths already count towards the HEAP_079 debt (`noteDirectAlloc` in `allocateYoungLarge`).
  - The YLOS scans its objects in place through the per-tag child walks, which find no children in
    a tensor. No allocator code changes; only `tagMayHoldPointers`' comment gains one sentence:
    "`Tag_Tensor` is pointer-free but counts as pointer-bearing here on purpose: a large tensor is
    placed young, so that a dead one is freed at the next minor (HEAP_099)."
- **Immutability.** The creating kernel writes every element before the value is published and
  nobody writes it again. No barrier, no `builder` bit (nothing in it can point at a young object).
  A collection *between* allocation and the last element write is harmless: collectors copy a
  tensor by size and never read its payload. A kernel that calls back into Elm while filling a
  tensor (04's `map`) re-reads the data pointer after every call.

### 4. Header initialisation

- `headerSizeIsBytes`: `Tag_Tensor` joins the `false` list.
- `initHeaderForTagSlow`: `case Tag_Tensor: h.size = static_cast<u32>((size - sizeof(ElmTensor)) / 8); break;`
  (`size` is already a multiple of 8). Every allocation path calls `initHeaderForTag`, so a tensor's
  header is final from allocation on.
- `getObjectSizeFromHeader`: `case Tag_Tensor: size = sizeof(ElmTensor) + size_t(hdr->size) * 8; break;`

### 5. Equality (`Utils.cpp` `eqHelpGeneral`)

```cpp
case Tag_Tensor: {
    // HEAP_099: equal when dtype, rank and dims agree and every element is ==, so NaN != NaN and
    // -0 == 0, as JS compares two Float64Arrays element by element. Identical objects were equal above.
    const ElmTensor* ta = static_cast<const ElmTensor*>(a);
    const ElmTensor* tb = static_cast<const ElmTensor*>(b);
    if (ta->dtype != tb->dtype || ta->rank != tb->rank) return false;
    if (std::memcmp(ta->dims, tb->dims, 8u * ta->rank) != 0) return false;
    return tensorElementsEqual(ta, tb);   // per dtype: F64/F32 by ==, integers and Bool by value
}
```

- `tensorElementsEqual` lives beside the arm (an anonymous-namespace helper in `Utils.cpp`). F32
  compares `float` values with `==`. No depth deferral is needed: elements are scalars.
- The arm allocates nothing and cannot collect: `Elm_Kernel_Utils_equal` may be declared gc-leaf in
  compiled code (`EcoBackend.cpp` `expandValueEqFastPath`, CGEN_072).
- Compiled `==` already answers `True` for two identical words before calling the kernel, so a NaN
  tensor equals itself, as JS's `x === y` does. A pass that merged two equal-looking allocations
  into one object would change `==`. That would happen through a `cseSafe` `Facts.elm` row on an
  allocating Tensor or MJS kernel, so no such row may be added (03, 04).
- Different dtypes are unequal even if the values agree (D7).

### 6. Hash: definition v7 (`ValueHash.cpp`, `value-hash.md`)

v7 is v6 with one row and one marker:

- **Tensor** (`Tag_Tensor`): `mix(kTensor); mix(dtype); mix(rank)`, then `mix64(dim)` for each
  dimension, then `mix(CRC32C register of the element bytes from 0xFFFFFFFF)`, where each F64 and
  F32 element equal to -0 is fed as +0. Mixed whatever the bounds, as Bytes are (v5). Sound: equal
  tensors have equal dtype, dims and, after the -0 rule, equal bytes; NaN elements make tensors
  unequal, so their hashes need not agree.
- `kTensor = 21`, appended after `kJsonObject = 20`.
- Every value with no tensor in it keeps its v6 number.
- Placement in the walker: in `Hasher::boxed`, next to the `alloc::isByteBuffer(o)` test, before the
  depth and item bounds.
- The JVM port computes the same number (Design 8). JS keeps its own function (`FNV.js` hashes a
  plain object by its keys, which is consistent with JS `==` on both MJS's `Float64Array` and 04's JS
  tensor object; nothing to change there).

### 7. Printing (`RuntimeExports.cpp`)

Two textual forms, chosen by the static type. The JS reference is fixed by the other plans:

- **MJS form**, for a value whose type is `Math.Vector2.Vec2`, `Math.Vector3.Vec3`,
  `Math.Vector4.Vec4` or `Math.Matrix4.Mat4`: what stock Elm prints for a `Float64Array`
  (`_Debug_toAnsiString`'s plain-object branch: `for (var key in value)`), i.e.
  `{ 0 = 1, 1 = 2, 2 = 3 }`, elements in storage order (column-major for a Mat4), each printed as a
  JS number (`print_float`, which is `Number::toString`). Verified by 03 against node.
- **Tensor form**, for every other type (04's `Tensor.Tensor`) and in the untyped printer:
  defined by 04 (proposal: `<tensor F64 [2,2] [1,2,3,4]>`), which also adds the JS override that
  makes node print the same.

Code:
- A static `print_tensor(const ElmTensor*, bool mjsForm)` next to `print_array`.
- `print_value`: `case Tag_Tensor: print_tensor(..., false); break;`.
- `print_typed_value`, `EcoTypeKind::Custom`, as the first test (before `ctor_count == 0`): if the
  word is a heap pointer whose tag is `Tag_Tensor`, call `print_tensor(t, isMjsTypeName(tg::typeName(type_id)))`
  and stop. `isMjsTypeName` compares against the four names above. Matching by type name needs no
  compiler change; a user type of the same qualified name can never hold a `Tag_Tensor` object,
  which only the MJS and Tensor kernels create.

### 8. The JVM runtime class

`runtime/jvm/src/eco/runtime/ElmTensor.java` (not `Tensor.java`: the binding rule of
`JvmSymbols.cpp` forces 04's kernel class to be `eco.kernel.experimental.Tensor`, and one simple
name for two classes invites import mistakes):

```java
public final class ElmTensor implements StructuralValue, DebugRender {
    public static final int F64 = 0, F32 = 1, I64 = 2, I32 = 3, U8 = 4, BOOL = 5;   // = TensorDType
    public static final int MAX_RANK = 8;
    public static final long MAX_ELEMENTS = Integer.MAX_VALUE - 8;   // = kTensorMaxElements
    public final int dtype;
    public final long[] dims;     // never written after construction
    public final Object data;     // double[] F64, float[] F32, long[] I64, int[] I32, byte[] U8 and BOOL
    // factories ofF64(long[] dims, double[] data) ... check the element count against dims
    public int count();
    public boolean structEquals(Object other);   // Design 5
    public String debugRender();                 // the Tensor form (Design 7)
    public String render(boolean mjsForm);
    public long hashV7(...);                     // or a static helper in ValueHash: Design 6
}
```

- `Structural`: nothing to add; the `StructuralValue` branch covers `==` and `/=` at any depth.
- `ValueHash.java`: in `otherLeaf`, beside `ElmBytes`, an `ElmTensor` arm computing the v7 row
  (unbounded, `K_TENSOR = 21`); also bump the class comment to definition v7.
- `Printer.java`: untyped through `DebugRender`; typed: in `typedCustom`, before the
  `ctorCount == 0` test, `if (v instanceof ElmTensor t) { out.append(t.render(isMjs(tt.typeName(typeId)))); return; }`.
- `TypedWrapper`, `HashOps`: unchanged.
- The data arrays are never exposed for writing: kernels build a fresh array, then the tensor.

## Steps

1. **`Heap.hpp`.**
   - Insert `Tag_Tensor` after `Tag_Hashed` with the comment `// An ElmTensor (HEAP_099). The runtime
     creates it; compiled code does not. Added 2026-12-xx before Tag_Free, which moved from 26 to 27,
     and Tag_Forward from 27 to 28. Tags 29-31 are free (TAG_BITS 5).`
   - Add `TensorDType`, `kTensorMaxRank`, `kTensorMaxElements`, `elm_tensor` / `ElmTensor`, the
     `static_assert`s and the accessors of Design 2, after `ElmHashed`.
   - Optionally add `ElmTensor tensor;` to the `HeapValue` union, beside `ByteBuffer bytebuffer;`
     (`ElmHashed` is not in it either, so this is cosmetic).
2. **`EcoToLLVMInternal.h`**: `constexpr int64_t TagForward = 28;`.
3. **`MinorWork.hpp`**: `constexpr uint64_t kTagForward = 28;`. Do not touch anything else in this
   file (whole-file TLA+ pin).
4. **`AllocatorCommon.hpp`**: the `getObjectSizeFromHeader` case; the `tagMayHoldPointers`
   comment sentence (Design 3), no code change there.
5. **`ThreadLocalHeap.hpp` / `ThreadLocalHeap.cpp`**: `headerSizeIsBytes` and
   `initHeaderForTagSlow` (Design 4).
6. **`HeapChildWalk.hpp`**: `case Tag_Tensor:` in the pointer-free leaves group (`return true`).
7. **`GCStats.cpp`**: `case Tag_Tensor: return "Tensor";`.
8. **Comments only** (no behaviour): add `Tag_Tensor` to the "No pointers" comment lists in
   `NurserySpace.cpp` (serial scan) and `OldGenSpace.cpp` (mark children and compaction fix-up).
   Both are outside TLA regions; region pins strip comments anyway.
9. **`HeapHelpers.hpp`**: `BlankTensor`, `allocTensorBlank`, `tensorOf` (Design 3), with the
   limit checks and a fatal message `"[eco] FATAL: tensor of <n> elements exceeds the limit (HEAP_099)"`
   through the existing fatal helper style (`ecoFatalWideObject` is the model).
10. **`elm-kernel/src/core/Utils.cpp`**: the `eqHelpGeneral` arm and `tensorElementsEqual` (Design 5).
11. **`ValueHash.cpp`**: `kTensor = 21`; the row in `Hasher::boxed` (Design 6). A static
    `tensorHashBytes` that feeds CRC32C word by word, replacing a -0 element by +0 for F64 and F32.
12. **`RuntimeExports.cpp`**: `print_tensor`, the `print_value` case, the typed arm (Design 7).
13. **Tests that hard-code tag numbers.**
    - `test/allocator/LargeObjectSpaceTest.cpp`: `static_assert(Tag_Forward == 28, ...)`; change the
      hazard bytes to ones whose low 5 bits are 28: `zs[0] = u'\\'` (0x5C), `zb[0] = 0x1C`,
      `zb[1] = 0x3C`, and fix the comment ("0x5C and 0x1C: low 5 bits 28").
    - `test/allocator/NurserySpaceTest.cpp`: build the adversarial values from
      `static_cast<i64>(Tag_Free)` instead of the literal 26, and fix the comment.
    - `test/allocator/StringFormsCompareTest.cpp`: add `"Tag_Tensor"` to its name helper (optional).
14. **Unit test** `test/allocator/TensorObjectTest.cpp` + `.hpp`, suite `TensorObject`
    (register in `test/CMakeLists.txt` beside `allocator/HashedValueTest.cpp`, and in
    `test/main.cpp`: include, `Testing::TestSuite tensorObjectTests("TensorObject");`,
    `registerTensorObjectTests(...)`, `suite.add(...)`). Cases in "Tests" below.
15. **`design_docs/invariants.csv`**: new row
    `HEAP_099;Runtime_Heap;TensorObject;tested;<text>;runtime/src/allocator/Heap.hpp|runtime/src/allocator/AllocatorCommon.hpp|runtime/src/allocator/ThreadLocalHeap.cpp|runtime/src/allocator/HeapHelpers.hpp|elm-kernel/src/core/Utils.cpp|runtime/src/allocator/ValueHash.cpp`.
    Text (no `;`): "A TENSOR IS ONE POINTER-FREE OBJECT WITH INLINE ELEMENTS (plans/eco-0.3.0-elm-explorations-02-tensor-heap-object.md). Tag_Tensor = 26 (Tag_Free 27, Tag_Forward 28, value_enc::TagForward and minorwork::kTagForward follow). An ElmTensor is the header, u8 dtype (TensorDType F64 0 F32 1 I64 2 I32 3 U8 4 Bool 5), u8 rank (0 to 8), u16 flags 0, u32 reserved 0, i64 dims[rank] (each >= 0), then the elements row-major at offset 16 + 8 x rank. header.size is the number of 8-byte words after the 16-byte fixed part, written by initHeaderForTag, so the footprint is a function of the header word. No field is traced. Created only by runtime kernels (alloc::allocTensorBlank), fully written before publication and never written again. At most 2147483639 elements (kTensorMaxElements = Integer.MAX_VALUE - 8, the JVM's safe array length). A large tensor is placed young (nursery or YLOS, HEAP_062; with the default 8 KiB threshold every tensor of 8 KiB or more is a YLOS object, never copied), not pinned old: tagMayHoldPointers counts it as pointer-bearing on purpose. allocTensorBlank writes flags, reserved and the last word (zeroNewObject clears only the header). == compares dtype, rank, dims and elements with == (NaN unequal, -0 equal 0); the value hash is definition v7 (value-hash.md); Debug.toString prints the MJS form for the four linear-algebra types and the Tensor form otherwise."
    Also correct HEAP_081's "Tag_Forward = 26" to "Tag_Forward = 28".
16. **`design_docs/theory/runtime/value-hash.md`**: rename "Definition v6 (current since
    2026-12-07)" to "(2026-12-07, until v7)" and add "Definition v7 (current since 2026-12-xx)"
    with the row of Design 6.
17. **Kernel licenses** (`plans/kernel-parametricity-license.md` §2.1;
    `test/scripts/check-kernel-license-manifest.sh`): re-audit rows in
    `compiler/src/Compiler/Monomorphize/Solver/kernel-license-audit.csv` for the 9 kernels pinned to
    `Utils.cpp` ("Tag_Tensor arm added to eqHelpGeneral: compares two tensors by dtype, shape and
    elements; reads scalars only; no application, retention, fabrication or type change; B1-B3
    unchanged") and the 2 pinned to `ValueHash.cpp` ("Tensor row of definition v7: reads dtype, dims and
    element bytes; same verdicts"), then `check-kernel-license-manifest.sh /work --update`.
18. **JVM.**
    - `runtime/jvm/src/eco/runtime/ElmTensor.java` (Design 8).
    - `ValueHash.java`: `K_TENSOR = 21`, the `otherLeaf` arm, comment "definition v7".
    - `Printer.java`: the typed arm in `typedCustom`.
    - Self-test `test/jvm/selftest/eco/runtime/ElmTensorTest.java` (run by `jvm-selftest`).
19. **TLA+ canary** (CLAUDE.md; `test/tla/README.md`, "The canary"). Read that section first.
    1. Run `test/scripts/check-tla-manifest.sh .` and save its report under `/tmp/`.
    2. Expected: the `file` pin of `runtime/src/allocator/MinorWork.hpp` (models M3, M4, W3, W5),
       and nothing else, because no edit above is inside a `TLA-REGION` or adds a concurrency line.
       If any other pin fires, investigate that model before going on.
    3. For each pin that fired, read the change against the named models' MAPPING.md. For
       `MinorWork.hpp` the change is the value of `kTagForward` (27 → 28): no atomic step, lock,
       shared location or memory order changes; the models treat the forward tag symbolically.
    4. Add a dated AUDIT.md entry to **each** named model: `test/tla/M3-minor-forwarding/AUDIT.md`,
       `test/tla/M4-promotion-bitmap/AUDIT.md`, and `test/genmc/AUDIT.md` for W3 and W5. Model it on
       the 2026-11-25 `Tag_Hashed` entries already there ("MinorWork.hpp's kTagForward copy of
       Tag_Forward follows (27 -> 28; the static_assert in NurseryParallel.cpp checks it)"),
       with the verdict "no model change needed" and the new hash prefix (12 hex digits).
    5. Only then run `test/scripts/check-tla-manifest.sh . --update`. It refuses while an AUDIT.md
       lacks the new prefix. Never repair a hash any other way.

## Tests

**Native unit tests, suite `TensorObject`** (`test/allocator/TensorObjectTest.cpp`), each under the
production heap configuration (`initAllocator`; HEAP_082):
- **Layout.** `sizeof(ElmTensor) == 16`; for every dtype and ranks 0, 1, 2, 8: the size from
  `getObjectSizeFromHeader` of a *copy* of the header equals `16 + 8*rank + round8(count*width)`,
  and equals `getObjectSize` of the object.
- **Survival.** For every dtype, a small tensor (nursery) and one above the large-object threshold
  (e.g. 2,000 F64 elements; check it lands in the YLOS through `noteLargeAlloc` statistics or a
  bounding-box check), filled with a byte pattern: root it, run `minorGC`, `majorGC`, three rounds;
  dims and data are unchanged; the YLOS one keeps its address.
- **Reclamation.** Allocate and drop 100 large tensors in a loop; the LOS live bytes after the next
  minor are back to the baseline (dead YLOS cells freed at minor end).
- **Promotion.** A small tensor that survives `promotion_age` minors is promoted and still reads the
  same.
- **Snapshot and permanent space.** `snapshot::retain` then `materialize` gives an equal tensor; a
  tensor CAF is accepted by `PermanentSpace` promotion (`values_declined` unchanged).
- **Equality** through `Elm_Kernel_Utils_equal` on: equal tensors built separately; different
  dtype, same values; different dims, same count; a NaN element (unequal unless the same object);
  -0 against 0 (equal); a tensor inside a tuple and a list.
- **Hash.** `eco_hash_value` is stable across a minor and a major GC; equal tensors (incl. -0/0)
  hash equal; the number for a fixed small tensor is pinned in the test (computed once by hand from
  the definition, so a change of v7 is caught).
- **Printing.** `print_value` of a small F64, I32 and Bool tensor gives the Tensor form;
  the MJS form is covered by 03's E2E tests through the typed printer.
- **Limits.** `allocTensorBlank` with a negative dimension, rank 9, or more than `kTensorMaxElements` (2,147,483,639) elements
  aborts with the HEAP_099 message (a death test, as the existing fatal tests do).
- **Validate build.** Run the suite once under `build-validate` at the end of the series
  (`ECO_HEAP_VALIDATE` exercises the pre-walks, which must step over tensors by size).

**JVM self-test** `test/jvm/selftest/eco/runtime/ElmTensorTest.java`: `structEquals` cases as above;
`ValueHash` of the pinned tensor equals the native pinned number; `debugRender` and both `render`
forms.

**E2E.** None in this plan: no Elm program can build a tensor until 03 or 04. 03's and 04's suites
cover the runtime paths end to end on native, JVM and JS.

## Gates

Targeted only; the full gate, `build-validate` and bootstrap run once at the end of the series on
the user's go. Run each test command once, output to a file:

```bash
cmake --build build --target test 2>&1 | tee /tmp/b02-build.txt
./build/test/test --filter TensorObject 2>&1 | tee /tmp/b02-tensor.txt
./build/test/test --filter LargeObjectSpace 2>&1 | tee /tmp/b02-los.txt
./build/test/test --filter NurserySpace 2>&1 | tee /tmp/b02-nursery.txt
./build/test/test --filter HashedValue 2>&1 | tee /tmp/b02-hashed.txt
test/scripts/check-tla-manifest.sh . 2>&1 | tee /tmp/b02-canary.txt
test/scripts/check-kernel-license-manifest.sh /work 2>&1 | tee /tmp/b02-license.txt
cmake --build build --target jvm-selftest 2>&1 | tee /tmp/b02-jvm.txt
```

Then one E2E filter that exercises the moved `Tag_Forward` in compiled code (every program does;
`TEST_FILTER=elm-core cmake --build build --target full 2>&1 | tee /tmp/b02-e2e.txt`). Compiled
objects embed `TagForward`: after this change wipe the E2E caches as the memory note on stale E2E
caches says (`build/test/*/eco-stuff`), so no object compiled with 27 is linked.

## Corrections to the outline

1. D5's `header.size` = element count is impossible (ruling M5); `header.size` counts the 8-byte
   words after the fixed part.
2. "Large tensors take the large-object path that ByteBuffer takes": that path is a split into two
   objects; a tensor takes the one-object young placement instead (ruling M5, Design 3).
3. B1.3: "Size and copy go in AllocatorCommon.hpp, ThreadLocalHeap.cpp, NurserySpace.cpp,
   NurseryParallel.cpp and OldGenSpace.cpp". Copying is by size everywhere; only
   `AllocatorCommon.hpp` (size) and `ThreadLocalHeap.hpp/.cpp` (header) need code. The nursery and
   old-generation switches already treat an unlisted tag as childless. The one child walk that must
   learn the tag is `HeapChildWalk.hpp`, which the outline does not name: without it, CAF promotion
   (`PermanentSpace.cpp`) and snapshot `retain` decline or mis-walk a tensor.
4. B1.2 / §1.2: compiled code knows `Tag_Forward` through `value_enc::TagForward`, and the runtime
   has a second literal copy, `minorwork::kTagForward` in `MinorWork.hpp`, which is a whole-file TLA+
   pin. Two test files hard-code 27 and 26.
5. B1.7: `TypeGraph.cpp` needs no change: Vec2/3/4 and Mat4 are already in `opaqueTypes`, and the
   slot reader returns `Form::Opaque` for an opaque type. 04 must add `Tensor` to `opaqueTypes`.
6. B1.8: `SnapshotStore.cpp` builds values by type and never sees a tensor (ports reject opaque
   types); `SnapshotSpace.cpp` copies one generically once `HeapChildWalk.hpp` knows the tag.
7. B1.12: the JVM class is `eco.runtime.ElmTensor`, not `Tensor.java`, to keep the simple name
   `Tensor` for 04's kernel class `eco.kernel.experimental.Tensor` (fixed by the binding rule).
8. B1.6 `Debug.toString`: one printer arm is not enough; there are two textual forms (MJS's
   `Float64Array` form and the Tensor form), chosen by the static type name in the typed printer.
9. B1 adds kernel-license re-audits for the 11 kernels pinned to `Utils.cpp` and `ValueHash.cpp`,
   which the outline does not mention (the `Tag_Hashed` precedent did them, H4.3).

## Cross-plan contracts (owned here)

- Tag: `Tag_Tensor` = 26; `Tag_Free` = 27; `Tag_Forward` = 28.
- C++ (namespace `Elm`, `runtime/src/allocator/Heap.hpp`): `ElmTensor`, `TensorDType` (`TDT_F64 0`,
  `TDT_F32 1`, `TDT_I64 2`, `TDT_I32 3`, `TDT_U8 4`, `TDT_Bool 5`), `kTensorMaxRank` = 8,
  `kTensorMaxElements` = 2,147,483,639 (`Integer.MAX_VALUE - 8`), `tensorElemWidth`, `tensorCount`, `tensorData`, `tensorTailWords`.
- C++ (namespace `Elm::alloc`, `HeapHelpers.hpp`): `BlankTensor`, `allocTensorBlank`, `tensorOf`.
- Java: `eco.runtime.ElmTensor` with dtype constants equal to `TensorDType`.
- Hash: definition v7, marker `kTensor = 21`.
- Printer: the MJS form for `Math.Vector2.Vec2`, `Math.Vector3.Vec3`, `Math.Vector4.Vec4`,
  `Math.Matrix4.Mat4`; the Tensor form (text owned by 04) otherwise.

## Unverified / risks

- **The YLOS path for a pointer-free object** has not been exercised by any tag so far (all YLOS
  objects today hold pointers). The code reads tags only through the child walks, which find nothing,
  so it should work; the `TensorObject` reclamation and survival cases are the check, plus
  `build-validate` (V1/V2 YLOS checks) at series end. The region nursery's tenure job snapshots YLOS
  objects (HEAP_069 amendment of HEAP_062); a tensor adds no Hand targets.
- **Nursery copying of tensors**: tensors below the 8 KiB threshold are copied at every minor
  collection they survive, as any small object is. Tensors at or above it are YLOS objects in the
  default configuration (the nursery cap is the largest size class, 8 KiB) and are never copied.
  A non-default `large_object_threshold` or `large_ptr_nursery_max_size` can change that; the
  `TensorObject` placement case pins the default.
- **CRC32C of the element bytes**: the native ByteBuffer row and `java.util.zip.CRC32C` were not
  compared here for the exact register convention (initial value, final xor). Design 6 must name
  the native helper it reuses, and the JVM test pins the same number.
- **The pinned hash number** in the unit test must be computed by hand once; if JVM and native
  disagree, the definition text is ambiguous and must be fixed, not the test.
- **Element count limit**: JS's typed-array maximum on the node version eco uses is not checked here
  (04's tests check a large allocation on node).
- **Stale compiled objects** with `TagForward` = 27 (E2E caches, an installed bundle's prebuilt
  runtime) would misread forward words. CMake rebuilds the runtime; the E2E caches must be wiped.

## Review (2026-12-16)

Adversarial review against the code and the master rulings. Changes:

- The two "PROBLEM FOR THE MASTER" notes are replaced by the M5 ruling: `header.size` in words,
  tags 26/27/28, and no split path for large tensors.
- **Zeroing.** The draft said padding is 0 because "the allocator zeroes new objects
  (`zeroNewObject`)". That is false: `zeroNewObject` (`ThreadLocalHeap.hpp`) clears only the
  header word unless `ECO_PERSITE_ZERO=1` (a validate build). `allocTensorBlank` now writes
  `flags`, `reserved` and the last word itself (Design 2, the HEAP_099 text).
- **Placement.** `placeLarge` caps the nursery size at `largestUniformClassBytes()`, which is 8 KiB
  with the default threshold (`computeNumSizeClasses`). So every tensor of 8 KiB or more goes to
  the YLOS and is never copied. The risk "nursery copying of tensors near the cap" was rewritten,
  and the out-of-memory path is now stated (Design 3).
- **Element limit.** HotSpot cannot allocate an array of `Integer.MAX_VALUE` elements, so
  `kTensorMaxElements` and `ElmTensor.MAX_ELEMENTS` are now `Integer.MAX_VALUE - 8` (2,147,483,639).
  This changes the cross-plan contract: 03 and 04 must use the constant, not 2^31 - 1.
- **Site table.** Rows were added for:
  - `Utils.cpp` `cmp` (unreachable: the types are not `comparable`);
  - `EcoBackend.cpp` `expandValueEqFastPath` (`Elm_Kernel_Utils_equal` may be gc-leaf, so the
    Tensor arm must not allocate);
  - `NurseryRegion.cpp`;
  - the callers of `visitHeapChildren`;
  - `PortTypes.elm`;
  - the `kOther` hash arm (no v6 change);
  - JVM `Structural.heapTag` and `EcoToJvmEquality.cpp` (nothing to do).
- Fixed the description of the `print_value` default (`<unknown_tag_N>`).
- **Design 5** now notes that identical words compare equal before the kernel is called, so no
  allocating Tensor or MJS kernel may get a `cseSafe` fact.
- **Design 3** now says a collection can happen while a tensor is being filled.

Verified and left as written:
- the tag literals (`EcoToLLVMInternal.h` `TagForward`, `MinorWork.hpp` `kTagForward` and its
  `static_assert` in `NurseryParallel.cpp`, and the two allocator tests; the new hazard bytes
  0x5C, 0x1C and 0x3C have low 5 bits 28);
- `GCStats.hpp` `NUM_ALLOC_TAGS` is symbolic;
- HEAP_099 is free, and HEAP_081's stale text;
- the TLA pins: only the `MinorWork.hpp` file pin should fire; the comment edits in
  `NurserySpace.cpp` and `OldGenSpace.cpp` are outside regions, and census pins match concurrency
  lines only;
- the three AUDIT.md paths and the 2026-11-25 `Tag_Hashed` precedent entries;
- the JVM interfaces (`StructuralValue`, `DebugRender`, `Printer.typedCustom`, `TypeTable.typeName`);
- the 11 license-pinned kernels.

Unverified:
- the YLOS path for a pointer-free tag (the unit tests are the check);
- the JS typed-array maximum on node;
- the exact CRC32C convention shared by native and JVM;
- whether a validate build's `ECO_PERSITE_ZERO` interacts with the explicit zeroing (it should
  only zero twice).

## Implementation notes (2026-12-16)

**Built.**
- `runtime/src/allocator/Heap.hpp`: `Tag_Tensor` = 26 (`Tag_Free` 27, `Tag_Forward` 28); `TensorDType`,
  `kTensorMaxRank`, `kTensorMaxElements`, `elm_tensor`/`ElmTensor` with the two `static_assert`s, the accessors
  `tensorElemWidth`, `tensorCount`, `tensorData` (both constnesses), `tensorTailWords`; `ElmTensor tensor;` in
  `HeapValue`.
- `EcoToLLVMInternal.h` `TagForward = 28`; `MinorWork.hpp` `kTagForward = 28` (nothing else in the file).
- `AllocatorCommon.hpp` size case and the `tagMayHoldPointers` comment; `ThreadLocalHeap.hpp`
  `headerSizeIsBytes`; `ThreadLocalHeap.cpp` `initHeaderForTagSlow` case; `HeapChildWalk.hpp` leaf case;
  `GCStats.cpp` name; comment-only lines in `NurserySpace.cpp` and `OldGenSpace.cpp` (mark children,
  compaction fix-up), all outside TLA regions.
- `HeapHelpers.hpp` (`Elm::alloc`): `BlankTensor`, `allocTensorBlank`, `tensorOf`, plus `isTensor`,
  `tensorTooLarge` and `tensorShapeInvalid` (fatal helpers). A zero dimension makes the count 0 before
  the product is formed, so `[2^40, 2^40, 0]` is a valid empty tensor; dims are copied from `dims` after the
  allocation (so `dims` must not point into the heap).
- `Utils.cpp`: `Tag_Tensor` arm in `eqHelpGeneral` and the anonymous-namespace `tensorElementsEqual`.
- `ValueHash.cpp`: `kTensor = 21`, the v7 row beside the Bytes row, `tensorHashBytes`/`tensorCrcBytes`.
- `RuntimeExports.cpp`: `print_tensor`, `isMjsTypeName`, the `print_value` case and the typed arm (before
  `ctor_count == 0`).
- Tests: `test/allocator/TensorObjectTest.{hpp,cpp}` (suite `TensorObject`, 9 cases, registered in
  `test/CMakeLists.txt` and `test/main.cpp`); `LargeObjectSpaceTest.cpp` hazard bytes 0x5C/0x1C/0x3C;
  `NurserySpaceTest.cpp` adversarial values from `Tag_Free`.
- `design_docs/invariants.csv` HEAP_099 (new) and HEAP_081 (`Tag_Forward = 28`);
  `design_docs/theory/runtime/value-hash.md` definition v7.
- Kernel licenses: 11 re-audit rows (9 Utils.cpp, 2 ValueHash.cpp), manifest updated.
- JVM: `runtime/jvm/src/eco/runtime/ElmTensor.java` (factories `ofF64` .. `ofBool`, `checkedCount`,
  `count`, `rank`, `elemWidth`, `structEquals`, `debugRender`, `render(boolean)`, `isMjsTypeName`,
  package-private `hashBytes`); `ValueHash.java` `K_TENSOR = 21`, `tensorRaw`, the `otherLeaf` arm,
  definition v7 comment; `Printer.typedCustom` arm; self-test `test/jvm/selftest/eco/runtime/ElmTensorTest.java`.
- TLA+ canary: only the `MinorWork.hpp` file pin fired (M3, M4, W3, W5), new prefix `cd60afcb35ed`; dated
  AUDIT.md entries in `test/tla/M3-minor-forwarding`, `test/tla/M4-promotion-bitmap` and `test/genmc`
  (verdict: no model change needed), then `--update` (244 pins).

**Deviations.**
1. **CRC32C convention (the open risk).** The native `crc32c::update8` is not a plain byte CRC: it widens
   each byte to the UTF-16 pair `(b, 0)` (Crc32c.hpp, for UTF-8 Strings). The v7 row feeds each element
   byte once, as the definition text says, through `crc32c::update16` over little-endian byte pairs plus a
   bit-by-bit step for an odd last byte. The JVM (`java.util.zip.CRC32C`, inverted) gives the same register;
   both backends match the three numbers pinned from an independent script (884222966, 3654286446, 3357911656).
   **Found on the way, not changed:** the v5 *Bytes* row has the same mismatch: native widens (update8),
   the JVM (`ValueHash.bytesRaw`) does not, so Bytes hash differently on native and JVM. Recorded in
   value-hash.md under v7; within one backend the guarantee holds.
2. **Unit-test filter.** `--filter` matches leaf test names, not suite names. The `TensorObject` case names
   start with `TensorObject:` so the plan's filter works. The plan's other filters (`LargeObjectSpace`,
   `NurserySpace`, `HashedValue`) match nothing. I ran `LOS`, `ursery`, `Promoted boxed Ints`, `HEAP_089`,
   `Hash v5`, `threaded-gc-04b` and `CR-011` instead.
3. **The Tensor-form text** is the plan's proposal `<tensor F64 [2,2] [1.5,0,3,-4.25]>`; Bool elements print
   `True`/`False`, U8 unsigned, an empty MJS form `{}`. 04 owns the text and may change it (native
   `print_tensor` and `ElmTensor.render` together).
4. The fatal messages: `[eco] FATAL: tensor of <n> elements exceeds the limit (HEAP_099)` (an overflowing
   product reports 2147483640), and `[eco] FATAL: tensor <dtype|rank|dimension> <v> is invalid (HEAP_099)`.
   The JVM throws `IllegalArgumentException` with the same texts.
5. `test/scripts/check-tla-manifest.sh` and `check-kernel-license-manifest.sh` are not executable in this
   tree; they were run with `sh`.

**Results (2026-12-16, this container).**
- `TensorObject` 9/9. `LOS` 56/56, `ursery` 22/22, `Promoted boxed Ints` 1/1, `HEAP_089` 2/2, `Hash v5` 3/3,
  `threaded-gc-04b` 16/16, `CR-011` 1/1.
- Canary green after `--update`. License manifest green after `--update`.
- `jvm-selftest`: 68 classes, all 0 failures (`ElmTensorTest` 38 checks).
- Native E2E after wiping `build/test/*/eco-stuff`: `TEST_FILTER=elm-core --target full`, 117/117, static
  asserts passed. The `full` chain then stopped at `run-compiler-io-tests`: 1 of 20 failed ("a
  --local-package seen for the first time is copied into the package cache"). The cause has nothing to do
  with this plan: `version.txt` says 0.3.0 but `compiler/src/Compiler/Elm/Version.elm` `compiler` is still
  `Version 0 2 0`, so the package cache is `~/.eco/0.2.0` while the test looks in `~/.eco/0.3.0`. The steps
  after it (node-addon, driver-cli, max-smoke) did not run.
- JVM E2E `TEST_FILTER=Debug,elm-core/ --target jvm-e2e`: 129/129.

**Unverified / owed.**
- `build-validate` (ECO_HEAP_VALIDATE pre-walks over tensors, V1/V2 YLOS checks) is owed at the end of the
  series.
- The typed printer's MJS arm on native is untested until 03 (no type graph names a linear-algebra type yet);
  the JVM `render(true)` is tested directly.
- No Elm program can build a tensor yet; 03/04 cover the paths end to end.

