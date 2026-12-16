# Span fusion: one set of cursor ops over every contiguous run

**Status: design, 2026-12-02. Nothing here is implemented.**

This is a follow-on to [fused-bytes-compilation.md](fused-bytes-compilation.md), the original design
for Bytes fusion. That design gave Bytes encoding and decoding a cursor, a `(ptr, end)` pair threaded
through SSA, and a dialect of its own. It is implemented: the ops are now the `eco.bf.*` family
(`runtime/src/codegen/dialect/EcoBFOps.td`), described in
[theory/compiler/bytes-fusion.md](theory/compiler/bytes-fusion.md).

This document generalizes the cursor from bytes to every contiguous run the heap holds: Strings,
JsArrays and list chunks as well as Bytes. The new op family is `eco.span.*`. A **span** is a contiguous
run of fixed-width elements: a base object, an offset, a length, an element width, and for 8-byte slots
an element kind. The family is the shared infrastructure that the MLIR loop templates proposed in
[kernel-retirement-survey.md](kernel-retirement-survey.md) need. It replaces `eco.bf` entirely (§4).

The decision this document rests on: **unify the ops, not the heap layout.** The existing tags and
object layouts stay as they are. Code over a span is written once and specialized per element width
and kind.

---

## 1. The spans the heap already has

Every one of these is, or contains, a span:

| Tag | Payload | Live range | Element |
|---|---|---|---|
| `ByteBuffer` | inline at +8 | `[0, size)` | u8 |
| `LargeByteHeader` | pinned body elsewhere (HEAP_081) | `[0, size)` | u8 |
| `ByteBufferSlice` | a run of a `ByteBuffer` or `LargeByteHeader` | `[offset, offset + size)` of the base | u8 |
| `ElmString` | inline at +8, trailing hash slot (HEAP_088) | `[0, size)` | u16 |
| `LargeStringHeader` | pinned body elsewhere | `[0, size)` | u16 |
| `StringSlice` | a run of a UTF-16 leaf or large header | `[offset, offset + size)` | u16 |
| `StringUtf8Leaf` | inline at +8, all ASCII (HEAP_032) | `[0, size)` | u8 |
| `StringUtf8View` | a run of a `ByteBuffer`, `LargeByteHeader` or `StringUtf8Leaf` | `[offset, offset + size)` | u8 |
| `ElmArray` (JsArray) | inline at +16 | `[0, length)`, capacity `size` | 8-byte slot, kind in `unboxed` bits 1:0 |
| `ListBacking` | inline at +16 | `[hd, size)`, filled from the end | 8-byte slot, kind in `unboxed` bits 1:0 |
| `ConsChunk` | a run of a `ListBacking`, then `next` | `[offset, offset + k)` of the backing | as the backing |

There are two exceptions:
- **`StringRope`** is a tree of spans, not a span.
- **A list** is a chain of spans (chunks) and single cells (`Cons`).

**Bytes is always contiguous.** It has no rope or chunked form; `Bytes.Encode` sizes its output first
and writes one buffer.

What varies between the rows is where the payload starts, how the live range is recorded, and the
element width. After those are resolved, every row is the same thing: `(base, offset, length, width,
kind)`.

## 2. What is shared today, and what is not

Three mechanisms already walk spans, each in its own way:

- **The `eco.bf` cursor.**
  - **What it is:** a `(ptr, end)` pair of raw pointers into a u8 buffer. Reads are unchecked loads
    guarded by a dominating `eco.bf.require`.
  - **Across a collection:** the raw pointers cannot survive one, so BFToLLVM saves the cursor as
    offsets from its buffer and rebuilds it afterwards (`eco.bf.cursor.offsets` / `eco.bf.cursor.rebase`,
    BFOPS_039).
  - **Writing:** an encoder writing across a collection marks its buffer a builder
    (`eco.bf.builder.begin`/`end`).
- **The list cursor** (`Passes/EcoListCursor.cpp`).
  - **What it is:** an `scf.while` walk carries `(node, idx)`. The node is a GC value and the index an
    `i64`.
  - **Reads:** marker calls, expanded before RS4GC into plain loads, read the element at the position,
    so stepping neither allocates nor adds a statepoint.
  - **Across a collection:** nothing is needed. The position is a relocatable value plus an integer,
    and the address is recomputed at each access.
- **The C++ kernels.** Each has its own loops over `u16*`, `u8*` and `Unboxable*`, and builds results
  through one of three builder protocols: `allocArrayBuilder` with `BuilderGuard`, `listChunkChain`
  with `finishChunkChain`, or the scratch stack.

The two cursors make opposite trade-offs:
- **Raw pointers** are fastest between GC points but need a rebase after each one.
- **`(GC base, index)`** is always safe but recomputes the address on every access.

## 3. Design

### 3.1 Positions in the IR; raw pointers only between GC points

In the `eco.span` IR, a cursor's position is its span (the object that holds it) plus an element
index. No raw pointer appears in the IR. The address of element *i* is `payload(base) + i × width`.

Lowering turns a cursor into raw pointers, `{ptr, end}` for u8 spans, and keeps them only between
points that may collect. The lowering pass's GC-safety analysis (`SpanGCSafety`, carried over from
BFToLLVM's `CursorGCSafety`) re-derives them after each such point:
- It finds the GC points (`mayCollect`).
- It follows each cursor back to its span through loops and branches (a union-find over cursor values).
- It inserts internal ops that save the cursor's offsets before the point and rebuild it from its span
  after.
- It marks a buffer written across a GC point as a builder (HEAP_BUILDER_001..003).

The emitter never emits those internal ops (`eco.span.cursor_offsets`, `cursor_rebase`,
`builder_end`) or the `eco.builder` attribute that marks an `alloc` as a builder. Only the lowering
creates them.

- **Loops with no GC point in their body**, such as a search, a fold with an allocation-free callback,
  copying, hashing or comparison: nothing is re-derived inside the loop, and it is a plain typed loop
  over memory, which LLVM can vectorize.
- **Loops whose body may collect**, such as an allocating callback: the cursor is rebuilt after the
  call.

Whether a call is a GC point is decided by `mayCollect` at lowering time. That is before
`EcoGcFreePropagation` decides which generated functions are GC-free (§3.8), so a call to a generated
callback is treated as a GC point at that stage. The rebuild is therefore written so that it costs
nothing when the late verdict says the call cannot collect (§3.8, option D).

Two alternatives were considered and rejected (plan 01, decision D1):
- **Derived `addrspace(1)` pointers relocated by RS4GC.** The runtime's stack-map walker
  (`ThreadLocalHeap.cpp`) treats every stack-map slot as an object pointer and ignores LLVM's
  base/derived pairing, so an interior pointer would be read as an object. Today's code works only
  because RS4GC rematerializes GEPs, which a cursor carried through a loop phi cannot be. Large bodies
  are header-less, so they cannot be `addrspace(1)` at all (HEAP_081).
- **A GC-free `(index, end)` cursor with the address recomputed through a runtime helper on every
  access.** Encoder stores may alias what the helper reads, so LLVM could not merge or hoist the calls,
  which risks a call per element written.

**Sizes are 32-bit.** Every heap size is a `u32` (`Header.size`), and the runtime helpers take `u32`,
so counts, lengths and widths in the span ops are `i32`. A 64-bit index appears only inside the
lowering, where address arithmetic needs it.

### 3.2 Entry: resolving a value to its spans

Templates specialize on the **span**, not on the tag. The tag of a String or Bytes value is only known
at run time; there are six String forms and three Bytes forms. One loop body per tag would mean six
copies of every String template, and 36 for two-operand templates such as `startsWith` or `compare`.
Instead, one entry op resolves the tag, and the loop body depends only on width and kind:

