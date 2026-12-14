---
status: not-started
updated: 2026-12-14
---

# Compact Custom and Record headers (design note)

The design note that `plans/native-perf-gaps-from-jvm-study.md` P11 asks for. It covers which
objects shrink, what the GC scanner then needs, the invariants the change touches, and the payoff
estimated from measured allocation volumes. If the change is wanted, the implementation is a
separate plan, and step 0 below decides that from a cheap measurement.

## Today

Every heap object starts with the 64-bit `Header` (Heap.hpp): `tag:5 color:2 pin:1 age:2
unboxed:6 refcount:15 builder:1` in the low 32 bits and `size:32` in the high 32.

- **Custom** has a second word at +8: `ctor:16` (CTOR_BITS) and the kinds of fields 0-23 in
  `unboxed:48`. Its fields start at +16. `header.size` is the field count (≤ 2040),
  `header.unboxed` is K, the number of tail kind words (HEAP_019, HEAP_077).
  A 1-field Custom is 24 B, 2 fields 32 B, 3 fields 40 B.
- **Record** has a kind word at +8 (fields 0-31). Its fields start at +16; field count ≤ 2047.
  A 2-field record is 32 B (the JVM's is 24 B with compressed references).
- **ElmArray** has `length:32` and 32 bits of padding at +8; `header.size` is the capacity.
- **Cons** is 24 B, with its kinds in the header. The JVM's 16 B comes from compressed
  references, which this note does not propose.

The field kinds of a Custom or Record are static per constructor or record shape after
monomorphization, but each object still carries them in its own word. The header's 32-bit
`size` holds a field count that needs 11 bits.

## Proposal

Move the constructor index and, for small objects, the kinds into the header's high 32 bits.
This drops the second word of almost every Custom and Record.

**Custom**, the header's high 32 bits:

| bits | field |
|---|---|
| 32-47 | `ctor:16` (byte offset 4, 2-aligned: a case dispatch is one `i16` load, as today) |
| 48-58 | field count, 11 bits (limit 2040 unchanged) |
| 59-63 | kinds of fields 0-1 (low part) |

- **Small form, 1-5 fields:** the kinds of fields 0-4 take 10 bits: the 5 spare `size` bits plus
  `header.unboxed`, whose K is always 0 for so few fields. There is no second word, so fields start
  at +8. 1 field: 24 → 16 B; 5 fields: 56 → 48 B.
- **Wide form, 6+ fields:** a kind word at +8 for fields 0-31, the same shape as the Record's, with
  K tail words beyond that as now. Fields start at +16. CUSTOM_HDR_SLOTS becomes 32.

The field count is static per constructor, so compiled code knows the form, and with it every
field offset, at each construct and project site. A case dispatch reads only the ctor, which is in
the same place in both forms.

**Record:** the field count takes bits 32-42. The small form covers 1-13 fields: 21 spare `size`
bits plus `header.unboxed` hold 13 kinds. Its fields start at +8. 14+ fields keep the kind word.

**Not proposed:**
- **ElmArray's length word.** `header.size` is a 32-bit capacity, so there is no room in the
  header for the length. The saving would be 8 B on arrays averaging 178-272 B (3-4 %).
- **Cons.**

**Unchanged:**
- `refcount` bit 14, the hash-slot flag, and the slot at the object's end (HEAP_090).
- The census id in `refcount` bits 0-13.
- The builder and pin bits.

## What the GC scanner needs

Nothing beyond the header, as now.
- **Object size:** `8 + 8·n` in the small form; `16 + 8·n + 8·K` in the wide form; plus the hash
  slot when it is flagged.
- **Kinds:** read through `customSlotKind` / `recordSlotKind`, as HEAP_019 already requires. The
  accessor picks the form from the field count; that branch is predictable, and the small form
  needs no second load.
- **Field base:** a new `customFields(c)` / `recordFields(r)`, `+8` or `+16` by the same test.

The minor and major collectors, the snapshot mark (HEAP_095) and the heap validator all go through
these accessors. Equality, compare, hashing, Debug.toString and the TypeGraph views do too.

## What changes where

- **`Heap.hpp`.** `Custom` and `Record` stop being C structs with a flexible array at a fixed
  offset. They become opaque, read through accessors (`customCtor`, `customFieldCount`,
  `customFields`, `customSlotKind`, and the Record ones), so the C++ compiler finds every
  site.
- **Sites to convert:** about 140 `ctor` reads and about 390 `values` uses in `runtime/src`,
  `elm-kernel-cpp/src` and `system-kernel-cpp/src`. These counts include Tuple and Closure uses,
  which do not change.
- **Codegen.** `layout::CustomCtorOffset`, `CustomFieldsOffset`, `RecordUnboxedOffset` and
  `RecordFieldsOffset` (EcoToLLVMInternal.h) are used at 35 sites in EcoToLLVMHeap /
  ValueAgg / ControlFlow. The offsets become functions of the static field count. Also affected:
  - EcoFoldProject and EcoUnconsFusion, which match projections by offset;
  - the inline-allocation header word (`composeHeader`, HEAP_034(b)), which gains the ctor and
    kind bits. It stays a compile-time constant, and the separate kind-word store goes, so a
    construct saves one store;
  - static constant Customs and Records emitted into data segments.
- **Runtime allocation helpers** (`allocCustom` and the like) and every kernel that builds a
  Custom by hand: Json values, SeqDict and Dict nodes, Maybe/Result in C++, and Bytes decoders.

**Invariants to amend:**
- HEAP_019 (where the kinds live; CUSTOM_HDR_SLOTS);
- HEAP_077 (K is 0 in the small form);
- HEAP_034(b) (header composition);
- REP_HEAP_002 (the kind position);
- HEAP_004 (`getObjectSize` per form);
- HEAP_090 (the hash slot follows the fields, wherever they start);
- HEAP_095 (snapshot layout).

A new HEAP row would fix the two forms and the 5 / 13 field thresholds.

Heap.hpp is not pinned by the TLA canary, but the GC files that read field kinds (census lines)
may be. Each pin that fires gets its AUDIT entry.

## Payoff, from measured volumes

**Self-build** (np-P6.4b-boot run 1, GC exit statistics):
- **Promoted:** 234.1 M objects, 8,311 MiB. 159.6 M of them are Customs (5,908 MiB, average
  38.8 B).
- **Custom field counts:**

  | fields | promoted Customs | MiB |
  |---:|---:|---:|
  | 1 | 29.1 M | 671 |
  | 2 | 41.8 M | 1,276 |
  | 3 | 47.7 M | 1,838 |
  | 4 | 8.2 M | 376 |
  | 5 | 32.7 M | 1,746 |
  | 6 | 15 K | – |

  Every promoted Custom except 15 K has at most 5 fields, so the small form covers them all.
- **Savings:**
  - Customs: −8 B × 159.6 M = −1,217 MiB, which is −20.6 % of Custom bytes.
  - Records (11.4 M promoted, average 49 B): −87 MiB.
  - **Promoted bytes overall: −1,304 MiB, −15.7 %.**
  - **Nursery copying:** 174.5 M Custom and 13.3 M Record copies, so −1.43 GiB copied.
- **Time:**
  - GC and allocation are 3.73 s of the 57.5 s wall (6.5 %), plus 5.8 s of background marking CPU.
    The byte-proportional parts of that, if cut by about 16 %, give about 0.4-0.6 s, about 1 %
    of the wall.
  - Mutator effects come on top: the compiler's IR is mostly Customs, now 21 % smaller, which
    means better cache use and less page clearing, and each construct does one store fewer.
    These cannot be estimated from the counts.
  - Allocation counts by kind are not available under inline allocation (the statistics say
    `surv n/a`), so total allocated bytes are not known.

**dc-array-map-boxed:**
- 94 % of its promoted objects are 2-field records: 31.1 M, 949 MiB.
- 32 → 24 B gives −237 MiB, and the 1-field Customs −8 MiB: **−19.9 % of the 1,230 MiB promoted**.
- The old-generation peak would drop from about 1.9 GB to about 1.5 GB.
- Nursery copying: −334 MiB.

**ctor-tokens:** after P6.4b nearly nothing is promoted (99 objects), and its 1.87 M nursery copies
are mostly Cons cells. There is little gain here.

## Verdict and step 0

The memory gain is clear: about 16 % of the self-build's promoted bytes, and 20 % on record-heavy
code. The time gain is uncertain: about 1 % of the self-build from GC volume, plus an unmeasured
mutator share. The change touches every Custom and Record access in the runtime, kernels and
codegen.

**Step 0 (before any plan):** bound the payoff cheaply by doing the opposite.
- Pad every Custom and Record with 8 extra bytes at the end. This changes only the allocation
  sizes and `getObjectSize`; no field moves.
- Measure the self-build and the suite once against the current baseline. The slowdown from +8 B
  approximates the gain from −8 B.
- Write the implementation plan if the bound reaches about 1.5 % of the self-build or 5 % on the
  GC-bound workloads, or if memory is a goal in its own right.

If it is written, its first step is the accessor conversion with the layout unchanged (byte-
identical output), and the second is the layout switch.