- **`eco.span.view %v {family}`.**
  - **Applies to:** a value that is one span, which is every Bytes, a JsArray, and every String except a
    rope.
  - **Returns:** `(base, offset, length, width)`.
  - **How it lowers:** by resolving the tag to the payload position and live range in the table in §1.
    `family` is `bytes`, `string`, `array` or `chunk`, and bounds the tags considered.
    - **Bytes:** resolved by the existing runtime helpers (`elm_bytebuffer_data` and `_len`), so for
      Bytes `eco.span.cursor` and `eco.span.length` are enough and plan 01 needs no `view`.
    - **Other families:** whether the switch is emitted inline or goes through helpers is decided in
      plans 03 and 04. An inline switch must keep the rules the helpers keep today:
      - follow a forwarded object (HEAP_030);
      - treat the Empty constant as an empty span (HEAP_071);
      - never read a large body except through its accessor (HEAP_081);
      - read layouts only where an invariant row allows it, in the manner of BFOPS_030/032.
  - **String width:** for a String it also returns the width (u8 for the UTF-8 forms, u16 otherwise).
    The template then branches once into a u8 body or a u16 body, two specializations rather than six.
- **`eco.span.for_each %v {family} (region)`.**
  - **Applies to:** a value that may be several spans, a rope or a chunked list.
  - **What it does:** runs its region once per span, in order, with `(base, offset, length, width)`. For
    ropes this is `forEachSegmentEx`'s explicit-stack walk. For lists it steps from chunk to chunk, and
    a lone `Cons` cell is a span of length 1, so the region needs no separate path for it.
  - **The alternative:** a template that wants one span can flatten first (`ensureFlat`), at the cost
    of a copy.

For the element **kind** of a JsArray or a list, compiled code already knows it from the Elm type
(REP_HEAP_002), so the kind is a compile-time parameter. Only String width is decided at run time. The
kind is a guarantee, not an expectation: an Int, Float or Char element is always stored unboxed (§3.7).
A template therefore has one body per kind and no run-time kind check. A validate build asserts the
kind at `view`.

### 3.3 Cursor ops

(§3.3a below, agreed 2026-12-03, is the vocabulary the span ops converge on: one set of ops over every family.
This section is the original sketch it refines.)

| Op | Meaning |
|---|---|
| `eco.span.cursor %v {family} : !eco.span.cursor<elem>` | A cursor over the whole span of `%v`. `elem` is one of `u8`, `u16`, `boxed`, `int`, `float` or `char`. A form with a sub-range (`[offset, end)`) is added when a template first needs one. |
| `eco.span.length %v {family} -> i32` | The span's length in elements. |
| `eco.span.require %c, %n -> i1` | At least `n` elements remain: the generalization of `eco.bf.require`, with the same rule that a passing check must dominate every read it guards (BFOPS_013). The compare is unsigned, so a negative count fails the check. The count is `i32` or `i64`. A length read from the data is passed as the untruncated `i64`, so a length of 2^32 + 4 is not truncated to 4 and passed. |
| `eco.span.read %c -> (value, cursor)` | Read one element and advance. For kind boxed the result is an `!eco.value`, a GC value from then on. Kind boxed means an element type other than Int, Float or Char, never a boxed primitive (§3.7). |
| `eco.span.load %c, %i -> value` | Random access at `offset + i`, for indexed templates (`indexedMap`, `slice`). |
| `eco.span.index %c -> i64` / `eco.span.remaining %c -> i64` | Position queries, for results that hand back a position (`indexes`, `uncons` rest, `dropWhile`). |
| `eco.span.compare %a, %b, %n` / `eco.span.find %c, %needle` | Bulk ops that lower to `memcmp` and the SIMD search (`forEachUnitMatch`) rather than to element loops. |
| `eco.span.copy %dst, %src {family} -> cursor` | Copy the whole span of the value `%src` into a builder cursor of the same width (`memcpy`), and advance the destination. A cursor-to-cursor form, copying `n` elements, is added when a template first needs one. |
| `eco.span.extract %c, %n {family} -> (value, cursor)` | A new value holding the next `n` elements, and the cursor advanced past them. It allocates, so it is a GC point. For Bytes it copies, as `eco.bf.read.bytes` does; returning a slice view for long reads is a later, measured change. |

**Typed reads and writes on byte spans.** On a u8 cursor only, two more ops read or write a scalar
wider than one element, at any byte offset:

| Op | Meaning |
|---|---|
| `eco.span.read_scalar %c {scalar, endian} -> (value, cursor)` | An unaligned load of `scalar` (`i8`, `u16`, `i16`, `u32`, `i32`, `f32`, `f64`), with a byte swap when `endian` differs from the host's, extended to the Elm value (`i64` for integers, `f64` for floats). `endian` is present exactly when the scalar is wider than one byte. |
| `eco.span.write_scalar %c, %v {scalar, endian} -> cursor` | The inverse: truncate or convert, swap if needed, store unaligned. A one-byte write is `eco.span.write`. |

The verifier accepts them only on `!eco.span.cursor<u8>`. A multi-byte read at an arbitrary offset is a
byte-span concept; the other spans are read element by element.

### 3.3a The unified span vocabulary

Plans 01 and 03 each added the span ops their client needed: Bytes the streaming ops (`read`/`write`,
`require`, scalar reads), Array the indexed ones (`load`/`store`). The difference between the families is the
cursor's lowered representation, not the meaning of the ops. So the span ops are one vocabulary over all four
families. A cell of the op × family matrix below is filled when a client first needs it (plans 03 follow-ups,
04, 05), never speculatively.

**The cursor type carries the family:** `!eco.span.cursor<family, elem>`. Legal pairs, in one verifier table:

| family | elems |
|---|---|
| `bytes` | `u8` |
| `string` | `u8` (the all-ASCII UTF-8 forms, HEAP_032), `u16` |
| `array`, `chunk` | `int`, `float`, `char`, `boxed` |

Every access op takes the buffer value as well as the cursor (`%buf, %c`), so the lowering always has the heap
object to resolve or re-derive; the bytes lowering may ignore it. No access op carries a family attribute: the
cursor type says which lowering applies.

**Creating and publishing**

| Op | Meaning |
|---|---|
| `%c = eco.span.cursor %v [%from, %to]?` | a cursor over `v`'s live range, or a sub-range |
| `%buf, %c = eco.span.alloc %n` | a new object of `n` elements, a builder: ByteBuffer, String leaf, `ElmArray`, `ListBacking` |
| `%n = eco.span.length %v` | the element count, `i64` |
| `eco.span.finish %buf, %c` | publication: the live range (`ElmArray.length`, `ListBacking.hd`), a String's hash slot state, the builder bit cleared (§3.4) |

**Position**

| Op | Meaning |
|---|---|
| `%ok = eco.span.require %c, %n` | at least `n` elements remain, unsigned 64-bit (BFOPS_013) |
| `%i = eco.span.index %c`, `%r = eco.span.remaining %c` | position queries (`indexes`, `uncons` rest, `dropWhile`) |
| `%c2 = eco.span.advance %c, %n` | skip `n` elements |

**Elements, sequential and random**

| Op | Meaning |
|---|---|
| `%x, %c2 = eco.span.read %buf, %c` | read one element and advance |
| `%c2 = eco.span.write %buf, %c, %x` | write one element and advance |
| `%x = eco.span.load %buf, %c, %i [published] [resolved]` | the element at `position + i` |
| `eco.span.store %buf, %c, %i, %x [resolved]` | write at `position + i`, into a builder |

`%x` has the element's SSA type: `u8` → `i64`, `u16` → `i32`, `int` → `i64`, `float` → `f64`, `char` → `i32`,
`boxed` → `!eco.value`. A write or store to a boxed builder keeps its live range current (SPAN_005). `published`
says the buffer is immutable (not a builder): the load then has no memory effect and folds like `eco.array.get`.
`resolved` says the buffer operand is an `eco.span.resolve` result (SPAN_007). A `ListBacking` filled back to
front is `store` at `n - 1 - i`; no op of its own.

**Bulk**

| Op | Meaning |
|---|---|
| `%d2, %s2 = eco.span.copy %dst, %dc, %src, %sc, %n` | copy `n` elements cursor to cursor, both advancing: a `memcpy`, then a boxed builder's live range; same element type both sides. Bytes' whole-span copy is `n = length` from a start cursor. |
| `%v, %c2 = eco.span.extract %buf, %c, %n` | a new object of the same family holding the next `n` elements (`Bytes` read, `String.slice`, `Array` slice) |
| `%c2 = eco.span.fill %buf, %c, %x, %n` | write `x` `n` times (`repeat`, padding) |
| `%i = eco.span.find %buf, %c, %nbuf, %nc` | the index of the next match or −1 (the SIMD search, `forEachUnitMatch`) |
| `%o = eco.span.compare %a, %ca, %b, %cb, %n` | −1, 0, 1 (`memcmp`, or kind-aware for boxed) |

**Several segments.** `eco.span.for_each %v [reverse] { ^seg(%buf, %c): … }` visits each segment of a rope or a
list chunk chain in order (or reversed, for `foldr`); a lone `Cons` cell is a segment of length 1 and a flat
object is one segment, so a template is written once over segments.

**Family-specific ops, deliberately few:** `read_scalar` / `write_scalar` (bytes: a wider scalar at any byte
offset, with a byte order), and for strings `read_char` / `write_char` (one code point, a surrogate pair on
`u16`) and `width` (whether a String's body is `u8` or `u16`, the one width decided at run time; a template
branches on it once at entry, then makes its cursor).
`eco.string.utf8_*` and `eco.bytes.encoder_*` cross families and stay ops of their own.

**Internal** (inserted by passes only): `eco.span.resolve %buf [after %prev]`, `cursor_offsets` /
`cursor_rebase`, `builder_end`.

**Lowering is by representation, not by op:**

| family | cursor | element address | across a GC point |
|---|---|---|---|
| `bytes` | `{ptr, ptr}` raw (the payload is behind `elm_bytebuffer_data`: slices, large bytes) | the pointer | rebuilt (`cursor_offsets` / `cursor_rebase`, BFOPS_039) |
| `string` | `{ptr, ptr}` raw (the units are behind `eco_string_data`: a slice's base, a large String's pinned body, a UTF-8 view's ByteBuffer) | the pointer; 1 or 2 bytes a unit | rebuilt, as bytes (SPAN_009) |
| `array`, `chunk` | `{i64 pos, i64 end}` (SPAN_004) | resolved base + header + elem size × index, an `addrspace(1)` GEP | re-resolved (SPAN_007); RS4GC relocates the base |

`SpanGCSafety` keys its rules on these two representations, so a new family only says which it uses; the alias
scopes of builders (SPAN_007) apply to every builder family. `string` was first planned as an index family and
became a pointer one (plans/eco-span-04 D1): its five flat forms keep their units in four kinds of storage, two of
them not heap objects, which one data-pointer helper covers and a resolved GC base could not.

**A template reads the same over every family.** `map` is `length`, `alloc`, `cursor`, then a loop of `load`,
the callback and `store` (or, for String, `read_char` and `write_char`), then `finish`; List wraps it in
`for_each` over the chunk chain and String over the rope.

**Order of migration.** (1) The cursor type gains its family and every access op its `%buf` operand, a
mechanical change to today's ops, BytesFusion's output and the fixtures. (2) Each later step fills cells:
plan 03's array follow-up (`copy`, `fill`, `load published`, the `eco.array` ops retired onto these), plan 04
(the `string` family, `read_char` / `write_char`, `for_each` over ropes, `find`, `compare`), plan 05 (the `chunk`
family, `for_each` over chains).

**Filled so far (2026-12-03, plan 03 follow-up 2).** Step (1) is done: `EcoSpanOps.td` has the
`<family, elem>` cursor, `%buf` on `read`, `write`, `read_scalar`, `write_scalar`, `load`, `store`, `copy`,
`extract` and `fill`, and one legality table in `EcoOps.cpp` (`spanPairLegal`, SPAN_001), which also rejects an
op on a family it has no lowering for yet. Cells filled: `bytes` and `array` for `alloc`, `cursor`, `length`
(`i32` or `i64`), `finish`, `require`, `advance`, `read`, `write`, `copy` and `extract`; `array` for `load`,
`store` and `fill`; `bytes` for the scalar ops. `published` is on `cursor` and `length` as well as `load` (no
memory effect, as `eco.array.get` and `length` were `Pure`). Not yet built: `index`, `remaining`, `find`,
`compare`, `for_each`, the sub-range form of `cursor`, and every `chunk` cell.

**Plan 04 (2026-12-03).** The `string` cells: `alloc`, `cursor`, `length`, `require`, `advance`, `read`, `write`,
`extract`, `finish`, `copy`, and the string-only `width`, `flat` (a rope flattened, the thread's last rope cached),
`read_char`, `read_char_back` (by position, for `foldr` and `reverse`) and `write_char`; `width` and `flat` are
String ops (`eco.string.width`, `eco.string.flat`), since a span is always contiguous. `view` is new and
the only sharing op (`extract` always copies; SPAN_010). A String of unknown length is built in a unit scratch
outside the heap (SPAN_012), since a String has neither spare capacity nor a builder bit. `find`, `compare` and
`for_each` stay unbuilt as span ops: the search kernels already run SIMD over every form, ropes included, and a
String template walks a rope's leaves itself (an outer loop over a rooted leaf stack, a span loop per leaf, a split
surrogate pair handed from one leaf to the next), so it never flattens a rope.

**Plan 05 (2026-12-03).** The `chunk` cells: `alloc` (a `ListBacking` builder allocated inline with
`__eco_alloc_inline_dyn`, at most 510 elements, boxed slots zeroed), `cursor` and `length` (its capacity),
`load` and `store` (shared with `array`: both keep elements from byte 16; a chunk store tracks no length),
`resolve` and `finish` (the builder bit cleared inline); SPAN_016. `for_each` is not built for chains either:
a List template (SPAN_015) is an outer loop over spine nodes (`eco.list.node_kind`, `cons_head`, `cons_tail`,
`chunk`; a cell is a run of one) around the per-run loop, as String's rope walk is. The map family's results are
cons cells consed from each segment's backing, so later `x :: rest` walks in compiled Elm stay as cheap as
elm/core's; `reverse`, `append`, `concat` and `take` link `ConsChunk`s (`eco.list.make_chunk`).

### 3.4 Builder ops

There is one protocol in place of today's three. It is the HEAP_BUILDER_001..003 rules as ops:

| Op | Meaning |
|---|---|
| `eco.span.alloc %n {family} -> (!eco.value, !eco.span.cursor)` | Allocate an object with room for `n` elements and return a write cursor. The family's layout is used: `ByteBuffer`, `ElmString` or `StringUtf8Leaf`, `ElmArray`, `ListBacking`. It is a GC point. |
| `eco.span.write %c, %v -> cursor` | Store one element and advance. `ListBacking` writes go from the end, matching its `hd` rule. |
| `eco.span.finish %obj, %c` | The publication point, after the last write. It takes the final cursor, so it is the last use of the object's write cursor. It sets the live range where the layout records one (`ElmArray.length`, `ListBacking.hd`) and a String's hash slot state. A boxed `ElmArray` builder is the exception: the collector traces it only up to its length, so each write sets the length and `finish` has nothing left to set (plans/eco-span-03 D2, SPAN_005). For Bytes it has nothing to do and lowers to nothing. Nothing may write through the cursor after it. |

**Builder marking.** The object becomes a builder only when the lowering's analysis finds it written
across a GC point. This is today's BFToLLVM behaviour: the analysis sets a unit attribute on the
`alloc`, whose lowering then calls the builder-begin helper, and inserts the internal `builder_end`
after the last cursor use, which is `finish`. An object filled with no GC point in between pays
nothing. HEAP_BUILDER_001..003 apply as they do now.

The segmented `List.map` design builds on these: a checkpoint walk, then for each segment from last to
first a `ListBacking` builder filled back to front, finished, and linked into a `ConsChunk`. So does the
String builder the survey proposes for `map`, `filter` and `fromList`, and the JsArray builder for
`map`, `indexedMap` and `initialize`.

### 3.5 Templates over spans

Each template proposed in the kernel survey becomes: an entry op, then one loop body per width, built
from cursor ops, a callback (inlined, called directly, or through `eco.apply`) and builder ops.

| Template | Entry | Body |
|---|---|---|
| `String.foldl` / `foldr` / `any` / `all` | `eco.span.for_each %s {string}` | read code points from u8 or u16 (surrogate pairs in u16); foldr walks each span backwards and the spans in reverse |
| `String.map` / `filter` | as above | plus a String builder |
| `String.contains` / `indexes` / `startsWith` | `eco.span.view` (flatten ropes) | `eco.span.find` / `compare` |
| `JsArray.map` / `foldl` / `initialize` | `eco.span.view %a {array}` | loop over 64-bit slots of a known kind, array builder |
| `List.map` and the other List templates (plan 05) | an outer loop over spine nodes (cells and chunks) | `ListBacking` builder per segment of at most 510, then cons cells (the map family) or linked chunks |
| Bytes decode and encode (BytesFusion) | `eco.span.cursor %b {bytes}` or `eco.span.alloc {bytes}` | `read_scalar` / `write_scalar` over a u8 cursor, `eco.string.utf8_*` for strings (§4) |
| equality, compare, hash on unboxed or byte spans | `eco.span.view` both sides | `compare` / CRC over the span |

### 3.6 Callbacks: lambda-set specialization chooses the call form

Cursors turn an operation over a span into a loop. Lambda-set specialization (LSS,
[theory/compiler/lambda-set-specialization.md](theory/compiler/lambda-set-specialization.md)) decides
what the loop body calls. Together they are the template specialization: a template op is expanded once
per specialization of the function that contains it, with the span's width and kind and the callback's
call form both fixed.

**Why the callback is usually known by expansion time.** LSS makes a lambda set part of a
specialization's key, so a higher-order function such as `List.map` or `Array.map` gets one copy per
set of functions its callers pass. Inside each copy the callback parameter's set is fixed. Global
optimization (`AbiCloning.elm`) then stamps the calls through a single-member set with a fast
evaluator, the direct-call target. `eco.list.map` already carries the result: its `callee` attribute is
that `$cap` clone, and its captures are projected out of the closure once, at emission, so the loop
never re-reads them. `MapTemplate`'s `Callee` type names the cases.

The template's call form follows from the set, in tiers:

| Lambda set of the callback | Call form in the loop body | Inlining |
|---|---|---|
| One lambda (`CalleeLambda`) | A direct call to its `$cap` clone, with the captures as loop-invariant arguments, or to the lambda itself when it captures nothing | `$cap` bodies of at most 64 LLVM instructions are `alwaysinline` before RS4GC (`ECO_CAP_INLINE_MAX_INSTS`, EcoBackend); a lambda with no captures has no `$cap` clone and is inlined only after RS4GC, once stamped gc-leaf (CGEN_072(d)) |
| One global function or constructor (`CalleeSpec`) | A direct call to the spec; a constructor is a call to its spec function too (an inline `eco.construct.*` in the body is a later step) | as above for small globals |
| Several known members, a complete `LSet` | **New:** dispatch once at loop entry. The callback is loop-invariant, so its closure's evaluator is compared with each member's before the loop, and one specialized copy of the loop runs per member (loop unswitching), with a generic copy as the fallback. Not built yet (after plan 05): until then such a set, and an `LVar`, takes the unknown tier | each copy as in the single-member rows |
| Partly known or unknown (`LPartial`, `LTop`) | **New for compiled code:** read the closure's descriptor once at loop entry (arity and the `sat[]` fast edge), then call that entry directly for every element, with arguments and result in the kinds of the callback's Elm type (§3.7) | none; one indirect call per element, with none of the per-call arity and kind checks of `eco_apply_closure_eval` and no boxing |

Notes on the tiers:

- **The unknown-callback tier is what the C++ kernels already do at run time.** `DirectCall`
  (`elm-kernel/src/DirectCall.hpp`) works out once per kernel call what `eco_apply_closure_eval`
  works out on every call. A template does the same in compiled code, so even a callback LSS cannot
  name gains over the kernel. It needs less than `DirectCall`, though. `DirectCall` reads the slot
  kinds and boxes or unboxes when they differ from the caller's, but a template's kinds come from the
  callback's Elm type, which the closure is guaranteed to match (§3.7). A fold's accumulator is carried
  unboxed whenever its type is Int, Float or Char.
- **Multi-member dispatch is new to Eco.** Today a set with two or more members always lowers to
  generic dispatch, because Eco never lowers a function type to a sum over its members. A span
  template is the one place where a sum costs a single test, made at entry and not per element. It
  needs a cap on the number of members, for code size, and a complete set: a false member list would
  send a call to the wrong code.
- **The ordering licence goes away.** `eco.list.map` today is emitted only where every member of the
  set is proven `Debug`-free, because it applies the callback first to last while elm/core's `foldr`
  goes last to first. A template that applies in foldr order, such as the segmented `List.map`, needs no
  licence. LSS then decides only the call form, never whether the template may be used. In August, 72 %
  of `List.map` specs were declined for an unprovable set; under these tiers they take the
  unknown-callback tier instead of the `foldr` lowering.
- **Inlining in MLIR.** The tiers above rely on LLVM's inliner for small `$cap` bodies. A template
  could instead clone the callee's MLIR body into the loop region before expansion. Eco-level rewrites
  such as unboxing, compare rewrites and constant folding would then see through the callback, and
  bodies over the LLVM threshold could be inlined when the loop is hot. That is a later step. The LLVM
  route already exists and covers the small callbacks that vectorization needs.
- **GC freedom decides the loop shape, but after expansion.** A direct callee that
  `EcoGcFreePropagation` stamps gc-leaf (CGEN_072) adds no statepoint to the body. The cursor rebuild
  the lowering emitted around the call then folds away in LLVM, and the loop can vectorize. Otherwise
  the body keeps its statepoint and rebuilds the cursor after the call. The template itself does not
  know which case it is in; §3.8 explains why, and when it would need to.

**What the template op carries.** Every span template op takes the same callback description, the
generalization of `eco.list.map`'s `callee`/`captures`:
- the closure value;
- an optional direct callee symbol and its captures;
- an optional list of member symbols for entry dispatch;
- the slot kinds of the arguments and the result. These are a function of the callback's Elm type
  (§3.7), so they are recorded for the verifier and the expansion, not read from the closure.

The front end fills it from the LSS facts, as `MapTemplate.derive` does today. The expansion pass picks
the tier from what is present. A shared ODS attribute or interface for this description keeps the
tiers identical across `map`, `foldl`, `filter`, `indexedMap`, `initialize` and the String templates.

### 3.6a How the callee is named (plans/eco-span-06, 2026-12-04)

One resolver, `AbiCloning.callbackStampFor`, names every template callback, and `postSettleTarget`, which
it shares with ordinary call sites (`stampCall`), resolves members that are not lambdas. In order:

| Callback | Named as | Where |
|---|---|---|
| Written as a global, a kernel, or a partial application of one (`String.foldr (::)`, `List.map2 (+)`) | its spec, the kernel's forwarder, or `CallbackPap` | `directCallbackStamp` |
| A lambda instance (with or without captures, Char captures allowed for templates) | `CallbackLambda`, `$cap` when it captures | `resolveRepresentative` |
| A global or constructor | `CallbackSpec` (the spec must take exactly the template's arguments) | `postSettleTarget` (LSS_025) |
| A kernel (`(+)`, `isNaN`, `Char.toUpper`) | the forwarder: the spec whose closure only calls the kernel | `postSettleKernel` |
| An accessor (`.name`) | the accessor's spec | `postSettleTarget` |
| A partial application of a global (`add3 1`) | `CallbackPap`: the spec, bound arguments projected from the closure and passed first | `papResolve` |
| A partial application of a kernel (`String.startsWith p`) | a lambda, made before monomorphization (`TypedKernelValues`, `inline.etaKernels`) | SPAN_018 |
| Several known members, or an unknown set | the closure applied generically | (entry dispatch not built: the plan-06 census found 13 such template sites in the E2E corpus and 2 in the compiler) |

The same kernel and accessor resolution makes ordinary calls direct, so a kernel callback inside elm/core's
own Elm code (`isOkay x` in `List.any`, `isGood x` in `Array.filter`'s lambda) becomes its intrinsic in
place. A fused Bytes decoder applies a lambda literal in place and keeps a stamped call (BFUSE_006).
`List.any`, `all` and `sortWith` are templates too (SPAN_017); `sortBy` and `sort` stay on the C++ kernel,
whose time is in `std::stable_sort` rather than in callbacks.

**Kernel bodies with a fallback (plans/eco-span-06 extension, SPAN_019).** A named kernel callee only pays
off when the kernel has an intrinsic at its types; the kernels below now have one that handles the common
inputs inline and calls the kernel for the rest, giving the kernel's result for every input:

| Kernel | Inline | Calls the kernel for |
|---|---|---|
| `compare`, `<`, `<=`, `>`, `>=` on tuples and lists of Int, Float, Char, String | a sign compared part by part (`CompareSpan`) | nothing; types with a type variable, over 8 leaves or lists over 2 deep stay on the kernel |
| `String.startsWith`, `endsWith` | units compared on flat Strings, affixes up to 32 units | longer affixes (the kernel's `memcmp` wins), ropes |
| `Char.toUpper`, `toLower` | the ASCII map | non-ASCII Chars |
| `String.toUpper`, `toLower` | the ASCII map of a UTF-8 form into a new UTF-8 String | UTF-16, ropes, `""` |
| `String.toInt` | flat Strings of 1 to 18 units | ropes, `""`, longer Strings |
| `String.cons` | an ASCII Char on `""` or a UTF-8 form, result under 32 units | everything else |

### 3.7 Int, Float and Char are always unboxed

**Implemented 2026-12-03** (plans/eco-span-02-canonical-kinds.md): G1 is checked in heap-validating builds at the list stores and in the collectors (HEAP_046), G2 by the typed kernel values pass and a compile-time check in both engines (REP_CLOSURE_003), and the list-head conversions that tolerated boxed primitives are gone. The closure-result conversion is gone too (P7: the `Debug` value lambdas are typed at their use), so a template calling a callback may assume its result has the kind of its Elm type; a boxed one aborts.

Templates depend on two guarantees:
- **Canonical element kinds.** Every list cell, list backing slot and JsArray slot that holds an Int,
  Float or Char has that primitive's slot kind. A kind-00 slot never holds a boxed `ElmInt`,
  `ElmFloat` or `ElmChar`.
- **Canonical closure kinds.** For every closure of Elm type `T1 -> … -> R`, at every stage, each
  parameter and the result have the kind of their type: i64, f64 or i32 for Int, Float or Char, and
  boxed for everything else, Bool included (REP_ABI_001).

With both, a template has one loop body per element width, never a conversion body. Every callback tier
calls with raw Int, Float and Char arguments and receives a raw result, and boxing never happens at a
template's call. A callback that does no other allocation keeps its loop GC-free.

**Where boxed primitives come from today.** Compiled code never puts one in a container or a closure:
- construction kinds follow SSA types (REP_BOUNDARY_002);
- list literals take each head's kind from the static layout (HEAP_046);
- lambdas are specialized at their types.

The only sources are polymorphic kernels. Each has one boxed implementation, and its type variables
cross the ABI as `!eco.value`. That allows two things:
- **A kernel stores an `a` it received boxed into a list or an array.** HEAP_046 already forbids this
  for JsArray and checks it (F5a, `validateArrayKind`). For lists the rule is kept producer by
  producer, with no check, and the runtime's list readers (`eco_cons_head_*`) still unbox a boxed head.
- **A polymorphic kernel is used as a function value** (`List.map (Debug.log "x") ints`). The closure
  names the C++ kernel, so it takes and returns a boxed `a`, and `eco_apply_closure_eval` converts.

**How the guarantees are kept** (plan `plans/eco-span-02-canonical-kinds.md`):
- **One check rule, with no static type.** By MONO_028, a boxed `ElmInt` only ever has the static type
  Int, so a kind-00 container slot holding a primitive-tagged object is always a violation. Validate
  builds check it at the list stores and when the collector copies a container, as they already do
  for arrays.
- **List producers** take their kind statically, or derive it from the tag at the store where a
  polymorphic kernel cannot know it, as arrays already do.
- **Each bare reference to a polymorphic kernel used as a function value gets a typed adapter**, either
  by eta-expansion or as a generated function. A compile-time check rejects a kernel closure whose kinds
  differ from its type's. The box moves inside the adapter, which is therefore not GC-free. Only
  `Debug.*`-style kernels need one.
- **The runtime's tolerance becomes asserts, then goes.** This covers the kind-00 branches of
  `eco_cons_head_*`, delivering a primitive from a boxed closure result, and unboxing a boxed list head
  in the JsArray kernels. Each one becomes a validate-build abort first, and is removed from release
  code only after a green heap-validate gate.

**What stays.** A kernel may still keep primitives boxed in its own private state, such as a Task
payload or a Json decoder result. It converts where such a value meets a closure (the argument
conversion in `eco_apply_closure_eval`, `DirectCall`) or escapes into a container. Templates never see
these values: by the time a value is in a span or reaches a template's callback, it is canonical.

**Templates assume the guarantees, and validate builds check them.** `eco.span.view` asserts the run's
kind against the static kind. At loop entry, the unknown-callback tier asserts the closure's stage
kinds against the callback's type. Release builds check neither.

### 3.8 Knowing GC freedom: when, and from where

A loop over a span can run with plain addresses only if nothing in its body can collect. For the
callback, that verdict is reached late. The lowering pipeline (`EcoPipeline.cpp`) runs in this order:

| Pass | What it knows about GC points |
|---|---|
| `EcoListTemplate`, where span templates would expand | nothing about callbacks |
| `EcoMarkGCLeafCalls` | stamps `eco.callee_gc_leaf` on calls to **kernels** whose declaration carries `eco.gc_leaf` (from the kernel facts) |
| `BFToLLVM`, later `SpanToLLVM` | `mayCollect` honours `eco.callee_gc_leaf`, so a call to a gc-leaf kernel is not a GC point; a call to a generated function is |
| `EcoGcFreePropagation`, last | decides which **generated** functions are GC-free and stamps them `gc-leaf-function` (CGEN_072) |

`EcoGcFreePropagation` cannot move earlier. It needs three things that exist only at the end:
- the final LLVM-dialect bodies, with markers read through `markers::finalView`;
- the capacity-hoisting facts (`eco-cap-covered`) from `EcoCapHoistPlan`, which must run after every
  pass that adds calls;
- being the last pass that changes bodies, so that every stamp stays true.

Moving it earlier would mean writing a second version of it over eco ops, which is option A below.
`EcoMarkGCLeafCalls` could move freely, but it only copies kernel facts and so says nothing about
generated callbacks.

**The options:**

- **D. The GC-safe shape folds away when the call cannot collect. This is the baseline.** (As built for
  arrays by plans/eco-span-03: an array cursor is an index, D1, so there is no rebuild arithmetic; each
  array is instead resolved once before the loop and re-resolved after each call that may collect, and the
  backend drops a re-resolve whose call turned out GC-free, SPAN_007. Bytes keeps the rebuild below.)
  - **What:** the span lowering always treats a call to a generated callback as a GC point and emits
    the rebuild around it. The rebuild is plain arithmetic on the span's object pointer: the
    offsets are `ptr − payload(base)` before the call and `payload(base) + offset` after it, where
    `payload` is an inline GEP and not a runtime call.
  - **Why it works:** if `EcoGcFreePropagation` later stamps the callee gc-leaf, RS4GC places no
    statepoint at the call and does not relocate `base`. At -O2 the rebuild is then
    `payload(base) + (ptr − payload(base))`, which folds back to `ptr`. This is most reliable once a
    stamped callback is inlined, which CGEN_072(d) allows after RS4GC. That is also the case
    vectorization needs.
  - **What it needs:** no new analysis, and it reads the authoritative verdict.
  - **What it costs:**
    - A gc-leaf callee that is not inlined is opaque to LLVM. The rebuild may then stay, costing an
      address recompute per iteration, but not a GC point.
    - The builder begin/end calls around a builder written across the call stay too, once per loop.
    - Bytes spans resolve their payload through the opaque `elm_bytebuffer_data`, so they do not fold.
      Today's Bytes loops call no callbacks, so this does not matter until it does.
- **A. An early GC-freedom analysis over eco ops.**
  - **What:** the same per-op classification and callee-to-caller fixpoint as `EcoGcFreePropagation`,
    sharing its code, run before template expansion. It would stamp `eco.callee_gc_leaf` on calls to
    generated functions and on a template op's callee.
  - **Precision:** it lacks the capacity-hoisting facts, so it misses functions whose allocations are
    covered by a reservation. On everything else it sees what the late pass sees.
  - **Risk:** a pass after it could add a call that may collect. A validation-build check would assert
    that every early stamp is confirmed by the late one.
  - **When it is needed:** only for decisions a template makes at expansion time that LLVM cannot undo:
    - the `memref`/`vector` bodies of §5.1;
    - a template-level capacity reservation (option E);
    - leaving out the builder begin/end calls.
- **C. The front end supplies member sets, not verdicts.**
  - **What the front end adds:** the LSS member set of a callback that the eco level sees only as an
    indirect call. Option A would judge each member, so that a complete set of GC-free members makes
    the indirect call GC-free.
  - **What it cannot supply:** `MapTemplate`'s `allocationFree` is not a usable verdict. It is a
    syntactic check used only for a count, and it misses allocation in called functions, constructor
    calls, string ops, kernel calls and boxing.
- **E. Reserving capacity in the template (later).** A callback that allocates a fixed size per element
  (a tuple, a boxed Float) could run without collecting if the template reserves n × size at loop entry,
  in bounded chunks for large n. This is capacity hoisting applied at loop level, and needs option A to
  know the callback's allocation.
- **Rejected: expanding templates after the late pass.** Templates must be lowered before RS4GC, and
  `EcoGcFreePropagation` must stay last.

**Decisions:**
1. **D is the baseline** (plan 03). The span lowering emits plain-arithmetic rebuilds for every span
   family except Bytes, and nothing earlier in the pipeline needs to know GC freedom.
2. **Measure before building A.** Run A in census mode on the self-compile and the E2E corpus, and
   compare the number of functions it marks GC-free with the late stamps. Build it only when a template
   decision needs it, with C supplying member sets.
3. **`MapTemplate`'s `allocationFree` is retired,** or, if A is built, reduced to counting A's verdicts.

## 4. Retiring `eco.bf`

**Status: done** (plans/eco-span-01-core-and-bf-migration.md, 2026-12-02). `EcoBFOps.td`,
`BFToLLVM` and `test/bf-codegen/` are gone; the ops below are as built.

`eco.span` replaces `eco.bf` entirely. Of its 30 ops:
- 20 map onto 10 public `eco.span` ops (plus `finish`, which is new). The 11 multi-byte and signed reads and
  writes collapse into `read_scalar` and `write_scalar`.
- 4 become internal `eco.span` ops, created only by the lowering's GC-safety analysis (§3.1);
- 1 is removed (`cursor.ptr`);
- 3 move to a small `eco.string` UTF-8 family, because they convert between a String and a byte span;
- 2 move to a small `eco.bytes` family, because they are the fallback to the runtime's Encoder walker
  and exist only for Bytes.

`EcoBFOps.td` and `BFToLLVM` are deleted at the end. The span lowering, `SpanToLLVM`, takes over
BFToLLVM's patterns and its GC-safety analysis, renamed `SpanGCSafety`. The span ops reach the heap
layouts only through the existing `elm_bytebuffer_*`, `elm_utf8_*` and `elm_encoder_*` runtime
helpers, so the encapsulation rules hold as stated: BFOPS_030/032 (generated code reads no header) and
HEAP_081 (compiled code never reads a large body). The implementation steps are in
`plans/eco-span-01-core-and-bf-migration.md`.

### 4.1 The mapping

| `eco.bf` op | Replacement | Notes |
|---|---|---|
| `eco.bf.alloc %n` + `eco.bf.cursor.init %buf` | `%buf, %c = eco.span.alloc %n {family = bytes}` | One op returns the buffer and its write cursor. It becomes a builder only when written across a GC point (§3.4). |
| `eco.bf.decoder.cursor.init %bytes` | `eco.span.cursor %bytes {family = bytes}` | All three Bytes forms, including slices, through `elm_bytebuffer_data` as today. |
| `eco.bf.cursor.ptr %c` | — | Removed. No raw pointer appears in the IR (§3.1). Only one fixture uses it; the emitter never does. |
| `eco.bf.bytes_width %b` | `eco.span.length %b {family = bytes}` | `i32`. |
| `eco.bf.require %c, %n` | `eco.span.require %c, %n` | Same dominance rule (BFOPS_013). The compare becomes unsigned, which fixes the negative-length case pinned by the XFAIL fixture `bf_require_negative.mlir`. Variable lengths are passed untruncated as `i64`, which fixes the sibling case of a length above 2^32 truncated into range. |
| `eco.bf.read.u8 %c` | `eco.span.read %c` | A plain element read on a u8 cursor, zero-extended to `i64`. |
| `eco.bf.read.i8` | `eco.span.read_scalar %c {scalar = i8}` | Sign-extended. |
| `eco.bf.read.u16`, `read.i16` `(le\|be)` | `eco.span.read_scalar %c {scalar = u16\|i16, endian}` | |
| `eco.bf.read.u32`, `read.i32` `(le\|be)` | `eco.span.read_scalar %c {scalar = u32\|i32, endian}` | |
| `eco.bf.read.f32`, `read.f64` `(le\|be)` | `eco.span.read_scalar %c {scalar = f32\|f64, endian}` | `f32` widened to `f64`. |
| `eco.bf.write.u8 %c, %v` | `eco.span.write %c, %v` | A plain element write on a u8 cursor, truncated. |
| `eco.bf.write.u16`, `write.u32` `(le\|be)` | `eco.span.write_scalar %c, %v {scalar = u16\|u32, endian}` | |
| `eco.bf.write.f32`, `write.f64` `(le\|be)` | `eco.span.write_scalar %c, %v {scalar = f32\|f64, endian}` | |
| `eco.bf.write.bytes %c, %src` | `eco.span.copy %c, %src {family = bytes}` | Copies the whole span of the value `%src`. |
| `eco.bf.read.bytes %c, %n` | `eco.span.extract %c, %n {family = bytes}` | A copy, as today. The `ok` result goes: it is a constant `true`, and nothing reads it. |
| `eco.bf.utf8_width %s` | `eco.string.utf8_width %s` | String → UTF-8 byte count (`elm_utf8_width`). |
| `eco.bf.write.utf8 %c, %s` | `eco.string.utf8_encode %c, %s -> cursor` | Writes the String's UTF-8 into a u8 builder cursor (`elm_utf8_copy`). |
| `eco.bf.read.utf8 %c, %n` | `eco.string.utf8_decode %c, %n -> (value, cursor, ok)` | Strict UTF-8 decode into a String (`elm_utf8_decode`). `ok` stays: invalid UTF-8 is a decode failure. Valid ASCII input of 32 bytes or more already becomes a zero-copy `StringUtf8View`. |
| `eco.bf.encoder.width %enc` | `eco.bytes.encoder_width %enc` | The runtime walker for an Encoder that fusion could not read (BFUSE_001). |
| `eco.bf.write.encoder %c, %enc` | `eco.bytes.encoder_write %c, %enc -> cursor` | As above; `elm_encoder_write_into`. The GC-safety analysis does not treat it as a GC point, so no cursor is rebuilt after it. At the LLVM level the helper is not yet declared gc-leaf, so it still gets a statepoint; stamping the non-allocating helpers is an optional step in plan 01. |
| `eco.bf.cursor.offsets` | `eco.span.cursor_offsets` (internal) | Created only by the lowering's GC-safety analysis (§3.1). |
| `eco.bf.cursor.rebase` | `eco.span.cursor_rebase` (internal) | As above. |
| `eco.bf.builder.begin %buf` | the `alloc`'s builder attribute (internal) | Set by the analysis; the `alloc` lowering then calls the builder-begin helper. |
| `eco.bf.builder.end %buf` | `eco.span.builder_end` (internal) | Inserted after the last cursor use, which is `eco.span.finish`. |

`eco.span.finish %buf, %c` has no `eco.bf` counterpart. The emitter emits it after the last write of
every fused encoder (§3.4).

### 4.2 Consequences

- **Invariants.** The `BFOPS_*` rows are restated over `eco.span` as they move:
  - BFOPS_013 (checks dominate loads) and the cursor-threading rows carry over unchanged.
  - BFOPS_021 (the cursor type is opaque) applies to `!eco.span.cursor`.
  - BFOPS_025 (the u8 cursor lowers to a two-pointer struct) keeps holding for u8; plans 03–05 state
    the lowering for the other elements.
  - BFOPS_028 (rebuilding a cursor recomputes its end) and BFOPS_039 (raw cursors are rebuilt across
    GC points) describe the carried-over analysis and its internal ops (§3.1).
  - BFOPS_030–033 (layout encapsulation through the runtime helpers) hold unchanged.
  - BFUSE_001 (the opaque Encoder part) moves to `eco.bytes`.
- **The emitter.** BytesFusion's emitter (`BytesFusion/Emit.elm`) changes op names, attributes and the
  cursor type. `eco.bf.read.u8` and `eco.span.read` differ in name only; the endian ops gain a `scalar`
  attribute; and fused encoders end with `eco.span.finish`. Its reification and middle form (`Reify`,
  `LoopIR`) do not change.
- **Tests.** The 93 fixtures in `test/bf-codegen` (91 run under JIT, 2 check rejection messages) are
  the regression suite for the move.
  - Most are rewritten op by op, with their expected output unchanged (as built: 92 translated by a
    script, `test/span-codegen/span_*.mlir`).
  - Three need hand edits: two print the removed `ok`, and one checks `cursor.ptr` (rewritten to check
    the cursor through a write, a read and two requires).
  - The XFAIL `bf_require_negative.mlir` passes once `require` is unsigned, so its XFAIL line goes.
  - New: `span_require_huge` (the 2^32 + 4 truncation), `span_alloc_zero_finish`,
    `span_alloc_large_gc_reads`, `span_finish_after_gc` (builder placement) and four `span_verify_*`
    verifier rejections.
  - One semantic note on the `require` fix: under Elm on JavaScript, `Bytes.Decode.string` with a
    negative length gives `Just ""` (its read loop runs no iteration). eco gives `Nothing`, from both
    the kernel and a fused `string`, as Elm does for `bytes`; that is kept as a recorded divergence
    (`test/eco-divergence/src/DecodeStringNegativeLengthTest.elm`).

  Plans 03–05 add span fixtures over the String, JsArray and list layouts.

## 5. Vectorization

A loop LLVM can vectorize needs a contiguous typed span, a trip count it can compute, no aliasing
stores, and no calls it cannot see through. The span ops provide the first three by construction. The
fourth decides which templates benefit:

- **These vectorize:**
  - search, compare, hash and copy over any span;
  - `String.any`/`all` with a simple predicate;
  - `List.map`/`JsArray.map` over unboxed Int/Float/Char with an arithmetic callback that the lambda set
    resolves to one function, which is then inlined;
  - widening copies such as decoding a span of u8 into a list of Int.
- **These do not:** loops whose callback is unknown or allocates. Their body holds a statepoint, the
  address is recomputed after it, and the loop stays scalar. These templates still gain the one-pass
  build and the removed call boundary, not SIMD.

Whether a callback can collect is decided late, by `EcoGcFreePropagation` (CGEN_072), after the
template has been expanded. The template does not choose a recompute-free form. It always emits the
GC-safe loop, whose rebuild folds away in LLVM when the callee is stamped gc-leaf and, best of all,
inlined (§3.8, option D). So the loops in the first list vectorize without an early verdict.

### 5.1 MLIR's `memref` and `vector` dialects as template options

MLIR's structured dialects (`memref`, `affine`, `linalg`, `tensor`, `vector`) offer loop fusion and
explicit vectorization. They are **not** the representation for span templates:
- **The GC.** A `memref` descriptor holds raw pointers. A descriptor live across a GC point has the
  raw-cursor hazard of §3.1, and RS4GC cannot relocate GC pointers held in struct fields.
- **Opaque bodies.** `affine` and `linalg` transform a loop only when its body's effects are visible.
  A loop with an allocating or indirect callback is opaque to them, the same loops LLVM's vectorizer
  already gives up on.
- **Shape.** Most span loops are not dense and rectangular. Lists are chunk chains, Strings may be
  ropes, and JsArray leaves are at most 32 elements. Many span loops are not structured either:
  `filter` has a data-dependent output size, find-first and `any` exit early, and UTF-16 decoding and
  Bytes decoding have variable steps.
- **Fusion across Elm calls** (`map f` after `map g`) changes the order callbacks run in, which is the
  `Debug` ordering question of §3.6. That decision belongs at the `eco.span` level, where the ops are
  still Elm list and array operations, not in `linalg` over tensors.

Two narrower uses are options a template may take, under these constraints:

1. **`memref` plus `vector` inside regions with no GC point.**
   - **What:** after the last GC point before a loop, the span lowering materializes a `memref` view
     of the span (`memref<?xT, strided<[1], offset: ?>>`) from the base, offset and length. It then
     emits the loop over that view and runs `vector`-dialect patterns or `affine-super-vectorize` on it.
   - **Why it is safe:** the view is used only inside the region. Nothing in the region can collect,
     so the raw pointers in the descriptor stay valid, and no descriptor crosses a statepoint.
   - **Applies to:** loops whose callback is inlined or gc-leaf, over unboxed elements (u8, u16, Int,
     Float, Char). Boxed elements are excluded, since a vector of GC pointers is not something RS4GC
     handles.
   - **Needs an expansion-time verdict.** The template must know at expansion that the region has no
     GC point, which only option A of §3.8 could tell it. Until then this option applies only where
     the region calls nothing generated: bulk ops, and callbacks cloned into the loop by MLIR-level
     inlining.
   - **Relation to plan 01's P0:** it is one possible answer to how addresses are represented between
     GC points.
   - **Precondition:** adopt it only if LLVM's vectorizer measurably misses these loops. Check first
     with vectorizer remarks (`-Rpass-missed=loop-vectorize`) on a release build of the templates. A
     plain counted loop over contiguous typed memory is what LLVM's LoopVectorize and SLP already
     handle well.
2. **`vector` for the bulk ops.**
   - **What:** `eco.span.find`, `compare`, `copy` and CRC hashing lower to inline `vector`-dialect code
     with masked tails, instead of calls to the runtime (`forEachUnitMatch`, `memcmp`, `memcpy`, the
     CRC32C helpers).
   - **What it gains:** the bulk op becomes inlinable and specializable at the call site. A constant
     needle or a known width folds into the loop, and a short span pays no call.
   - **Constraint:** the inline form has to match the runtime's tuned paths before it replaces them.
     Round 2 of the String work found glibc's `memchr` faster than a 16-position SSE2 loop for a
     1-unit needle in a byte haystack, and kept `memchr` for that case. Keep the runtime call for any
     case where the inline form is not at least as fast, measured per op and width on the String and
     Bytes benchmarks.

## 6. What this does not do

- **It does not merge heap layouts.** The main gain of merging would be more no-op conversions
  (String → `List Char`, Bytes → `List Int` as views), which need narrow-element list chunks and touch
  every list reader and the GC scanners. Templates, fusion and vectorization get nothing from a shared
  header. Two existing zero-copy conversions are unaffected:
  - Bytes → ASCII String, already a `StringUtf8View` at 32 bytes or more;
  - ASCII String → Bytes, a view over a `StringUtf8Leaf`.
- **It does not change the GC.** No new tag, no new tracing rule. Builders follow HEAP_BUILDER_001..003
  as today; the only new thing is that compiled code finishes them, as `eco.bf.builder.end` already
  does.
- **It does not remove ropes or chunk chains.** `eco.span.for_each` walks them, and a template that
  needs one span flattens.

A later, separate step could merge `ElmArray` and `ListBacking`. Both are `Header + u32 + pad +
Unboxable[]`, so this is cheap, and it would let `Array.toList` and `List.fromArray` share spans
instead of copying. It is not needed for anything here.

## 7. Risks and open questions

- **Boxed reads across GC points.** A boxed element read through a raw address becomes a GC value. That
  is safe only if the address computation and the load sit between the same pair of statepoints, as
  the list cursor's markers ensure today by expanding before RS4GC. The span ops need the same
  expansion point. (`EcoGCLivenessAudit`, despite its name, checks no liveness; the guards are
  `SpanGCSafety::verify` and EcoPtrIntVerify. For arrays, index cursors and resolved bases, SPAN_004 and
  SPAN_007, made this risk moot: no raw element address exists before lowering.)
- **Builders written by compiled code across collections.** Region mode copies builders at every
  minor collection, so a large builder filled across many minors is copied each time. The segmented
  scheme bounds this to one backing; other templates should do the same, writing at most one bounded
  builder at a time. A Bytes encoder's buffer is sized once and filled in one pass, as today.
- **Cursors across GC points in the new families.** For Bytes, the carried-over analysis rebuilds
  cursors exactly as BFToLLVM does today, so the generated code is unchanged. Plans 03–05 extend it to
  cursors over u16 and 8-byte slots, and to loops whose callbacks may collect. Each extension needs
  GC-pressure fixtures like `bf_cursor_survives_minor_gc`.
- **Undiscovered producers of boxed primitives** (§3.7). Canonical kinds rest on every list producer
  in the kernels, eco/system included. The validate checks at stores and at collection catch the
  producers on tested paths. A producer on an untested path would give a template a wrong element, so
  release code keeps no silent fallback, and the check stays in validate builds.
- **The fold-away baseline relies on LLVM** (§3.8, option D). The rebuild folds only when the
  callee is stamped gc-leaf and LLVM can see that `base` is unchanged across the call: reliably once the
  callee is inlined, not always otherwise. Plan 03 pins the inlined case with an LLVM-IR fixture.
- **Code size.** Two widths for every String template, times every callback specialization, times one
  loop copy per member under entry dispatch. This needs measuring once the first templates land, and
  the member cap for dispatch should come from that measurement.
- **The precision of LSS sets the reach of the fast tiers.** Sets widened to ⊤ by the analysis fall to
  the unknown-callback tier. That tier is still better than the kernel call, but it cannot inline or
  vectorize.
- **Where the specializations are generated.** They could be MLIR template expansion in a pass, as
  `EcoListTemplate` does for `eco.list.map`, or generated by the compiler front end. The pass keeps
  the front end simple and fits the existing pattern.
- **Relation to `ECO_LIST_MAP_EXPAND`, `EcoListCursor` and `EcoListTemplate`.** These are the existing
  list-specific forms of the same ideas. They should be re-expressed on `eco.span` rather than kept
  alongside it.

## 8. Suggested order

1. **The span core over u8, and retiring `eco.bf`** (§4, `plans/eco-span-01-core-and-bf-migration.md`):
   - the cursor type, `cursor`, `length`, `require`, `read`, `write`, `read_scalar`, `write_scalar`,
     `copy`, `extract`, `alloc` and `finish`;
   - the `eco.string.utf8_*` and `eco.bytes.encoder_*` ops;
   - `SpanToLLVM` with the carried-over GC-safety analysis.

   Switch the BytesFusion emitter over and rewrite the bf-codegen fixtures, keeping the Bytes E2E tests
   and benchmarks green. Then delete `EcoBFOps.td` and `BFToLLVM`.

   **1b. Canonical kinds** (§3.7, `plans/eco-span-02-canonical-kinds.md`): checked unboxed element
   kinds in lists, typed adapters for polymorphic kernel function values, and removal of the runtime's
   tolerance for boxed primitives. This is independent of step 1 and required before step 4.
2. **`eco.span.view` and `load`** over the other families' tags in §1, with fixtures over every tag,
   as plans 03 and 04 first need them.
3. **`eco.span.for_each`**, then the first String templates (`foldl`, `any`, `all`, `contains`).
4. **JsArray `map`/`foldl` and the segmented `List.map`, with the shared callback description of
   §3.6.** First the single-member and unknown-callback tiers, which reuse the existing `$cap` stamps and
   the `DirectCall` logic. Cursor rebuilds around callbacks are plain arithmetic that folds away when
   the callee is gc-leaf (§3.8, option D). Measure vectorized versus scalar bodies on the benchmark
   suite's list and array workloads. Run the early GC-freedom analysis in census mode (§3.8, option A)
   to measure its gap to the late stamps.
5. **Multi-member entry dispatch**, then MLIR-level inlining of callbacks. Measure how many template
   sites each one reaches before building it.

## Related documents

- [fused-bytes-compilation.md](fused-bytes-compilation.md): the original Bytes fusion design.
- [theory/compiler/bytes-fusion.md](theory/compiler/bytes-fusion.md): Bytes fusion as implemented.
- [theory/runtime/data-structures.md](theory/runtime/data-structures.md): the String, List and Bytes
  forms.
- [theory/compiler/lambda-set-specialization.md](theory/compiler/lambda-set-specialization.md): the
  lambda sets that choose a template's call form.
- [kernel-retirement-survey.md](kernel-retirement-survey.md): the templates that build on this.
- `plans/list-map-mlir-template.md`: `eco.list.map` and the licence analysis that a foldr-order template
  removes.
