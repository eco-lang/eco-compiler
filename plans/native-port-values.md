---
status: partial
updated: 2026-12-08
remaining: "steps 0-9 implemented; full gate and ECO_HEAP_VALIDATE gate GREEN 2026-12-08 (after three fixes, see the gate record); decision 10's JS conventions not yet confirmed with the user; Windows: the transition frame and the embedding library's eco_flags_type are uncompiled/unverified there; the Docker smoke stage was edited but not run"
---

# Native port values: typed values over ports and flags, JSON text retired

Native ports and flags stop carrying JSON text. A host reads an outgoing value in place through a cursor, keeps it
as an owned snapshot when it needs it after the callback, and makes incoming values and flags with a builder. A
snapshot is a graph of objects in the heap's own layout, held in *snapshot space*, a reservation outside the
collected heap. The eco thread copies a snapshot into the heap in one pass. Every type Elm allows on a port is
carried, plus `Bytes` at any depth. On native, so are `Char`, `Dict`, `Set`, custom types and `Dynamic`. The JSON
text path is deleted: `eco_port_send`, `eco_port_subscribe`, the payload schemas, `__eco_flags_schema`, and
`eco_json_check_payload`/`eco_json_run_on_utf8`/`eco_json_encode_utf8` as port and flags entry points. So is the
interim bytes-port channel (PORT_008). A port whose payload type is `Bytes` keeps its zero- and one-copy paths
(lent send, emit) as fast paths of the one value channel.

Builds on plans/dynamic.md (TypeGraph walker, `dyn::Builder`, type metadata) and
plans/json-value-native-representation.md (one `Json.Value` form, `JsonMapping`). **Prerequisite:** the full gate
and the `ECO_HEAP_VALIDATE` gate those two plans still owe, run on the user's go before step 1. This plan relies on
their claims: every type id names a table entry, and the builder makes the Wrapper, Nullable and Tagged forms.

Read before starting:
- design_docs/invariants.csv: PORT_001-011, HEAP_010, HEAP_036, HEAP_044, HEAP_046, HEAP_074, HEAP_081, HEAP_083,
  HEAP_086, HEAP_088, HEAP_090, HEAP_092, MONO_032, ECOT_001, CGEN_035, CGEN_099, CGEN_100.
- plans/native-bytes-ports.md and plans/native-bytes-ports-2.md (the mechanism generalized here).
- The runtime: `runtime/src/allocator/{PermanentSpace.cpp,HeapChildWalk.hpp,TypeGraph.hpp,DynamicBuilder.hpp,
  ElmCoreContainers.hpp,JsonMapping.hpp,LargeObjectSpace.hpp,RootedSlots.hpp}`,
  `runtime/src/platform/{PortRuntime.hpp,PortRuntime.cpp,PlatformRuntime.cpp}`,
  `runtime/include/eco/eco_embed.{h,hpp}`, `runtime/src/embed/eco_embed.cpp`, docs/embedding.md.
- test/tla/README.md, "The canary": steps 1 and 2 add concurrency lines to allocator files.

Line numbers are as of 2026-12-07. Re-find each by the function named next to it.

## What it achieves

- **Outgoing.** The program runs no encoder and the host parses no text. A subscriber reads the Elm value where it
  lies, Strings and Bytes included, with no copy.
- **Incoming.** Inside an outgoing callback, a direct builder writes the value straight into the Elm heap as the
  host builds it, with no intermediate copy; its allocations may collect, safely (step 8). Anywhere else, the
  value costs one copy into snapshot memory, made by the host as it builds, and one copy into the heap. Today
  there are four passes: the host's `JSON.stringify` or `sprintf`, the schema check's parse, the decoder's parse,
  and the decode. A whole-`Bytes` payload keeps today's single copy (lent) or zero copies (emit inside a callback).
- **Checking.** An incoming value or flags value is checked against the program's type graph on the host thread,
  as it is built. A bad value is refused by the call that made it, which is PORT_009's guarantee without a
  schema language.
- **Types.** `Bytes` may sit anywhere in a payload or in flags. `NativeBytesInPort` and `NativeBytesInFlags` go
  away. On native, `Char`, `Dict`, `Set`, custom types (opaque package types included) and `Dynamic` cross
  ports and flags.
- **Sharing.** It is preserved: a DAG crosses as a DAG in both directions, so `(x, x)` nested `n` deep costs
  `O(n)`, not `O(2^n)`.
- **Forwarding.** An owned value from an outgoing port can be sent to an incoming port of the same type without
  being rebuilt: the host hands over the snapshot, and the drain copies it into the heap once. Inside a delivery,
  a direct build can include parts of the payload by sharing them, with no copy at all (`eco_put_value`).
- **Hosts.** The Node addon converts between JS values and Elm values directly, with no JSON.

## Decisions

Taken with the user, 2026-12-07:

1. Native ports and flags take Elm's port types plus `Bytes` anywhere, `Char`, `Dict`, `Set`, custom types and
   `Dynamic`. JS keeps today's set: Elm's, plus `Bytes`.
2. The Node addon is ported, not dropped.
3. Sharing is preserved in snapshots, in both directions.
4. Version 1 is the generic cursor and builder only, with no per-port generated bindings.
5. The JSON text mechanism is retired entirely, for ports and for flags.

Reworked with the user, 2026-12-07:

6. Inside an outgoing callback, a host may build straight into the Elm heap with a **direct builder**, and the
   builder's allocations may collect. Two mechanisms make that safe (step 8):
   - a **transition frame**: the collector's stack walk starts below the host's frames instead of walking
     through them;
   - **epoch-checked cursors**: a read through a cursor taken before a collection is refused, never wrong.

   Only direct-builder calls may collect. Every other call made inside a callback stays non-collecting,
   `eco_port_emit` included. Snapshots remain the way to build off the eco thread; the drain materializes them
   outside callbacks (and a direct build materializes an owned value it is given). The direct builder and the
   snapshot builder share one API (see "Two builders, one API").

Taken in the adversarial review, 2026-12-07 (see the review log; the user may overturn any):
7. Snapshots never point into the heap and never borrow host memory. `Bytes` given to a builder are copied into
   snapshot memory (`put_bytes`) or written there by a fill (`put_bytes_fill`). The lent path
   (`eco_port_send_buffer` with a release function) exists only for a payload that is a whole `Bytes`.
8. A builder never references another snapshot. `eco_port_send_value` takes an owned value as it is: forwarding
   is the no-copy case. `eco_put_value` copies a sub-value, keeping sharing within the build.
9. Test hosts keep writing flags and payloads as JSON text in their own sources (`-- FLAGS:`, `StressFlags`,
   `ECO_AOT_FLAGS_JSON`). A test-only, header-only driver (step 3.6) turns that text into builder calls over the
   public API. The runtime has no JSON entry point.
10. Conventions for the native-only types in host languages are proposals, confirmed at step 6. In JS (the Node
    addon):
    - a custom value is `{ $: "Ctor", a: [args] }`;
    - `Char` is a one-code-point string;
    - `Dict` is a `Map`;
    - `Set` is a `Set` (an Array is also accepted in);
    - `Dynamic` is `{ type: "<printed type>", value }`, where the printed type is `eco_type_print`'s text (for
      example `"List Int"`) and is looked up with `eco_type_lookup`.

    The test JSON driver (step 3.6) uses the same conventions, except that `Dict` is an array of `[key, value]`
    pairs and `Set` an array, since JSON has neither.

## The design

### Four ways a host holds a value

| Form | Objects live in | Valid | Threads |
|---|---|---|---|
| Borrowed | the live Elm heap | during the delivery that received it, until a collection (epoch-checked) | the eco thread, inside that delivery |
| Owned (`eco_owned_value`) | snapshot space | until the last reference is dropped | any; immutable |
| Snapshot builder (`eco_builder`) | snapshot space, being written | until finished or freed | one thread at a time |
| Direct builder (`eco_builder`) | the live Elm heap, being written | until sent, freed, or its delivery returns | the eco thread, inside that delivery |

`eco_value` is one cursor type for both borrowed and owned values. The reading code is the same, because a
snapshot is heap-layout objects at real addresses below `HPOINTER_ADDRESS_LIMIT`.

A *delivery* is the runtime calling a subscriber with an outgoing payload, on the eco thread. A *subscribe-time
flush* (payloads buffered before the port's first subscriber) is not a delivery: it runs on the subscribing thread
and hands owned values. In a flush callback, `eco_builder_new_direct` gives a spent builder
(`ECO_BUILD_NOT_IN_CALLBACK`), `eco_callback_payload` and `eco_value_pin` fail, and snapshot builders work as
anywhere. Hosts that want one code path for both use a snapshot builder.

Why borrowed values are safe. A delivery runs inside `HostCallbackScope`, which contains a `NoCollectScope`
(PortRuntime.cpp:126-137, HEAP_083), so nothing collects. The exception is a direct-builder call (step 8), which
lifts the ban for its own duration. Every other allocation inside a delivery goes through
`allocateFast`/`tryAlloc*NoCollect`, which bump the nursery and never move an object.

So a borrowed cursor stays valid for the whole delivery until the host makes a direct-builder call. After that
call it may be stale, the epoch check refuses it, and the host takes a fresh one (below). These also run host code
on the eco thread outside any delivery, and allocate nothing on the heap, so they need no scope: sink `destroy`
functions, lent-buffer `release` functions, the idle hook.

### Collections inside callbacks (step 8)

A direct builder allocates in the heap, and an allocation may collect. Two things go wrong when a collection runs
while host code is on the stack. One mechanism answers each, and a third rule keeps collections out of the places
where neither helps.

**1. The stack walk.** The collector finds compiled Elm code's roots by unwinding the eco thread's stack from where
the collection started. It does this in `ThreadLocalHeap::collectStackRootsFromStackMap` (ThreadLocalHeap.cpp
:1422-1511), whose three callers are the minor (:815), the major (:918) and the mark-cycle start (:1139). The
parallel, region and semi-space minors, and the validate-build trace, all reuse its `stack_map_roots_`.

Inside a delivery the stack is: collector, runtime (the builder call), *host frames*, the delivery's runtime
frames, the port manager, compiled Elm frames. A host frame without unwind information (cgo, JNI, JIT thunks,
code built without unwind tables) stops the walk silently. The Elm frames below it are then never scanned, and
their pointers are not updated when objects move. That is HEAP_083's reason.

**Answer: a transition frame.**
- Every delivery calls its subscriber through one `noinline` trampoline, `PortRuntime::callHostWithBoundary`,
  with no tail call.
- The trampoline captures a stack context *in its own frame* with a new
  `ECO_ALWAYS_INLINE StackUnwind::captureHere(Context&)`. That is `unw_getcontext` on POSIX and
  `RtlCaptureContext` on Windows, both of which record their caller's registers.
- The trampoline's frame stays live for the whole delivery, so the context stays valid while host frames
  overwrite the stack below it.
- Today's `StackUnwind::Context` captures inside its out-of-line constructor (StackUnwind.cpp:114-115, :51-52).
  Its snapshot therefore belongs to a frame that has already returned. The collector's own walk
  (ThreadLocalHeap.cpp:1444-1445) works only because the next calls happen to come from the same function at the
  same depth. A boundary captured that way would point into stack the host overwrites, so step 8.1 replaces the
  capture for both uses.
- The outermost trampoline on the eco thread records its context in `ThreadLocalHeap::host_boundary_`. Nested
  host calls never move it: the Elm frames are all below the outermost one.
- While a boundary is set, `collectStackRootsFromStackMap` starts its walk from the boundary context instead of
  capturing its own. The choice is made inside that function, so its three callers do not change.

Skipping the frames above the boundary loses no roots:
- Stack-map roots exist only in compiled Elm frames, and no Elm code runs inside a delivery. A validate-build
  assertion in `eco_apply_closure*` and `Scheduler::callClosure*` checks that none starts while a boundary is set.
- Explicit roots (`RootedSlots`, `StackRootGuard`, the root1 stack) live in thread-local arrays, scanned whether or
  not the walk reaches their frames.
- The walk reads only `Indirect` stack-map locations (ThreadLocalHeap.cpp:1459), relative to frames that are
  still live. No GC values are kept in callee-saved registers (neither `max-registers-for-gc-values` nor
  `fixup-allow-gcptr-in-csr` is used anywhere).

**2. Stale pointers.** After a collection, every address the host read before it may be stale: cursors, Bytes
spans, String segments.

**Answer: epoch-checked cursors.**
- `ThreadLocalHeap::gc_epoch_` (u64, a plain field, eco thread only) increases in `PauseEndHook`'s constructor
  (ThreadLocalHeap.cpp:730-751). Every pause enters it: minor, major, shrink, region tenure joins, major zaps,
  cycle steps and handoffs. The test heap reset bumps it too.
- Nothing moves or frees a live object outside a pause:
  - old-generation compaction runs only from unit tests (OldGenSpace.hpp:239);
  - tenure jobs copy concurrently, but the mutator keeps using the young copy until the next pause;
  - concurrent markers and sweepers only mark, or free objects that are already dead.
- A borrowed `eco_value` records the epoch and the delivery's id. The trampoline assigns the id; nested host calls
  keep the outer id.
- Every read and every `eco_iter_next` checks three things: the eco thread, the same delivery id among the active
  ones, and the same epoch. A mismatch is refused:
  - the read returns its failure value;
  - `eco_value_status` gives `ECO_VALUE_EXPIRED` or `ECO_VALUE_STALE`, and `eco_last_error` names the problem;
  - in C++ it throws `eco::ExpiredValue` or `eco::StaleValue`.
- Owned cursors carry no epoch and are never refused.
- The checks are always on. They cost a few compares next to a type-graph lookup, so there is no opt-out.

After a collection the host gets fresh cursors in one of three ways:
- `eco_callback_payload(&v)` gives the payload again. The delivery keeps it in its handle table, so it is always
  current.
- `eco_value_pin(&v, &h)` stores a cursor's slot, with its slot kind, in the delivery's handle table.
  `eco_handle_value(h, &v)` later gives a fresh cursor at it.
  - The table is an `alloc::RootedElems`, so unboxed Int, Float and Char slots are kept and never scanned as
    pointers.
  - The trampoline makes it before calling the host and drops it after, so its record is strictly LIFO.
  - It grows as needed and is freed when the delivery returns.
  - A cursor at a synthetic `Json.Value` node, one with no heap word of its own, cannot be pinned
    (`ECO_VALUE_NOT_PINNABLE`): pin the `Json.Value` and navigate again.
- Navigate again from either of those.

**The rule for raw pointers.** An epoch check cannot catch a raw pointer the host already holds: a span from
`eco_value_bytes`, a segment from `eco_value_string_segments`. Such a pointer is valid until the host's next
direct-builder call. Two direct-builder calls read a source while writing, and are safe by construction:
- `eco_put_value` with a borrowed source pushes the source's heap word onto the builder's rooted stack and
  shares it. It copies nothing: a young object may point at an older one, and this collector has no write
  barrier (HeapHelpers.hpp:28-35).
- `eco_put_bytes_fill_from` (new) pushes the source, allocates the destination, then resolves the source again
  and gives the fill valid views of both. That is how a host transforms payload bytes into a new value with no
  intermediate copy.

**3. Where collection stays forbidden.** A collection is allowed only in a direct-builder call made directly from
a delivery's own code. `AllowCollectScope` (step 8.4) refuses, with a builder error (`ECO_BUILD_IN_FILL` or
`ECO_BUILD_NOT_IN_CALLBACK`) rather than an abort, unless all of these hold:
1. a boundary is set;
2. `no_collect_depth_` equals the depth the innermost delivery's trampoline recorded, so the call is not nested in
   any other no-collect scope;
3. no fill or segment callback is running (`t_inFill`, now also set around `eco_value_string_segments` callbacks
   and builder fills);
4. the thread is the heap's owner.

This keeps collections out of two places:
- `eco_port_emit`'s fill, whose runtime frame holds the new Bytes as an unrooted HPointer and raw `u8*`
  (PortRuntime.cpp:830-845);
- a builder's own fills, whose destination a collection would move.

A subscribe-time flush is not a delivery, so condition 2 fails there too.

### Snapshot space

`runtime/src/allocator/SnapshotSpace.{hpp,cpp}`, namespace `Elm`.

**The reservation.** It mirrors permanent space: one reservation made with
`platform::reserveAddressSpaceBelow(kSnapshotReserve, HPOINTER_ADDRESS_LIMIT)`, with `kSnapshotReserve` set to
64 GiB. That fits easily: below 2^43 there is only the heap (24 GiB by default) and permanent space (8 GiB). The
reservation probes 1 TB-aligned bases, and 64 GB steps under TSan. Commit with `platform::commitAt`; give memory
back with `platform::decommit`/`discardPages`. `contains(p)` is a range test against the reservation, with no
lock.

**The allocator.** It has three tiers, all under one `std::mutex`:
- **Small.** A snapshot whose objects total under 2 KiB bump-allocates in a shared 64 KiB chunk. The chunk keeps
  an atomic live count and is freed when it is closed and the count reaches zero.
- **Runs.** A larger snapshot owns a list of granule runs from a `LargeObjectSpace` (4 MiB blocks, so 4 KiB
  granules; `init`, `addBlock`, `tryAllocate`, `free`). A builder grows by taking more runs.
- **Huge.** An object over 4 MiB (a large body) gets its own page run from a coalescing free map
  (`std::map` by address). It is decommitted when freed.

Register a fork hook with `gc::registerForkLayer`, as Allocator.cpp:215-218 does.

**`struct Snapshot`** (internal; `eco_owned_value` is it):
- `std::atomic<uint32_t> refs`;
- the chunk or run list;
- `const EcoTypeGraph* graph`;
- `uint32_t typeId`;
- the root as a `tg::Slot` (word, slot kind, type), because a root can be an unboxed Int, Float or Char;
- `std::vector<uint32_t> postOrder`, the offsets of its objects, children before parents;
- `size_t heapBytes`, the footprint once materialized.

**Rules** (new row HEAP_095, "SNAPSHOT SPACE"):
- A snapshot object points only at objects of the same snapshot, at permanent objects, or at embedded constants.
  It never points into the heap, and nothing in the heap points into snapshot space.
- No code changes a snapshot object's structure after the snapshot is published. Hash-slot fills are the
  exception HEAP_036 already makes for permanent space: content-determined, relaxed-atomic fills of a String's or
  Hashed view's hash slot (`rawFill`, `viewHash`/`fillSlots`; HEAP_088/090) are allowed, because the value hash
  mixes in no addresses (ValueHash.cpp:470-510). The cursor itself never hashes.

**Validate-build changes.** These must exist before any snapshot test runs in the validate build:
- `Allocator::resolve` (Allocator.cpp:1159-1166) and `Allocator::wrap` (:1185) also accept
  `SnapshotSpace::instance().contains(obj)`. Under `ECO_HEAP_VALIDATE` every `resolveFast` calls `resolve`, so
  without this every snapshot read aborts.
- Under `ECO_HEAP_VALIDATE`, the region and parallel minor scans (NurseryRegion.cpp:543,
  NurseryParallel.cpp:342) and `NurserySpace::evacuate` (NurserySpace.cpp:1147-1160) abort on a child in
  snapshot space, instead of skipping it as a foreign address.
- `runtime/src/allocator/SnapshotSpace.cpp` joins the allow-list in `test/scripts/check-large-body-access.sh`
  (:18-26).

### Retain: heap value to snapshot

`Elm::snapshot::retain(tg::Slot root) -> Snapshot*`. It runs on the eco thread: inside a delivery
(`eco_value_retain`), or in the outgoing evaluator's buffering path. In both, nothing
collects and nothing needs rooting. It allocates no heap memory.

Generalize `eco_caf_promote`'s walk (PermanentSpace.cpp) into a template shared by both:
`copyGraph<Dst, Policy>(uint64_t rootBits, Dst&, Policy)`. Retain's policy differs from CAF promotion in four
ways:

1. **Post-order.** Phase 1 records objects in true post-order (an explicit stack, because a list's depth equals
   its length, plus a visited set), not the DFS pre-order `eco_caf_promote` uses. Reversed pre-order is not a
   topological order of a DAG.
2. **Large headers are copied, not refused.** A `LargeStringHeader`'s or `LargeByteHeader`'s `body` is never
   visited as a child: HeapChildWalk.hpp:155-160 visits it, and HEAP_081 forbids resolving a body.
   - Read the body with `largeBodyAddr`. Its payload is `header.size × 2` bytes for a String or `× 1` for Bytes,
     after `kLargeBodyPayloadOffset`, rounded up to 8.
   - Copy the body into snapshot memory, then set the copy's `body` to the new address.
   - Large headers are why CAF promotion refuses today (PermanentSpace.cpp:127-133). CAF promotion keeps
     refusing them; only the policy differs.
3. **Declined objects.** Retain declines `Process`, `Closure` and `Task` objects. A `Dynamic` payload can hold a
   function, since `Dynamic.from` accepts one. Retain then returns null, with `eco_last_error` "the value holds a
   function".
4. **The destination is snapshot memory** (`Dst` = a snapshot writer).

Phase 2:
- Allocate and memcpy `getObjectSize(o)` bytes per object, in post-order, recording a map from heap address to
  copy.
- Rewrite every boxed child slot that points into the heap with `retarget(slot, map[addr])`. `retarget` keeps
  the tag bits and `VIEW_BIT` (`WORD_KEEP_MASK`).
- Slots holding embedded constants, null-cons words or permanent addresses stay as they are.
  `eco_caf_promote` already skips non-heap targets (PermanentSpace.cpp:139-141, 177-179).

The header word is copied as it is. Materialize rewrites the collector's bits, and snapshot readers never look at
them.

Retain of an owned value adds a reference and copies nothing.

Footprint note: slices, UTF-8 views, `ByteBufferSlice` and `ConsChunk` drag in their whole base or backing (a
`ListBacking` copies its full capacity). That is correct. Flattening small slices of large bases is a later
optimization, not part of version 1.

### Materialize: snapshot to heap

`Elm::snapshot::materialize(const Snapshot&) -> tg::Slot`. It runs on the eco thread, in
`PortRuntime::drainPendingSends` or `PlatformRuntime::initWorker`, or inside a direct-builder call
(`eco_put_value` with an owned source, under its `AllowCollectScope`). Never anywhere else inside a delivery. It
may collect.

1. `alloc::RootedSlots roots(objectCount)`: one root record, which `check-root-bounded.py` accepts. Make a hash
   map from snapshot address to index.
2. For each object in `postOrder`:
   - **Large String or Bytes header:** allocate with `Allocator::allocLargeString(chars, n)` or
     `allocLargeByteBuffer(nullptr, n, /*blank=*/true)`, then copy the body in. Both allocate the header before
     the body and retry on their own. Then copy `hashSlot`.
   - **Any other object:** `p = allocateFast(sz)`. Fall back to `Allocator::allocate(sz, tag)`, which may
     collect.
   - **Header:**
     - Never memcpy the header.
     - From the freshly allocated header, keep colour, pin and age, and set the builder bit to 0. Nursery
       objects get colour 0; young-large-space objects get the minor colour that `allocateYoungLarge` gives.
     - From the source, copy tag, size, `unboxed` and the refcount bits (`kHashSlotFlag` and the census bits).
     - Write the result with one 8-byte store.
   - **Payload:** memcpy everything after the header word.
   - **Child slots:** `visitHeapChildren` on the copy (large headers excluded). Each slot that points into
     snapshot space becomes `retarget(slot, Allocator::resolveFast(roots[index]))`.
   - `roots.push(wrap(p))`.
3. The result is the root slot, with its word remapped through `roots`. An unboxed root (Int, Float, Char) is
   returned as it is, and the drain boxes it by slot kind (PortRuntime.cpp:684-692 today).

Why this is sound:
- Every child exists before its parent is created, so every pointer goes from younger to older and no write
  barrier is needed (P1).
- No collection runs between allocating an object and finishing it.
- A collection only moves finished objects whose words are in `roots`. That covers minor moves and the HEAP_074
  major zap.

Under `ECO_HEAP_VALIDATE`, walk every new object afterwards, abort if any child is in snapshot space, and run
`validateInNurserySafe` on it.

### The builder

`dyn::Builder` (DynamicBuilder.hpp/.cpp) becomes `dyn::BasicBuilder<Store>`. Keep
`using Builder = BasicBuilder<HeapStore>;` so its one user, `elm-kernel-cpp/src/json/JsonExports.cpp:1328`
(licence-pinned), needs no change. The `alloc::` helpers stay as they are.

The *tree-shaping algorithms* in ElmCoreContainers.hpp are templated on `Store`: `buildElmArray` (the Array
tree), `dictFromSorted` (the red-black tree) and `compareComparable`'s callers. They create nodes only through
`Store` operations (`jsArray`, `custom`). Today `buildElmArray` calls the concrete `jsArrayOfElems`/
`jsArrayOfSlots` (ElmCoreContainers.hpp:47, 62, 78), so templating the outer function alone would not work.

**`Store` concept.** About ten operations; each store implements every one:
- `Stack`: `RootedElems` in `HeapStore`; plain `std::vector`s in `SnapshotStore`. A `RootedSlots` can be made only
  on the eco thread (`eco_tl_root_sp`, RootSet.hpp:82,145-156), and range records are strictly LIFO, so a host
  builder cannot hold one.
- `box(u, kind)`;
- `string(utf16 or utf8, n)`;
- `bytes(n) -> u8*`, writable;
- `list(elems, kinds)`;
- `jsArray(elems, start, n, kind)`;
- `custom(ctor, vals, kinds)`, `record(vals, kinds)`, `tuple(vals, mask)`;
- `jsonForm(...)`, for the `Json.Value` node forms of JsonValue.hpp;
- `dynamic(typeId, payload)`.

`HeapStore` maps these to today's calls: `listFromUnboxables`, `jsArrayOfElems`/`jsArrayOfSlots`, `custom`,
`custom1`, `record`, `tuple2`/`tuple3`, `boxElement`, `json::buildArrayForm`/`buildObjectForm`/`makeView`,
`dyn::makeDynamic`.

`SnapshotStore` writes the same object layouts into snapshot memory:
- plain `Cons` cells (readers accept both list forms);
- a flat `ElmString` of UTF-16 units, or a `LargeStringHeader` plus body at or above the heap's large-String
  threshold (the one `allocString` uses);
- a `ByteBuffer`, or a `LargeByteHeader` plus body at the large-Bytes threshold.

It keeps `postOrder` as it goes, since the builder is bottom-up.

**Expected-type tracker.** New, in the shared front end. Today's builder takes constructor and tuple slot kinds
from whatever was pushed, accepts `putString`/`putValue`/`putBool`/`putUnit` in any boxed position, and never
compares a nested `begin*` type id with the field's type (`end()`, `push()`). A host could then put an unboxed Int
into a boxed field. To prevent that, each frame knows the type of the value it expects next:
- a record field (`eco_field` selects it);
- a constructor argument (`ctorFieldType`);
- a tuple element;
- a list or array element;
- a dict key, then value;
- a set element;
- the payload of `Just`;
- the payload of a `Dynamic` (the type given to `begin_dynamic`).

Every `put*`/`begin*` checks against the expected type first and refuses with a reason if it does not fit.
Nothing is written after a refusal; the builder is spent. The same checks apply to `HeapStore`, so Json.Auto
gains them for free. Its tests must stay green.

Further rules:
- A type with no constructors (`Never`) is refused.
- `eco_put_value(src)` requires `src`'s recorded type to equal the expected type. It copies the source graph into
  the builder's snapshot with a per-build forwarding map, so sharing survives within the build. It uses the
  retain walk with a snapshot or heap source.
- Dict keys are sorted with `compareComparable` on snapshot words. That works, read-only, once the validate
  asserts accept snapshot addresses.

**Two builders, one API.** The snapshot builder and the direct builder are the same `BasicBuilder` front end
(calls, expected-type tracker, errors) over different stores:
- `SnapshotStore` (plain vectors, snapshot memory);
- `DirectStore`: `HeapStore`'s allocation calls over a `ScannedStack`. That is two parallel vectors, the
  `uint64_t` words and their 2-bit slot kinds, which the port root scanner visits at every collection, kind-0
  words only, so unboxed Int, Float and Char bits are never read as pointers.

A `RootedElems` would break LIFO when a host frees two builders out of order; a scanned stack does not.

The `alloc::` helpers have two rooting contracts:
- **Values taken by copy, rooted inside the helper.** The values must be current at the call: `tuple2`/`tuple3`
  (HeapHelpers.hpp:1274, 1290), `custom1` (:1407), `custom`/`record` (:1374, :1450), `dyn::makeDynamic`
  (DynamicHeap.hpp:38), `json::makeView` (JsonMapping.cpp:82), `boxElement` (:1942).
- **Elements read again from the caller's rooted container after each allocation:** `listFromUnboxables(const
  RootedElems&)` (:1212), `jsArrayOfElems`/`jsArrayOfSlots`, `buildElmArray`, `dictFromSorted`,
  `json::buildArrayForm`/`buildObjectForm(RootedSlots&)` (JsonMapping.cpp:55, 71).

So `DirectStore` builds each node in four moves:
1. copy the frame's slice of the `ScannedStack` into a local `RootedElems`/`RootedSlots`, which is LIFO-safe
   because it lives only for the call;
2. call the helper;
3. truncate the `ScannedStack` slice;
4. push the result.

It never holds a reference into the `ScannedStack` across an allocation.

So every `eco_put_*`, `eco_begin_*`, `eco_field`, `eco_end` and `eco_json_*` call is the same. Code written against
`eco_builder*` (or `eco::Builder&`) builds into either. Only these differ:

| | Snapshot builder | Direct builder |
|---|---|---|
| Made by | `eco_builder_new(type)`, `eco_builder_for_port(port)` | `eco_builder_new_direct(port)` |
| Where | any thread, any time | the eco thread, inside a delivery (elsewhere it is made spent: `ECO_BUILD_NOT_IN_CALLBACK`) |
| Finished by | `eco_builder_finish` → an owned value, or `eco_port_send_builder` | `eco_port_send_builder` to its own port only; `eco_builder_finish` returns NULL (`ECO_BUILD_DIRECT_FINISH`) |
| May collect | never | on any call that allocates, unless inside a fill (refused: `ECO_BUILD_IN_FILL`) |
| Expires | never | when its delivery returns (`ECO_BUILD_EXPIRED`) |
| `eco_put_value` of a borrowed sub-value | copies it into the snapshot | shares it: no copy |
| Copies to reach Elm | 1 at drain (after the host's write into snapshot memory) | 0 |

**Errors** read like Elm's JSON decoder errors and carry a path, for example
`Expecting an INT at _.items[3].count`, `Expecting an INT at _.Rejected[0]` (a constructor's arguments by
position) or `Expecting an OBJECT with a field named \`name\``. Paths always start at `_`, the payload. A host-side driver
(the test JSON driver, the Node addon) adds the header and the rendered source value. That is how the parity
texts below are produced.

### Whole-`Bytes` ports

A port whose payload type is `Bytes` is an ordinary value port. It also keeps today's fast paths, tested by
`eco_port_kind`/`eco_port_type` (`eco_type_kind(t) == ECO_BYTES`), not by a separate kind:
- `eco_port_send_buffer(port, data, n, release, ctx)`: lent, copied once into the heap at drain, released on the
  eco thread. This is PORT_008's contract, kept.
- `eco_port_emit(port, capacity, fill, user)`: direct heap write inside an outgoing callback, otherwise the
  off-heap path (PortRuntime.cpp:846-917, PORT_010), kept.
- Outgoing: `eco_value_bytes` on the root cursor is the zero-copy view.

`eco_borrowed_bytes`, `eco_owned_bytes` and the bytes subscribe functions are deleted, because a value callback
plus `eco_value_bytes`/`eco_value_retain` covers them.

### Flags

The program's flags type id is registered at startup (the codegen section below). Flags are a snapshot of that
type.

| Given | Flags type | Result |
|---|---|---|
| NULL | `()` | `()` |
| NULL | `Maybe a` | `Nothing` |
| NULL | `Json.Value` | JSON `null` |
| NULL | any other | refused: "Problem with the flags given to your Elm program on initialization." |
| anything | `()` | accepted and ignored (today's `succeed ()`) |
| anything | none (eco/system `Environment`; `eco_flags_type()` is `ECO_TYPE_NONE`) | accepted and ignored, as the JSON was before |
| a value of the flags type | any | accepted |
| a value of another type | any other | refused, with the same text |

eco/system `Environment` flags are not host flags. `System.environmentDecoder` is a `Json.Decode.Decoder`
(system-kernel-cpp/src/System.elm:296), and decoding it is the last use of `eco_json_run_on_utf8`
(PlatformRuntime.cpp:741). It gets a native twin, `System.environmentInit : () -> Environment` (unexposed, same
module), which EntryPrep references on native. The generated preamble registers it with a new kernel,
`Elm_Kernel_Platform_registerFlagsInit(thunk)`, and `initWorker` calls it with `()`. The JS path keeps
`environmentDecoder`.

**Before start (embedding).** `eco_app_start` must refuse bad flags before anything starts, so the host must be
able to build them before the eco thread exists. The type graph is registered only by `__eco_init_globals`, on the
eco thread (eco_embed.cpp:224), so codegen emits a strong, always-present constant:

```c
struct EcoProgramInfo { const EcoTypeGraph* graph; uint32_t flags_type; uint32_t reserved; };
extern const EcoProgramInfo __eco_program_info;   // lowered from @main's eco.flags_type
```

`eco_embed.cpp` references `__eco_program_info` strongly. It is linked only with AOT programs, as its reference to
`eco_main` already shows, so this works on every OS, unlike the weak `__eco_flags_schema` (eco_embed.cpp:73-86).
`eco_flags_type()` and the `eco_type_*` functions call `ensureGraph()`, which sets `tg::g_graph` from
`__eco_program_info.graph` on first use. `tg::g_graph` becomes `std::atomic<const EcoTypeGraph*>`
(TypeGraph.cpp:18,140-142; acquire/release), because host threads now read it. That is a concurrency line:
add the census pin (test/tla/README.md, "The canary").

Under JIT, the test harness cannot see program constants. `PlatformRuntime` therefore takes a *flags producer*,
`setFlagsProducer(fn, user)`, called by `initWorker` with the flags type id once the program has registered it. It
returns an owned value or null. The JIT harness and `aot_e2e_main.cpp` use it with the test JSON driver.

### Port types before start

Ports register when `@__eco_register_ports` runs inside `eco_main`. Before that, `eco_port_type` returns
`ECO_TYPE_NONE`, and `eco_port_kind` returns `ECO_PORT_UNREGISTERED`. Sends are refused, as today. Version 1 does
not emit a static port table.

### Host-value conversion rules (the test JSON driver and the Node addon)

Both drivers turn a dynamic host value into builder calls by the expected type. Both reproduce today's JSON
behaviour exactly for Elm's types, so existing tests and the `embed_host.js` parity transcripts keep their
results:

- **Int:** an integer, or an integral float within the i64 range.
- **Float:** any number; a non-finite number is refused.
- **Bool, String:** as themselves.
- **Unit:** anything (`succeed ()`).
- **Maybe:** `null` is `Nothing`, anything else is `Just`. So `Maybe (Maybe a)` cannot express `Just Nothing`,
  as in JS.
- **List, Array:** an array.
- **Tuple:** an array of at least its arity; extra elements are ignored.
- **Record:** an object with every field; extra fields are ignored.
- **`Json.Value`:** the value as `JSON.stringify` would see it. Apply `toJSON`, skip `undefined`, turn
  non-finite numbers into `null`, and throw on BigInt.
- **Bytes:** `Uint8Array`, `ArrayBuffer` or `DataView` (Node); a base-less refusal in the JSON driver, since
  JSON cannot carry Bytes.

Error text: each driver composes `Trying to send an unexpected type of value through port \`X\`:` (ports) or
`Problem with the flags given to your Elm program on initialization.` (flags), then the problem with the given
value, the value rendered as the JS backend renders it (4-space JSON), and the builder's `Expecting ...` line.
Copy the exact wording from today's `eco_json_check_payload` problem strings (JsonTape.hpp payload check) before
step 5 deletes them.

### The compiler

**Canonicalize.**
- Add `type PortTarget = JsPorts | NativePorts` to `Compiler.Canonicalize.Effects`.
  - `checkPayload : PortTarget -> Can.Type Name -> Result ... Can.Payload` (Effects.elm:271).
  - `JsPorts` is today's code, error text included.
  - `NativePorts` additionally accepts `Char`, and any `TType home name args` whose args pass, as
    `PayloadNative tipe`.
- Type variables, functions and extensible records are still rejected.
- A deep check is impossible here: `Env.Type` (Environment.elm:214-216) has no constructors, and transitively
  imported types are not in `Env`. The deep check is at monomorphization.
- Thread the target through `Effects.canonicalize` and `Canonicalize.Module.canonicalize`:
  - Keep `canonicalize` as the JS entry and add `canonicalizeWith : PortTarget -> ...`.
  - The native production callers pass `NativePorts`: `Builder/Build.elm:2017,2209,2923,2939` and
    `Builder/Deps/Details.elm:2278,2282` on their typed (`needsTypedOpt`) branches, plus
    `tests/TestLogic/TestPipeline.elm:322,1040`.
  - Every other caller (`API/Make.elm:149` and the test callers) is JS and unchanged.
- `Can.Payload` (IR/Canonical.elm:691) gains `PayloadNative (Type Name)`. Add a branch to `Can.payloadType`, which
  returns the type. Delete `payloadContainsBytes` (:751) once `checkNativePortPayloads` is gone; it has no other
  users. In `LocalOpt.Erased.Port.toEncoder`/`toDecoder` (:60, :269), `PayloadNative` crashes as impossible on JS.
- No canonical module is shared between targets: `.eco` and `.ecot` are separate, and `Can.Payload` has no binary
  codec, so no cache version changes for this.

**LocalOpt (typed).**
- `TOpt.PortIncoming`/`PortOutgoing` (IR/Typed/Optimized.elm:560-561) lose their codec expression and deps set,
  becoming `PortIncoming (Meta id)` and `PortOutgoing (Meta id)`. Update their codec (:786-791, 1420-1437,
  2396-2399), bump `typedGraphFormatVersion` 7 → 8 (:2105), and amend ECOT_001.
- Update every match:
  - `LocalOpt/Typed/{Module (addPort :422-450), NormalizeLambdaBoundaries}.elm`, `IR/Typed/FreeLocals.elm`;
  - `PreMono/{AliasForward, AssignMVarIds, Fresh, InlineSimplify, LiftClosedArgs, TypedDebugValues,
    TypedKernelValues}.elm`;
  - `Monomorphize/Solver/{Monomorphize, Translate, LssInfer}.elm`, `Monomorphize/Subst/Specialize.elm`.
- `addDefHelp` (Typed/Module.elm:600-625) checks flags with `Effects.checkPayload NativePorts` and builds
  `TOpt.Main` as `Dynamic message` with the flags type and no decoder expression. `TOpt.Main` is not encoded and is
  only tested for `/= Nothing` (Compile.elm:226).
- Delete:
  - `Compiler.LocalOpt.Typed.Port` and its imports;
  - `checkNativePortPayloads` (Typed/Module.elm:172-200) and its call in `Compile.typedOptimizeFromTyped`
    (Compile.elm:528-540);
  - `NativeBytesInPort`/`NativeBytesInFlags` (LocalOpt/Error.elm:85-86, 168-190, 220-231, 260-266). The error
    codec is in-process only, so renumber its tags; no cache bump is needed.

**EntryPrep and the flags type.**
- `PreMono/EntryPrep.elm`: `insertDecoderFor` (:141-185) keeps only the `EcoEnvironment.isEnvironmentFlags`
  branch, which now references `System.environmentInit`.
- `FlagsDecoder` (:65-70) becomes `type Flags = FlagsFromHost (Can.Type MVarId) | FlagsEnvironment Global |
  NoFlags`. The host flags type comes from the entry's annotation via `findEntryPointId` on `assignedNodes`,
  deep-dealiased.
- Keep everything the Environment node needs: `MonoGraph.flagsDecoder`, the `flagsDecoderName` exceptions in
  `AliasForward.elm:208` and `EtaExpand.elm:317`, `Prune.elm:63-66`, `CafDedupe.elm:259`.

**Mono IR** (IR/Mono.elm).
- `PortRegistration` (:3545) becomes `{ name, key, incoming, payloadType : MonoType }`.
  - Delete `decoderSpecId`, `bytes` and `schema`.
  - `payloadType` is the outgoing `paramType` or the incoming tagger's first argument (the pattern of today's
    `incomingSchema`), captured before erasure.
- `MonoGraph` (:3361-3380): `flagsSchema : String` becomes `flagsType : Maybe MonoType`, absent for no flags and
  for Environment.
- Delete `payloadSchema` (:3568), `flagsSchema` (:3620) and `portCarriesBytes` (:3639).
- Producers:
  - Subst: `Subst/Monomorphize.elm:108-115, 153, 214, 289`, with `entryPointMonoType Dict.empty`.
  - Solver: `Solver/Monomorphize.elm:172-180, 4472, 4529`, with `Zonk.canTypeToMono`.
  - Pass-through: `Prune.elm:389-391`, `InlineSimplify.elm:912-1019`.
- Delete the decoder demand and remap code:
  - `Subst/Specialize.elm:1711-1723`;
  - `Solver/Monomorphize.elm:4124-4126` (`defineFrom`) and `:303`;
  - `Prune.elm:61`;
  - `MonoOpt/CafDedupe.elm:255`.

**Lowering.**
- `Subst.Specialize.specializePortNode` (:1757) and `Solver.Translate.specializePortBody` (:999) always build the
  bare leaf wrapper:
  - outgoing: `\p -> Elm_Kernel_Platform_leaf "foo" p`;
  - incoming: `\tagger -> leaf "bar" tagger`.
- The leaf kernel's value parameter is typed `MVar _ CEcoValue`, not `paramType`:
  - Today it is `paramType` (Specialize.elm:1809-1816, Translate.elm:1025-1026). That is safe only because every
    leaf argument is boxed now.
  - With an `Int` payload, `KernelAbi` (`ElmDerived`) would declare `Elm_Kernel_Platform_leaf(!eco.value, i64)`
    against a C++ `(HPtr, HPtr)`.
  - With `MVar CEcoValue`, `genericKernelCall`/`boxToMatchSignatureTyped` (Expr.elm:4042-4065) boxes the argument.
- Keep `poisonPortArrowsIfOn` (Translate.elm:986).
- Delete both `incomingSchema`s and `connectEncoderType` (Translate.elm:1111).

**Check.**
- New module `Compiler.Monomorphize.PortTypes`, `check : MonoGraph -> Result String MonoGraph`.
  - Wire it where `checkDynamic` is wired: `Builder/Generate.elm:981`, `tests/TestLogic/TestPipeline.elm:630`,
    `tests/Compiler/PackageCompilation.elm:632`. It runs after Prune and before erasure, for both engines.
  - It checks every `PortRegistration.payloadType` and `flagsType`.
- Refuse:
  - a function anywhere, via `DynamicTypes.findFunction` with complete constructor shapes (below);
  - a leftover type variable (`containsAnyMVar`);
  - any type in `Visibility.opaqueTypes` (`Kv`, `SeqDict` and `FileSystem.Handle` included) except
    `elm/core:Elm.JsArray JsArray` reached through `Array`;
  - `eco/system:JsArray`, which is what makes `Kv` unbuildable;
  - a type with no constructors.
- Messages start `PORT TYPE` and name `Module.portName` (or "the flags") and the offending part. Add a
  `PORT TYPE` branch next to `DYNAMIC TYPE` in `Builder/Reporting/Exit.elm:2771`, or the message is reported as a
  compiler bug. Port nodes carry no region, so there is none to show.
- Environment flags are exempt (`flagsType` is `Nothing` for them).

**Constructor shapes of nested-only types.**
- `Analysis.computeCtorShapesForGraph` (Monomorphize/Analysis.elm:552, `collectAllCustomTypes` :312) collects
  custom types from node types without following constructor fields.
- So a payload `Shape = Circle Point`, with `Point` nowhere else, gives `Point` no shapes:
  - `findFunction` misses a function inside it;
  - `getOrCreateTypeIdForMonoType` → `printShapesOf` (Context.elm:517) registers it with no constructors, and
    the builder cannot make it.
- Fix: add the port payload types and `flagsType` as extra roots, and close over constructor field types
  transitively. Fall back to `Analysis.ctorShapesOf globalTypeEnv` as `KernelVisible.shapesOf` does (:235).
- Close over `printType` roots too: Dynamic witnesses have the same gap. Test it with a Dynamic case as well.

**Representation pinning.**
- No change for ports: their whole types are already deny-all roots (`MonoOpt/KernelVisible.nodeRoots`
  :260-273). `Platform.leaf` is not in `Visibility.kernelUse`, so its call arguments stay pinned as well.
- Point `KernelVisible.flagsRoots` (:245) at `flagsType`, not the deleted decoder node's type.
- Amend MONO_032's text ("ports and the flags type").

**Codegen.**
- `Backend.generateTrailer` (Backend.elm:210-234) builds the type table from `finalCtx`, before
  `generateMainEntry` runs, so an id created inside `generateRegisterPorts` would be outside the table (CGEN_099).
  Change it to:
  1. Fold every port's `payloadType` and the `flagsType` through `Ctx.getOrCreateTypeIdForMonoType`, starting
     from `finalCtx`, giving `ctxTyped` and a `Dict String Int` of port ids plus the flags id.
  2. `typeTableOp = TypeTable.generateTypeTable ctxTyped`.
  3. `generateMainEntry ctxTyped ports ids ...`.
  4. Both trailer paths (`Backend.elm:268,436`) and `tests/Compiler/GenerateMlir/BackendModule.elm:50` go through
     `generateTrailer` already.
- `Functions.generateRegisterPorts` (Functions.elm:170-333):
  - one call per port, `Elm_Kernel_Platform_registerIncomingPort(name, i64 typeId)` or
    `registerOutgoingPort(name, i64 typeId)`, using `Ops.arithConstantInt` as the Dynamic arm does;
  - `registerFlagsType(i64)` when `flagsType` is present;
  - `registerFlagsInit(thunk)` for Environment.
- Delete the bytes-port kernel constants and `registerKernelFor` (:339-352), and the decoder thunk calls.
- `generateMainEntry` sets `eco.flags_type` (an i64 attr, `0xFFFFFFFF` for none) in place of `eco.flags_schema`
  (:140-146). Remove `Ctx.flagsSchema` (Context.elm:320, 408, 476-481; Backend.elm:103, 155).
- `runtime/src/codegen/Passes/EcoToLLVM.cpp:337-351`: lower `eco.flags_type` to the strong constant
  `__eco_program_info = { &__eco_type_graph, flags_type, 0 }`, always emitted, in place of `__eco_flags_schema`.
- Update `RuntimeSymbols.cpp:1131` (the JIT symbol map) and `KernelExports.h:537-546` for the new and changed
  kernels.

### The runtime

**`PortRuntime`** (PortRuntime.hpp/.cpp).
- **`PortInfo`** (:144-163):
  - keep `name`, the atomic `kind` (now only `ECO_PORT_IN`/`ECO_PORT_OUT`/unregistered), `registered`, `subs`;
  - add `uint32_t typeId` and `const EcoTypeGraph* graph`, published before `kind` with release;
  - delete `bytes`, `decoder`, `schema`, `byteSinks`, `bufferedBytes`, `everSubscribedBytes`;
  - `buffered` becomes `std::vector<Snapshot*>`.
- **`PortSink`**: one kind, a value callback with `destroy`. Delete the Json, Interim and Borrowed kinds and
  their subscribe paths.
- **Registration**: `registerIncoming(name, typeId)` and `registerOutgoing(name, typeId)` replace the three
  functions at :413-497. Kernels in `elm-kernel-cpp/src/core/PlatformExports.cpp:130-158`:
  `Elm_Kernel_Platform_registerIncomingPort(HPtr name, i64 typeId)` and the same for outgoing. Delete the bytes
  variants. Add `registerFlagsType(i64)` and `registerFlagsInit(HPtr thunk)`, and delete `registerFlagsDecoder`.
  PlatformExports.cpp is licence-pinned (`kernel-license-files.csv:217`, `Elm.Platform.batch`), so add a re-audit
  row in `kernel-license-audit.csv` and update its hash.
- **Outgoing**: one evaluator replaces `portOutgoingOnEffectsEvaluator`/`portOutgoingBytesOnEffectsEvaluator`
  (:178-226).
  - For each command value, last first as today, build a borrowed `eco_value` from the rooted value's slot and
    the port's type. Build it afresh for each sink: after step 8, an earlier sink may have collected.
  - Call each sink through `callHostWithBoundary` (step 8; until then, under `HostCallbackScope`) with no lock
    held.
  - If the port was never subscribed, `retain` and push to `buffered`. If retain fails (function-bearing
    `Dynamic`, snapshot space full), drop the payload, count it, and write one line to stderr.
- **Flush on subscribe** (`subscribeOutgoing`, :921-948): call the new sink with each buffered snapshot's root
  cursor on the subscribing thread, then unref.
- **`PendingSend`**:
  - kinds `Snapshot` (a reference, plus the graph and type id it was built for) and `Heap` (the emit direct path;
    its generation logic at :838-845 is unchanged);
  - delete `Json` and the bytes kind;
  - `eco_port_send_buffer`'s lent buffer becomes a `Lent` kind with its release, unchanged in behaviour.
- **`drainPendingSends`** (:603-707):
  - skip an item whose graph or type id differs from the port's current one (a test heap reset);
  - materialize a `Snapshot`, or copy a `Lent` buffer with `allocByteBuffer` and release it;
  - box by slot kind, then call the taggers last first, unchanged;
  - the stop hook unrefs snapshots and releases `Lent` buffers.
- **Test heap reset** (`ensureRuntimeHooks`, :395-410): also unref `buffered`.
- **Root scanner** (:412-427, PORT_004): drop the decoders; keep `subs` and `Heap` items. Until step 8 there are
  no builder roots; step 8 adds the open direct builders' `ScannedStack`s.
- **Unchanged**: `pendingAsync` holds per queued item (`enqueueSend` :919-938), `eco_app_is_busy`, and
  unsubscribe during delivery (the `shared_ptr` copy).

**Sends.**
- `eco_port_send_value(port, owned)` consumes the reference in every case. It returns 0 if queued, 1 if not an
  incoming port or the program has stopped, and 2 if the type differs, with the reason in `eco_last_error`.
- `eco_port_send_builder(port, builder)` finishes the builder and sends; it consumes the builder in every case.
- Delete `sendIncoming(json)`, `sendIncomingBytes` (its lent path survives as `Lent`), and the schema check.

**Flags.**
- `eco_app_start(argc, argv, const eco_owned_value* flags)` (eco_embed.cpp:260-327): `flags` is borrowed, and the
  runtime takes its own reference on success.
  - Apply the flags table above against `__eco_program_info.flags_type`. Refuse with `ECO_APP_ERR_BAD_FLAGS` and
    the text in `eco_last_error`. A refused call does not count.
  - Keep the reference in `EmbedState`. `PlatformRuntime::setPendingFlags(Snapshot*)` replaces
    `setPendingFlagsJson` (PlatformRuntime.hpp:179-188).
- `initWorker` (PlatformRuntime.cpp:765-786) applies the first that holds:
  1. a flags init: call it with `()`;
  2. a pending snapshot: materialize it;
  3. a producer, `PlatformRuntime::setFlagsProducer(eco_owned_value* (*)(eco_type flagsType, void* user), void*
     user)`: call it with the registered flags type. A NULL result means no flags (the NULL row of the table). A
     result of another type aborts with the flags message, as today's decode failure does, because after start
     there is no caller to refuse. Then materialize;
  4. no flags given: apply the NULL row of the table;
  5. otherwise `()`.
- Delete `decodeFlags` (:735).

**Exports.**
- Every new C function needs the existing two-copy treatment:
  - a weak definition in the runtime, for the JIT test binary, which links only the runtime (PortRuntime.cpp
    :1053-1066);
  - a strong forwarding definition in `eco_embed.cpp` (:349-525), for the embed library, because
    `--exclude-libs` hides EcoRuntimeStatic.
- To keep the two copies from drifting, write the wrappers once in `runtime/src/embed/eco_value_api.inc`, with a
  `ECO_API_LINKAGE` macro (`__attribute__((weak))` or empty). Include it in `runtime/src/embed/EcoValueApi.cpp`
  (runtime library) and in `eco_embed.cpp`.
- The implementations live in C++ namespaces (`Elm::embedapi`).
- Windows has no weak copies today; it stays at that level of support (Windows is low priority).

### The host API (`eco_embed.h`)

```c
typedef uint32_t eco_type;                    // a type id in this program's type graph
#define ECO_TYPE_NONE 0xFFFFFFFFu            // = tg::kNoType

// A cursor at a value, 64 bytes, copyable, never allocating. Layout (internal; step 2 pins it with static_asserts):
//   w[0..1] the current tg::Slot (word, slot kind, type id)
//   w[2]    the owning snapshot, or NULL when borrowed
//   w[3]    JSON mode: the json::Node source kind, NodeKind, `just` flag and string form, packed. A JSON node is
//           recomputed from its source on each read (primNode for scalars), never stored (json::Node is 112 B);
//           a type-table UTF-8 string (record key, "tag"/"contents"/"$eco", constructor name) is a form tag here
//           plus its const char* in w[0]
//   w[4..5] a second slot, for JSON MaybeBox and DictPair nodes
//   w[6]    the GC epoch at creation (borrowed only)
//   w[7]    the delivery id (borrowed only)
typedef struct eco_value { uint64_t w[8]; } eco_value;
typedef struct eco_owned_value eco_owned_value;    // a refcounted snapshot
typedef struct eco_builder eco_builder;
typedef struct eco_iter eco_iter;                  // heap-allocated: a DictCursor is 1 KiB, a json::Cursor 1.6 KiB

enum { ECO_INT = 1, ECO_FLOAT, ECO_CHAR, ECO_BOOL, ECO_UNIT, ECO_STRING, ECO_BYTES, ECO_LIST, ECO_ARRAY,
       ECO_TUPLE, ECO_RECORD, ECO_MAYBE, ECO_CUSTOM, ECO_DICT, ECO_SET, ECO_JSON, ECO_DYNAMIC, ECO_OPAQUE };
enum { ECO_JSON_NULL = 64, ECO_JSON_BOOL, ECO_JSON_INT, ECO_JSON_FLOAT, ECO_JSON_STRING, ECO_JSON_ARRAY,
       ECO_JSON_OBJECT };              // disjoint from the kinds above

// ---- Conventions ----
// Value reads that return a value (eco_value_int, _kind, _count, ...) return 0, NULL or ECO_TYPE_NONE on failure
// and set the calling thread's last value status (eco_last_value_status) and eco_last_error; on success they set
// it to ECO_VALUE_OK. Value navigation (eco_value_at, _field, _just, _dynamic, eco_callback_payload,
// eco_value_pin, eco_handle_value) returns an ECO_VALUE_* code, ECO_VALUE_OK (0) on success. Builder calls
// return an ECO_BUILD_* code, ECO_BUILD_OK (0) on success; the first failure spends the builder. Calls that
// consume their argument (eco_builder_finish, eco_port_send_builder, eco_port_send_value) report a failure
// through eco_last_error and eco_last_build_status, since the builder is gone. Every name parameter has a
// NUL-terminated form and a (pointer, length) `_n` form.

// ---- Types ----
// Usable once the graph is known: in an embedded program from the first call (it reads __eco_program_info),
// otherwise once the program has started.
eco_type    eco_flags_type(void);                        // ECO_TYPE_NONE for no host flags (Environment)
eco_type    eco_port_type(const eco_port*);              // ECO_TYPE_NONE until the port registers
uint32_t    eco_type_count(void);                        // ids are 0 .. count-1
int         eco_type_kind(eco_type);
const char* eco_type_name(eco_type);                     // "Module.Name", or NULL for structural types
size_t      eco_type_print(eco_type, char* out, size_t cap);   // the full printed type, as Dynamic.typeName
                                                         // gives it ("List Int", "{ a : Int }"); returns the length
eco_type    eco_type_lookup(const char* printed);        // inverse of eco_type_print; ECO_TYPE_NONE if absent
eco_type    eco_type_lookup_n(const char* printed, size_t n);
uint32_t    eco_type_arg_count(eco_type);                eco_type eco_type_arg(eco_type, uint32_t i);
uint32_t    eco_type_field_count(eco_type);              // records, in name order
const char* eco_type_field_name(eco_type, uint32_t i);   eco_type eco_type_field(eco_type, uint32_t i);
uint32_t    eco_type_ctor_count(eco_type);               const char* eco_type_ctor_name(eco_type, uint32_t c);
uint32_t    eco_type_ctor_arity(eco_type, uint32_t c);   eco_type eco_type_ctor_arg(eco_type, uint32_t c, uint32_t i);
uint32_t    eco_type_field_index(eco_type, const char* name);            // 0xFFFFFFFF if none; read with eco_value_at
uint32_t    eco_type_field_index_n(eco_type, const char* name, size_t n);
uint32_t    eco_type_ctor_index(eco_type, const char* name);             // 0xFFFFFFFF if none
uint32_t    eco_type_ctor_index_n(eco_type, const char* name, size_t n);

// ---- Reading ----
#define ECO_VALUE_OK 0
#define ECO_VALUE_EXPIRED 1        // its delivery has returned, or this is not the eco thread
#define ECO_VALUE_STALE 2          // a collection has run since it was made (a direct-builder call)
#define ECO_VALUE_NOT_PINNABLE 3   // eco_value_pin on a synthetic Json.Value node
#define ECO_VALUE_WRONG_KIND 4     // a read of the wrong kind (eco_value_int on a String, ...)
#define ECO_VALUE_NO_SUCH_FIELD 5  // no such field or constructor
#define ECO_VALUE_OUT_OF_RANGE 6   // eco_value_at past the end
#define ECO_VALUE_NOTHING 7        // eco_value_just on Nothing (not an error)
#define ECO_VALUE_NOT_IN_CALLBACK 8  // eco_callback_payload / eco_value_pin outside a delivery
int      eco_value_status(const eco_value*);             // the cursor's validity: OK, EXPIRED or STALE
int      eco_last_value_status(void);

int      eco_value_kind(const eco_value*);               // ECO_* kinds
int      eco_value_json_kind(const eco_value*);          // ECO_JSON_*, when the kind is ECO_JSON
eco_type eco_value_type(const eco_value*);
int64_t  eco_value_int(const eco_value*);                double eco_value_float(const eco_value*);
uint32_t eco_value_char(const eco_value*);               int eco_value_bool(const eco_value*);
size_t   eco_value_string_utf8(const eco_value*, char* out, size_t cap);   // returns the full UTF-8 length
size_t   eco_value_string_length(const eco_value*);      // in UTF-16 units
#define ECO_ENC_UTF16 0            // `units` are uint16_t UTF-16 code units (unpaired surrogates possible)
#define ECO_ENC_ASCII 1            // `units` are bytes below 0x80 (heap UTF-8 views are ASCII-only, Heap.hpp:1107)
#define ECO_ENC_UTF8 2             // `units` are UTF-8 bytes (type-table text: record keys, constructor names)
typedef int (*eco_segment_fn)(const void* units, size_t n, int encoding, void* user);  // nonzero stops
int      eco_value_string_segments(const eco_value*, eco_segment_fn, void* user);       // zero copy
void     eco_value_bytes(const eco_value*, const uint8_t** data, size_t* len);          // zero copy
uint32_t eco_value_count(const eco_value*);              // tuple/record/ctor args; Array, Dict, Set size;
                                                         // JSON array/object size; a List is O(n)
int      eco_value_at(const eco_value*, uint32_t i, eco_value* out);  // record fields in name order; Array O(log n)
int      eco_value_field(const eco_value*, const char* name, eco_value* out);
int      eco_value_field_n(const eco_value*, const char* name, size_t n, eco_value* out);
const char* eco_value_ctor_name(const eco_value*);       uint32_t eco_value_ctor_index(const eco_value*);
int      eco_value_just(const eco_value*, eco_value* out);            // OK with out set, or ECO_VALUE_NOTHING
int      eco_value_dynamic(const eco_value*, eco_value* payload);     // payload cursor carries the inner type
eco_iter* eco_iter_new(const eco_value*);                // List, Array, Dict, Set, JSON array and object
int      eco_iter_next(eco_iter*, eco_value* elem_or_key, eco_value* val);  // 1 element, 0 end, -ECO_VALUE_* error;
                                                         // val for Dict and JSON objects (a JSON key is a String)
void     eco_iter_free(eco_iter*);

eco_owned_value* eco_value_retain(const eco_value*);     // copy if borrowed, add a reference if owned; NULL on
                                                         // failure (a function inside a Dynamic, no space)
void eco_value_ref(eco_owned_value*);                    void eco_value_unref(eco_owned_value*);
void eco_value_root(const eco_owned_value*, eco_value* out);

// Inside a delivery only.
int eco_callback_payload(eco_value* out);                // the payload again, always fresh
typedef uint32_t eco_handle;
int eco_value_pin(const eco_value*, eco_handle* out);    // until the delivery returns
int eco_handle_value(eco_handle, eco_value* out);        // a fresh cursor at a pinned value

// ---- Building ----
// Snapshot builders: any thread, one at a time. A direct builder: only inside the delivery that made it; any of
// its calls that allocates may collect, making borrowed cursors stale and raw spans invalid.
#define ECO_BUILD_OK 0
#define ECO_BUILD_TYPE 1             // a part did not fit the expected type
#define ECO_BUILD_EXPIRED 2          // a direct builder whose delivery has returned
#define ECO_BUILD_CANCELLED 3        // a fill returned ECO_FILL_CANCEL
#define ECO_BUILD_NO_SPACE 4         // snapshot space exhausted (snapshot builders only)
#define ECO_BUILD_NOT_IN_CALLBACK 5  // eco_builder_new_direct outside a delivery (the builder is made spent)
#define ECO_BUILD_NOT_A_PORT 6       // a NULL, unregistered or outgoing port where an incoming one is needed
#define ECO_BUILD_WRONG_PORT 7       // a direct builder sent to a port other than its own, or a type mismatch
#define ECO_BUILD_OVERRUN 8          // a fill returned more than its capacity
#define ECO_BUILD_INCOMPLETE 9       // finish or send with open frames, or with no value
#define ECO_BUILD_IN_FILL 10         // a builder call from inside a fill or segment callback
#define ECO_BUILD_DIRECT_FINISH 11   // eco_builder_finish on a direct builder (send it instead)
eco_builder* eco_builder_new(eco_type);                  eco_builder* eco_builder_for_port(const eco_port*);
eco_builder* eco_builder_new_direct(const eco_port*);    // never NULL but on malloc failure; spent if misused
int eco_builder_status(const eco_builder*);              const char* eco_builder_error(const eco_builder*);
int eco_last_build_status(void);                         // after a consuming call
int eco_put_int(eco_builder*, int64_t);                  int eco_put_float(eco_builder*, double);
int eco_put_char(eco_builder*, uint32_t);                int eco_put_bool(eco_builder*, int);
int eco_put_unit(eco_builder*);
int eco_put_string_utf8(eco_builder*, const char*, size_t);
int eco_put_string_utf16(eco_builder*, const uint16_t*, size_t);
int eco_put_bytes(eco_builder*, const uint8_t*, size_t);                       // copied
int eco_put_bytes_fill(eco_builder*, size_t capacity, eco_bytes_fill, void*);  // written in place
// A fill that reads a source value while it writes: the builder roots `src` before allocating and hands the fill
// valid views of both. The safe way to transform payload bytes inside a direct build.
typedef size_t (*eco_bytes_fill_from)(const uint8_t* in, size_t in_len, uint8_t* out, size_t capacity, void* user);
int eco_put_bytes_fill_from(eco_builder*, const eco_value* src, size_t capacity, eco_bytes_fill_from, void* user);
int eco_put_ctor(eco_builder*, const char* name);        // a nullary constructor
int eco_put_ctor_n(eco_builder*, const char* name, size_t n);
// A sub-value of the expected type. Into a direct builder a borrowed source is shared, not copied; an owned one
// is materialized. Into a snapshot builder it is copied, sharing kept within the build. A synthetic JSON node
// (no heap word) is copied from its source. `v` must be fresh at the call.
int eco_put_value(eco_builder*, const eco_value*);
int eco_begin_list(eco_builder*);   int eco_begin_array(eco_builder*);  int eco_begin_tuple(eco_builder*);
int eco_begin_record(eco_builder*);
int eco_field(eco_builder*, const char* name);          int eco_field_n(eco_builder*, const char* name, size_t n);
int eco_begin_ctor(eco_builder*, const char* name);     // always closed by eco_end
int eco_begin_ctor_n(eco_builder*, const char* name, size_t n);
int eco_begin_ctor_index(eco_builder*, uint32_t);
int eco_put_nothing(eco_builder*);  int eco_begin_just(eco_builder*);
int eco_begin_dict(eco_builder*);   int eco_begin_set(eco_builder*);   // Dict children: key, value, key, value...
int eco_begin_dynamic(eco_builder*, eco_type inner);
// Json.Value positions. The eco_put_* scalars are accepted there too, and make the matching JSON node (put_int ->
// an integer, put_float -> a number, put_bool, put_string_* -> a string); eco_json_* add null, arrays, objects
// and keys.
int eco_json_null(eco_builder*);    int eco_json_bool(eco_builder*, int);
int eco_json_int(eco_builder*, int64_t);  int eco_json_float(eco_builder*, double);
int eco_json_string_utf8(eco_builder*, const char*, size_t);
int eco_json_string_utf16(eco_builder*, const uint16_t*, size_t);
int eco_json_begin_array(eco_builder*);   int eco_json_begin_object(eco_builder*);
int eco_json_key_utf8(eco_builder*, const char*, size_t);
int eco_json_key_utf16(eco_builder*, const uint16_t*, size_t);
int eco_end(eco_builder*);
eco_owned_value* eco_builder_finish(eco_builder*);       // always frees the builder; NULL on error
void eco_builder_free(eco_builder*);

// ---- Ports ----
#define ECO_PORT_UNREGISTERED 0
#define ECO_PORT_IN 1
#define ECO_PORT_OUT 2
typedef void (*eco_value_callback)(const eco_value* payload, void* user);
int eco_port_subscribe_value(eco_port*, eco_value_callback, void* user, eco_destroy_fn);
int eco_port_unsubscribe_value(eco_port*, eco_value_callback, void* user);
int eco_port_send_value(eco_port*, eco_owned_value*);    // consumes the reference: 0 queued, 1 not a port, 2 type
int eco_port_send_builder(eco_port*, eco_builder*);      // consumes the builder: 0, 1, 2 as above
int eco_port_send_buffer(eco_port*, const uint8_t*, size_t, eco_port_release, void* ctx);  // Bytes-typed ports
int eco_port_emit(eco_port*, size_t capacity, eco_bytes_fill, void* user);                 // Bytes-typed ports

int eco_app_start(int argc, char** argv, const eco_owned_value* flags);   // borrowed; NULL = no flags
```

Kept unchanged:
- `eco_port_get`, `eco_port_get_name`, `eco_port_count`, `eco_port_name`, `eco_port_is_incoming`;
- the application functions and `eco_last_error`;
- `eco_port_release`, `eco_bytes_fill`, `eco_destroy_fn` and the `ECO_EMIT_*` codes.

Deleted:
- the JSON functions: `eco_port_send`, `eco_port_subscribe`, `eco_port_unsubscribe`, `eco_port_send_json`,
  `eco_port_subscribe_json`, `eco_port_unsubscribe_json`;
- the bytes channel: `eco_port_send_bytes`, `eco_port_subscribe_bytes`, `eco_port_unsubscribe_bytes`,
  `eco_port_subscribe_borrowed`, `eco_port_unsubscribe_borrowed`, `eco_borrowed_*`, `eco_owned_*`,
  `eco_port_is_bytes`;
- the old kind codes, `ECO_PORT_IN_JSON`/`IN_BYTES`/`OUT_JSON`/`OUT_BYTES`, with the `static_assert`s at
  eco_embed.cpp:32-34. `eco_port_kind` keeps its name, but its codes change (`OUT` was 3 and is now 2; 2 was
  `IN_BYTES`). A host compiled against the old header would misread them silently, so docs/embedding.md lists
  this as a breaking change;
- the callback types `eco_port_callback`, `eco_port_bytes_callback`, `eco_port_borrowed_callback`;
- `ECO_APP_ERR_FLAGS_UNSUPPORTED`, which stays reserved.

`eco_embed.hpp`: rewritten as "The C++ layer" below. Deleted from it: `BytesOutPort`, `JsonOutPort`, `BytesInPort`
(its emit moves to `eco::Port::emit`), `JsonInPort`, `BorrowedBytes`, `OwnedBytes`, `Buffer`, and the enum
`SendResult` (now a struct).

### The C++ layer (`eco_embed.hpp`)

A header-only C++20 layer over the C API, in namespace `eco`. It adds no behaviour: every call is one or a few C
calls. Its error model has two halves:
- **Reads throw.** A port's type is fixed when the program is compiled, so reading the wrong kind, a missing
  field, or a stale or expired cursor is a programming error. It throws an `eco::Error` subclass.
- **Builders never throw.** Building from dynamic data can fail as an ordinary outcome. A builder's first error
  sticks, later calls on it do nothing, and the error comes back from `finish()` or `send()`.

```cpp
namespace eco {

// ---- Errors (reads only) ----
class Error : public std::runtime_error { using std::runtime_error::runtime_error; };
class TypeError : public Error {};      // wrong kind, no such field or constructor, index out of range
class StaleValue : public Error {};     // a collection ran since this cursor was made (a direct-builder call)
class ExpiredValue : public Error {};   // the cursor's callback returned, or this is not the eco thread

enum class Kind { Int = ECO_INT, Float, Char, Bool, Unit, String, Bytes, List, Array, Tuple, Record, Maybe,
                  Custom, Dict, Set, Json, Dynamic, Opaque };
enum class JsonKind { Null = ECO_JSON_NULL, Bool, Int, Float, String, Array, Object };
enum class Status { Ok = ECO_VALUE_OK, Expired, Stale, NotPinnable, WrongKind, NoSuchField, OutOfRange, Nothing,
                    NotInCallback };

// ---- Types ----
class Type {
public:
    Type() = default;                               // no type (ECO_TYPE_NONE)
    explicit Type(eco_type id);
    eco_type id() const;
    explicit operator bool() const;                 // false for no type
    Kind kind() const;
    const char* name() const;                       // "Module.Name", nullptr for structural types
    uint32_t argCount() const;                      Type arg(uint32_t i) const;
    uint32_t fieldCount() const;                    // records, in name order
    std::string_view fieldName(uint32_t i) const;   Type field(uint32_t i) const;
    std::optional<uint32_t> fieldIndex(std::string_view name) const;
    uint32_t ctorCount() const;                     std::string_view ctorName(uint32_t c) const;
    uint32_t ctorArity(uint32_t c) const;           Type ctorArg(uint32_t c, uint32_t i) const;
    std::optional<uint32_t> ctorIndex(std::string_view name) const;
    std::string print() const;                      // eco_type_print
    static Type lookup(std::string_view printed);   // eco_type_lookup_n
};
Type flagsType();

// A record field name, resolved to its slot on first use with a record type and cached for later reads of that
// type: one comparison instead of a search. Thread-safe; typically a namespace-scope constant. The cache is one
// std::atomic<uint64_t>: graph generation (16 bits; tg::setGraph bumps it, so test fixtures that swap graphs never
// hit a stale entry), type id (32), slot index (16; records have at most 2047 fields).
class Field {
public:
    explicit Field(std::string_view name);
};

// ---- Reading ----
class Owned;
class Value {                                       // wraps eco_value; cheap to copy
public:
    Kind kind() const;            JsonKind jsonKind() const;     Type type() const;
    Status status() const;                          // never throws
    int64_t asInt() const;        double asFloat() const;        bool asBool() const;    char32_t asChar() const;
    std::string asString() const;                   // UTF-8 copy
    size_t stringLength() const;                    // UTF-16 units
    enum class Encoding { Utf16 = ECO_ENC_UTF16, Ascii = ECO_ENC_ASCII, Utf8 = ECO_ENC_UTF8 };
    struct Segment { const void* units; size_t length; Encoding encoding; };
    template <class F> void forEachSegment(F&& f) const;   // f(Segment); zero copy; return false to stop
    std::span<const uint8_t> asBytes() const;       // zero copy; see the raw-pointer rule
    uint32_t size() const;                          // eco_value_count
    Value operator[](std::string_view field) const; // record field by name
    Value operator[](const Field& field) const;     // record field, cached
    Value operator[](uint32_t i) const;             // tuple element, constructor argument, Array element
    std::optional<Value> maybe() const;             // Nothing -> nullopt
    std::string_view ctorName() const;              uint32_t ctorIndex() const;
    Value dynamicPayload() const;                   // carries the inner type
    /* input range of Value */ elements() const;    // List, Array, Set, JSON array
    /* input range of std::pair<Value, Value> */ entries() const;   // Dict; JSON object (key is a String Value)
    Owned retain() const;                           // throws eco::Error on failure (a function inside, no space)
};

class Owned {                                       // a refcounted snapshot; copy = ref, move = steal
public:
    Owned() = default;
    explicit operator bool() const;
    Value root() const;                             // valid while this Owned or a copy lives
    Type type() const;
};

// ---- Inside an outgoing callback ----
Value callbackPayload();                            // the payload again, fresh after a collection
bool inDelivery();                                  // true inside a delivery, false in a flush or elsewhere
class Pin {                                         // a pinned value; valid until the callback returns
public:
    explicit Pin(const Value& v);                   // throws eco::Error for a cursor inside a Json.Value tree
    Value get() const;                              // a fresh cursor, whatever has collected since
};

// ---- Building ----
enum class BuildStatus { Ok = ECO_BUILD_OK, Type, Expired, Cancelled, NoSpace, NotInCallback, NotAPort, WrongPort,
                         Overrun, Incomplete, InFill, DirectFinish };   // the ECO_BUILD_* codes, in order
inline constexpr size_t kFillCancel = ECO_FILL_CANCEL;

class Port;
class Builder {                                     // one class for both kinds; identical methods
public:
    explicit Builder(Type t);                       // snapshot builder: any thread, any time
    explicit Builder(const Port& p);                // snapshot builder for p's payload type
    static Builder direct(const Port& p);           // direct builder: inside a delivery only; elsewhere the C call
                                                    // returns a spent builder (BuildStatus::NotInCallback)
    Builder(Builder&&) noexcept;  Builder& operator=(Builder&&) noexcept;  ~Builder();   // frees if not sent

    // Scalars. One constrained overload set (a compile probe found plain overloads ambiguous for long long, size_t
    // and char32_t, and silently turning u"..." literals, pointers and lambdas into Bool):
    template <class T> requires detail::IntLike<T>      // std::integral, not bool, not a character type
    Builder& put(T v);                              // Int; an unsigned value above INT64_MAX is a build error
    template <std::floating_point T> Builder& put(T v);   // Float
    Builder& put(bool v);                           // exactly bool, never by conversion (the others are templates)
    Builder& put(std::string_view utf8);            Builder& put(const char* utf8);   Builder& put(char* utf8);
    Builder& put(std::u16string_view utf16);        Builder& put(const char16_t* utf16);
    template <class T> Builder& put(T*) = delete;   // any other pointer
    Builder& put(std::nullptr_t) = delete;
    template <class T> requires detail::CharType<T> Builder& put(T) = delete;   // char, char8_t/16_t/32_t, wchar_t:
                                                    // say putChar (a Char) or put(int) (an Int)
    template <class T> requires (std::is_class_v<std::remove_cvref_t<T>> && !detail::StringLike<T>)
    Builder& put(T&&) = delete;                     // lambdas and other class types: never via operator bool
    Builder& putChar(char32_t c);
    Builder& putUnit();
    // Bytes: own names, because a span of bytes is not a String.
    Builder& putBytes(std::span<const uint8_t> b);                             // copied
    template <class F> Builder& putBytesFill(size_t capacity, F&& fill);       // size_t fill(std::span<uint8_t>)
    template <class F> Builder& putBytesFillFrom(const Pin& src, size_t capacity, F&& fill);
                                                    // size_t fill(std::span<const uint8_t> in, std::span<uint8_t> out)
    template <class F> Builder& putBytesFillFrom(const Value& src, size_t capacity, F&& fill);  // src fresh at the
                                                    // call: owned, or borrowed with no collection since
    // Existing values.
    Builder& putValue(const Value& v);              // copied; must be fresh at this call
    Builder& putValue(const Pin& v);                // safe across collections
    // Structure. Each takes a function that builds the children; begin and end are paired for you.
    template <class F> Builder& list(F&& children);
    template <class F> Builder& array(F&& children);
    template <class F> Builder& tuple(F&& children);
    template <class F> Builder& set(F&& children);
    template <class F> Builder& record(F&& fields);
    template <class T> Builder& field(std::string_view name, T&& value);   // a scalar, or a function(Builder&);
                                                    // a class-type T not invocable with Builder& is a compile error
                                                    // (static_assert), never a Bool
    template <class F> Builder& ctor(std::string_view name, F&& args);     // arguments in order
    Builder& ctor(std::string_view name);           // a nullary constructor
    template <class F> Builder& just(F&& payload);
    Builder& nothing();
    template <class F> Builder& dict(F&& entries);
    template <class K, class V> Builder& entry(K&& key, V&& value);       // inside dict; each as field's value
    template <class F> Builder& dynamic(Type inner, F&& payload);
    // Json.Value positions.
    Builder& jsonNull();          Builder& jsonBool(bool b);     Builder& jsonInt(int64_t i);
    Builder& jsonFloat(double f); Builder& jsonString(std::string_view utf8);
    template <class F> Builder& jsonArray(F&& elements);
    template <class F> Builder& jsonObject(F&& members);
    template <class T> Builder& jsonMember(std::string_view key, T&& value);   // scalars map to the JSON node of
                                                    // their C++ type (put at a Json.Value position); nullptr_t ->
                                                    // jsonNull; a function(Builder&) builds a nested node
    // State. Errors are sticky: after the first, every call does nothing.
    bool ok() const;              BuildStatus status() const;    const std::string& error() const;
    Owned finish();               // snapshot builders: the value, or an empty Owned with error() saying why
                                  // (copied from eco_last_build_status / eco_last_error, since the C builder is
                                  // freed); send() fills SendResult.message the same way
};

// ---- Ports ----
enum class PortKind { Unregistered = ECO_PORT_UNREGISTERED, In = ECO_PORT_IN, Out = ECO_PORT_OUT };
enum class SendCode { Queued = 0, NotAPort = 1, Rejected = 2 };
struct SendResult {                                 // replaces today's enum SendResult
    SendCode code;
    std::string message;                            // empty when queued
    explicit operator bool() const { return code == SendCode::Queued; }
};
enum class EmitResult { /* unchanged: Queued, NotAPort, Cancelled, Overrun, Nested, NoMemory */ };

class Subscription {                                // move-only; unsubscribes when destroyed
public:
    Subscription() = default;  Subscription(Subscription&&) noexcept;  ~Subscription();
    void cancel();
};

class Port {                                        // a handle: any thread, any time, valid for the process
public:
    explicit Port(const char* name);
    const char* name() const;     PortKind kind() const;         Type type() const;   // Type() until registered
    template <class F> Subscription subscribe(F&& onValue);       // void(const Value&); see "Exceptions in callbacks"
    SendResult send(Builder&& b);                   // consumes, in every case
    SendResult send(Owned v);                       // consumes the reference
    SendResult sendBuffer(std::vector<uint8_t>&& bytes);                       // whole-Bytes ports; lent
    SendResult sendBuffer(std::span<const uint8_t> bytes, eco_port_release release, void* ctx);
    template <class F> EmitResult emit(size_t capacity, F&& fill);             // whole-Bytes ports
};

// ---- The application ----
int start(int argc, char** argv, const Owned* flags = nullptr);   // flags is borrowed
void stop();
int join();
bool isBusy();
const char* lastError();
void setCallbackErrorHandler(std::function<void(const Port& port, const std::exception& e)> handler);

}  // namespace eco
```

**Exceptions in callbacks.** A subscription's thunk is the C callback. It catches every exception thrown by the
host's function, so none crosses into C, and passes it to the callback error handler. The default handler prints
the port and `what()` to stderr. The delivery then continues with the next subscriber.

**What a callback may call:**
- reads, `retain`, `callbackPayload`, `Pin`;
- snapshot builders, and direct builders for this callback;
- `send`, `sendBuffer`, `emit`;
- `subscribe` and `Subscription::cancel`.

It may not call `eco::start` or `eco::join`. `eco::stop` is not on PORT_006's list today: step 5 decides whether
it is safe from a callback (it calls `Scheduler::requestStop`, which must not need a lock a delivery holds) and
documents the answer. Until then, examples signal the main thread instead.

Direct builders, `callbackPayload` and `Pin` work only in a *delivery*. A subscribe-time flush (payloads buffered
before the first subscriber) calls the same function on the subscribing thread with owned values, and there they
fail: a spent builder with `BuildStatus::NotInCallback`, and `eco::Error` from `callbackPayload` and `Pin`. A
function that must work in both uses a snapshot builder, or checks `eco::inDelivery()`.

**Read, pin, then build.** Inside a callback that builds directly:
1. Copy what you need into C++ values, and `Pin` any part of the payload you will hand to the builder.
2. Only then build. Every direct-builder call may collect, after which unpinned cursors throw `StaleValue`, and
   spans from `asBytes()` or `forEachSegment` are invalid.

Code that writes a value from plain C++ data (the `writeVerdict` function in the worked examples) therefore works
unchanged with either kind of builder.

**Which step builds what.**
- Step 3: `Type`, `Field`, `Value`, `Owned`, snapshot `Builder`, the error classes. These names are new, so they
  are additive.
- Step 5: `Port`, the new `Subscription` and `SendResult`, the application functions, the callback error handler.
  The old classes are deleted at the same time.
- Step 8: `Builder::direct`, `callbackPayload`, `Pin`, and `putBytesFillFrom`/`putValue` over a `Pin`.

### The Node addon (`runtime/src/embed/eco_node_addon.cpp`)

**Outgoing.**
- A sink on the eco thread retains once per delivery and hands the owned value to the thread-safe function.
- The main thread converts it with the table below and unrefs it.
- `Bytes` becomes an external `ArrayBuffer` over the snapshot's body, holding a reference. Keep the copy fallback
  for runtimes that refuse external buffers (:233-248).
- Strings are built with `napi_create_string_utf16` from segments, so lone surrogates match JS.
- These replace `nodeSink`, `nodeSinkBytes` and `callJs*Trampoline` (:184-276).

**Incoming and flags.**
- `portSend` and `elmInit` (:418-747) convert JS values to builder calls on the main thread, using the
  conversion rules above. A refusal throws a JS error with the JS backend's text.
- A unit flags type passes NULL.
- `buildPortsObject` (:609-650) uses the kind and type. `eco_port_is_bytes` is gone.

**Conversions.**

| Elm | JS out | JS in |
|---|---|---|
| Int, Float | number | number (Int: integral) |
| Bool, String | boolean, string | same |
| unit | `null` | anything |
| Maybe | `null` or the value | `null` or the value |
| List, Array, tuple | Array | Array (tuple: length ≥ arity) |
| record | object | object with every field |
| Json.Value | the JS value | any `JSON.stringify`-able value |
| Bytes | `Uint8Array` | `Uint8Array`, `ArrayBuffer`, `DataView` |
| Char *(native)* | one-code-point string | same |
| custom *(native)* | `{ $: "Ctor", a: [...] }` | same |
| Dict *(native)* | `Map` | `Map` |
| Set *(native)* | `Set` | `Set` or Array |
| Dynamic *(native)* | `{ type: "Name", value }` | same, `type` names a type in the graph |

The rows Elm defines match the JS backend (Erased/Port.elm:17-24, 63-94; compiler/kernel-overrides/BytesForPorts.js),
so the `embed_host.js` parity transcripts stay identical. The native-only rows get addon-only scenarios.

## Order

Steps 1-3 add new code beside the old; nothing changes behaviour until steps 4-5, which land as one change, since
the compiler and runtime ABI move together. Targeted tests at each exit. Per the standing rule, the full gate and
the validate gate run only on the user's go: remind at the end. Wipe `build/test/*/eco-stuff` and
`~/.eco/<ver>` typed artifacts before trusting E2E after step 4 (`typedGraphFormatVersion` changes, and a stale
`.ecot` fails with `GenerateCannotLoadArtifacts`).

### Step 0. Baseline and inventory

1. **Benchmarks.** Add C++-host workloads under `examples/benchmarks`, in the `examples/cpp-ports` shape, each
   run out and in:
   - a record of 1k fields' worth of nested lists;
   - 100k-element `List { id : Int, name : String, score : Float }`;
   - ASCII and non-ASCII strings of 1 MiB;
   - a 64 MiB `Bytes` (whole);
   - a 1 MiB `Bytes` nested in a record;
   - a shared DAG of depth 20;
   - flags of a 1k-element record.

   Add one Node workload: the 100k-row list out and in. Per-element N-API calls may lose to `JSON.parse`; this is
   the number to watch. Run once on today's JSON path and record the suite id here.
2. **The inventory, measured 2026-12-07:**
   - Port tests:

     | Location | Count |
     |---|---|
     | test/elm | 32 |
     | test/eco-divergence | 4, plus `FlagsBytesNativeTest` |
     | test/elm-bugs | 4 |
     | test/elm-conformance | 1 |
     | test/elm-compile-errors | 2 |
     | test/embed fixtures | 3 (`BytesEchoService`, `JsonFlagsService`, `ValuesService`) |

   - Flags users: `test/elm/src/FlagsRecordTest.elm`, and **115 stress programs** with `StressFlags` record flags
     (`test/stress-elm/src/StressHarness.elm:40`, JIT `StressFlags::toJson` at ElmE2ETestBase.hpp:75,1023,1140,
     AOT `ECO_AOT_FLAGS_JSON` at aot_e2e_main.cpp:476 and aot_port_host.cpp:215).
   - The one echo pair whose types differ: `test/elm-bugs/src/CoreIssue1043PortErrorObjectObjectTest.elm`
     (`echoOut : Int`, `echoIn : String`). It expects EXIT 1 and output naming `echoIn` and `1337`.
   - Tests whose meaning changes:
     - `test/elm-compile-errors/src/PortProblemCharPayloadTest.elm` would compile natively;
     - `PortBytesNestedNativeTest` and `FlagsBytesNativeTest` would compile instead of failing to.
3. **Exit:** the baseline id is recorded in this file.

**Done 2026-12-07.** The benchmark is `benchmarks/ports/`: `src/PortBench.elm` (one out/in port pair per workload,
`start`/`done` around each), `host_json.cpp` (today's API, `echo` and `rebuild` modes, the latter with a small
JSON reader and writer), `bench_node.js`, and `run.sh`/`run_node.sh`. Each workload runs once in its own process.
Results, in `benchmarks/ports/baseline-json-2026-12-07.txt`, are microseconds per round trip:

| Workload | echo | rebuild | Node echo |
|---|---|---|---|
| rows (100k `{id,name,score}`) | 186,358 | 244,018 | 246,039 |
| doc (1,000 leaves) | 333 | 441 | 466 |
| ascii (1 MiB String) | 1,433 | 4,183 | 7,606 |
| unicode (1 MiB String) | 4,325 | 5,584 | 9,632 |
| blob (64 MiB `Bytes`, emit) | 15,471 | 15,215 | — |
| dag (`Json.Value`, 2^20 leaves shared) | 183,462 | 184,764 | 356,635 |

Departures from the step text:
- The nested-Bytes workload cannot run on today's path (`NativeBytesInPort`). It joins the suite at step 7.
- Flags were not measured: a one-shot start is noise next to these.

### Step 1. Snapshot space, retain, materialize (runtime only)

1. `SnapshotSpace.{hpp,cpp}`: the reservation, the three tiers, `contains`, the fork hook, and `Snapshot`
   (refcount; the last unref frees on any thread).
2. Factor `copyGraph<Dst, Policy>` out of `eco_caf_promote`. CAF promotion keeps its behaviour (refuse large
   headers, pre-order is fine for it); the permanent-space tests must stay green. Write `retain` with its
   policy.
3. `materialize`, as specified.
4. The validate-build changes: the `resolve`/`wrap` accept, the minor-scan aborts, the large-body allow-list.
5. TLA canary: add census pins for `SnapshotSpace.{hpp,cpp}` (mutex, atomics), and re-pin `PermanentSpace.cpp`,
   whose walk moved, per test/tla/README.md "The canary". Never just repair a hash.
6. **Tests:** `test/allocator/SnapshotTest.cpp`, registered in `test/CMakeLists.txt` and `test/main.cpp` as
   `TypeGraphTest` is. Use `TypeGraphTest`'s fixture graph. Each test makes and drops its snapshots inside the
   fixture, because `tg::setGraph` swaps graphs between fixtures. Cases:
   - **Round trip:** retain then materialize is `==` the original for every form:
     - Int, Float and Char roots; Strings flat, slice, rope, large and UTF-8 view; large Bytes;
     - Tagged and Nullable words; Hashed views; JSON forms and views; `Dynamic`; Dict, Set, Array.
   - **Sharing:** a depth-40 DAG stays linear in object count, both ways, and is shared after materialize.
   - **Collections:** the slow path under `requestMinor` between allocations; a forced major in the middle.
   - **Lifetime:** freed snapshots are reused; refcounts dropped on another thread; many small snapshots in one
     shared chunk freed out of order, with the chunk returned only after the last one goes (the "Not verified"
     pinning question).
   - **Refusal:** retaining a closure-bearing `Dynamic` returns null with the reason.
   - **Validate build only:** a negative control that plants a snapshot address in a heap object; the minor scan
     must abort.
7. **Exit:** green in the normal and the validate build (unit tests only).

### Step 2. The cursor and type introspection (additive C API)

1. `runtime/src/embed/EcoValue.cpp`: `eco_value` over `tg::view`/`child`/`ListCursor`/`ArrayCursor`/`DictCursor`
   and `JsonMapping` (`json::Node`, `json::Cursor`), for heap and snapshot addresses alike.
   - `static_assert`s pin the sizes against `tg::Slot` (16 B), `tg::View` (96 B) and `json::Node` (112 B).
   - `eco_iter` is heap-allocated and holds whichever cursor applies.
2. Strings: walk segments without flattening (rope leaves, slices, UTF-8 views); transcode to UTF-8 into the
   caller's buffer.
3. Type functions over `Elm::tg` (`builtinOf`, `typeName`, `typeArg`, `recordSlotInNameOrder`, constructor info).
4. `tg::g_graph` becomes atomic, plus a 16-bit graph generation that `tg::setGraph` bumps (`eco::Field` keys its
   cache on it), plus `ensureGraph()`, which reads `__eco_program_info` only in `eco_embed.cpp`'s strong-linkage
   copy. Add its census pin.
5. `eco_value_api.inc` and the two-copy exports, with the names that do not clash with today's API:
   `eco_value_*`, `eco_type_*`, `eco_iter_*`.
6. The validity checks, from the start:
   - `ThreadLocalHeap::gc_epoch_`, a plain eco-thread field, bumped in `PauseEndHook`'s constructor
     (ThreadLocalHeap.cpp:730-751) and by the test heap reset;
   - a delivery id, bumped per delivery by `HostCallbackScope` until step 8's trampoline takes it over;
   - both recorded in borrowed cursors (`w[6]`, `w[7]`) and checked on every read, with `eco_value_status`.

   Until step 8 nothing collects inside a callback, so only the expiry check can fire. Writing the epoch check now
   keeps the cursor's layout and cost final.

   `ThreadLocalHeap.{hpp,cpp}` are pinned by the TLA canary (census M6, regions `TLH.*`). Run the canary in this
   step. Plain fields and an edit outside the regions should leave it green; if it fires, investigate the named
   models first.
7. The cursor layout of `eco_value` (see the C header), with `static_assert`s on the sizes it depends on: `tg::Slot`
   16 B, `eco_value` 64 B. A JSON node is kept as its source and recomputed on each read (`primNode` for scalars,
   so NaN still reads as null), never stored. Strings report `ECO_ENC_UTF16`, `ECO_ENC_ASCII` (heap UTF-8 views)
   or `ECO_ENC_UTF8` (type-table text) segments.
8. A test-only hook, `PortRuntime::withBorrowedForTest(tg::Slot, void (*fn)(const eco_value*, void*), void*)`. It
   runs `fn` under a `HostCallbackScope` with a borrowed cursor, so the borrowed path is testable before value
   subscriptions exist (step 5).
9. **Tests:** `test/embed/EcoValueTest.cpp`:
   - reads every form, borrowed (through the hook, from values made by compiled-in helpers) and owned (retained),
     and checks the reads against `eco_value_to_string_typed`;
   - every return convention: scalar failure values with `eco_last_value_status`; navigation codes;
     `ECO_VALUE_NOTHING`; `eco_iter_next`'s 1, 0 and negative results;
   - Strings with non-BMP characters and lone surrogates, and each segment encoding;
   - cursors inside `Json.Value` trees (MaybeBox, DictPair, a JSON view of a typed value, UTF-8 keys) staying
     64 bytes with no allocation;
   - `eco_type_print`/`eco_type_lookup` round-tripping every type in the fixture graph;
   - a borrowed cursor used after its hook call is `ECO_VALUE_EXPIRED`;
   - a cursor whose recorded epoch is bumped by hand is `ECO_VALUE_STALE`.
10. **Exit:** green, and the TLA canary green.

### Step 3. The builder (additive)

1. `BasicBuilder<Store>`, `HeapStore` and the `Builder` alias. Template `buildElmArray`/`dictFromSorted`.
   **Check:** Json.Auto and Dynamic tests green, unchanged, which shows `HeapStore` is a pure refactor.
2. The expected-type tracker. Json.Auto gains its checks; any Json.Auto test that relied on a missing check is a
   bug found, so report it to the user before changing the test.
3. `SnapshotStore`, with JSON forms and `Dynamic`; `put_bytes`/`put_bytes_fill`/`put_bytes_fill_from`;
   `put_ctor` for nullary constructors; `put_value` with the per-build forwarding map. A fill returning
   `ECO_FILL_CANCEL` spends the builder with `ECO_BUILD_CANCELLED`.
4. The C builder API, in `eco_value_api.inc`.
5. **Tests:** `test/embed/EcoBuilderTest.cpp`:
   - every form, nested;
   - deep lists (10^6) and deep nesting (10^4) with no native recursion;
   - Dict with duplicate and unsorted keys of every comparable type (last wins);
   - each refusal with its path text, and nothing written after it;
   - built on a non-eco thread;
   - materialized results `==` the values compiled Elm builds;
   - `put_value` keeps sharing;
   - a `Never`-containing type is refused.

   All of these also run in the validate build.
6. **Test JSON driver**, `test/support/EcoJsonDriver.hpp`. Header-only, over the public C API only, so
   `aot_port_host.cpp` and `aot_e2e_main.cpp` can use it. It has its own small JSON parser (do not reach into
   `JsonLex.hpp`; AOT hosts cannot link runtime internals).
   - `eco_owned_value* ecoFromJson(eco_type, std::string_view, std::string* error, Context ctx)`, with the
     conversion rules and the error texts above. `ctx` is port name or flags.
   - `std::string ecoToJson(const eco_value*)`, the JS backend's rendering, for transcripts and error texts.
   - Tests in `test/embed/EcoJsonDriverTest.cpp`: every rule, and the exact texts of today's checks, copied from
     `eco_json_check_payload` with its test `test/kernel/KernelExportsTest.cpp:837-850`.
7. **The C++ value classes**, additive in `eco_embed.hpp` because their names are new: `eco::Type`, `eco::Field`,
   `eco::Value` (with its ranges), `eco::Owned`, the snapshot `eco::Builder` without its `Port` constructor (that
   comes with `Port` in step 5), and the error classes, as in "The C++ layer".
   - Implement `Field`'s cache as one `std::atomic<uint64_t>` holding (graph generation, type id, slot index),
     checked on every read and replaced when either differs.
   - Extend `TypeGraphTest`'s fixture graph with Appendix A's types (`Line`, `Order`, `Reason`, `Verdict`) and
     Appendix B's record.
   - Tests in `test/embed/EcoCppTest.cpp`, compiled with `-std=c++20 -Wall -Werror` under GCC and Clang:
     - every read kind, including each throwing case;
     - every builder method, with the sticky-error behaviour;
     - the overload set: `static_assert`s over `requires`-expressions that `put` accepts `int`, `long`,
       `long long`, `int64_t`, `size_t`, `unsigned`, `short`, `float`, `double`, `bool`, `std::string`, string
       literals, `u"..."`, `std::u16string`, and rejects `char`, `char8_t`, `char16_t`, `char32_t`, `wchar_t`,
       `nullptr`, `int*`, `void*`, and a lambda;
     - `field("x", [](eco::Builder) {})`, a lambda taking a builder by value, fails to compile;
     - an unsigned value above `INT64_MAX` is a build error;
     - `writeVerdict` and `decide` from Appendix A, run against hand-built values in the fixture graph.
8. **Exit:** green, including the validate build.

### Step 4. The compiler (lands with step 5)

1. Canonicalize: `PortTarget`, `checkPayload`, `canonicalizeWith`, `PayloadNative`, the native callers.
2. LocalOpt: the TOpt port node change and its matches; `typedGraphFormatVersion` 8; `addDefHelp`; the deletions.
3. EntryPrep `Flags`; `System.environmentInit` in `system-kernel-cpp/src/System.elm`. Regenerate docs.json if
   the module's exposing list changes; it does not.
4. Mono IR: `PortRegistration`, `flagsType`, the producers, the deletions.
5. Lowering: the bare leaf with an `MVar CEcoValue` parameter, in both monomorphizers.
6. `Compiler.Monomorphize.PortTypes`, wired at the three sites, plus the `Exit.elm` branch. Extend
   `computeCtorShapesForGraph`.
7. `KernelVisible.flagsRoots`; the MONO_032 text.
8. Codegen: `generateTrailer` pre-registration, `generateRegisterPorts`, `eco.flags_type`, the `EcoToLLVM`
   lowering of `__eco_program_info`, `RuntimeSymbols.cpp`, `KernelExports.h`.
9. **Tests.** New files follow the test-layout rule: unit tests go in `tests/<src folder>/<Module>Test.elm`.
   - `tests/Compiler/Canonicalize/EffectsTest.elm`: calls `Effects.checkPayload` directly with hand-built
     `Can.TType`s (`Basic.testIfaces` has no Dict, Set, Regex or Task). JS rejects `Char`, `Dict`, a custom type
     and `Dynamic` with today's errors; native accepts them and still rejects a type variable, a function and an
     extensible record.
   - `tests/Compiler/Monomorphize/PortTypesTest.elm`: hand-built `MonoGraph`s. `Task`, `Regex`, `Kv`, a custom
     type with a function in a nested-only constructor, and a phantom parameter (accepted); Environment flags
     exempt.
   - `tests/Compiler/Monomorphize/AnalysisTest.elm` (or the existing analysis test): nested-only constructor
     shapes for ports and for a Dynamic witness.
   - The TypeTable test: every port's and the flags' type present, and ids within the table.
   - `GenerateMlir` codegen tests: the registration calls with ids and `eco.flags_type`. Update
     `EcoSystemManagerRegistrationTest.elm:65-81`, which pins the preamble order.
   - Mechanical updates:
     - the 13 `MonoGraph` literals with `flagsSchema = ""` (`GenerateMlir/{EcoSystemManagerRegistration,
       HashIntrinsic}Test`, `MonoOpt/{CafDedupe, AbiCloningFence, AbiCloningCallback, BorrowFence,
       PostSettleDevirt, CafHoist, AbiCloningFlatPeelPass, InlineSimplifyWhitelist, Cse,
       AbiCloningPapFastPass}Test`, `TestLogic/GlobalOpt/LambdaIdUniquenessCheckerTest`);
     - `CafDedupeTest.elm:292`'s `PortRegistration` literal.
   - Delete `tests/Compiler/LocalOpt/Typed/PortUnitCoverageTest.elm`. Fix the doc references to `Typed.Port` in
     `SourceIR/PortEncodingCases.elm`, `SourceIR/CovPortCases.elm` and
     `TestLogic/Monomorphize/PreMonoBinderHygiene.elm:49`.
   - `test/codegen`: replace the `eco.flags_schema` lowering test with an `eco.flags_type` →
     `__eco_program_info` one.

### Step 5. The runtime ports and flags, and the JIT harness (lands with step 4)

1. `PortRuntime`, the registration kernels, `PlatformRuntime` flags, `eco_embed.cpp` (`eco_app_start`, the strong
   exports), `eco_embed.h`/`.hpp`: everything under "The runtime" and "The host API". Delete the old API in the
   same change. In `eco_embed.hpp`:
   - add `eco::Port`, `eco::Builder`'s `Port` constructor, the new `eco::Subscription` and `eco::SendResult`,
     `eco::inDelivery`, the application functions, and the callback error handler;
   - make the subscription thunk catch every exception;
   - delete the old classes.

   **Decide `eco_app_stop` from inside a callback.** Read `Scheduler::requestStop` and the delivery path. If no
   lock held during a delivery is taken by `requestStop`, add `eco_app_stop` to PORT_006's list of calls allowed
   in a callback, with a JIT test that stops from a callback. Otherwise document that it is not allowed and make
   it fail safely (return without effect, with `eco_last_error`). Record the answer in docs/embedding.md.
2. In `elm-kernel-cpp/src/json/JsonExports.cpp`, delete `eco_json_run_on_utf8`, `eco_json_encode_utf8` and
   `eco_json_check_payload`, along with their tape-check support if nothing else uses it
   (`JsonTape.hpp:4`, `elm-kernel-cpp/CMakeLists.txt:380-384`, the Json link-order workaround). JsonExports.cpp
   is licence-pinned: add re-audit rows in the same change.
3. Update `test/kernel/JsonKernelTest.cpp:38-225` and `test/kernel/KernelExportsTest.cpp:837-850` (K20 schema
   check), whose subjects move to `EcoJsonDriverTest`.
4. `test/platform/PortBytesTest.cpp`: rewrite for value ports, keeping the lent and emit cases and the
   `setEmitForceOffHeapForTest`/`setCollectAtNextDrainForTest` hooks.
5. `test/ElmE2ETestBase.hpp`:
   - The echo bounce becomes a value subscriber on `echoOut`:
     - if `echoIn`'s type equals `echoOut`'s, `eco_port_send_value(echoIn, eco_value_retain(v))`;
     - otherwise (only test 1043), `ecoToJson(v)` → `ecoFromJson(echoIn type)`. On refusal, print the error to
       stderr and `exit(1)`, as the JSON decode crash does today.
   - The emit harness (:782-938) moves to `eco::Port` and value callbacks; its ops and verdicts are unchanged.
   - `-- FLAGS:` directives and `StressFlags::toJson` (:75, 1023, 1140) go through `setFlagsProducer` +
     `ecoFromJson`.
6. Invariants:
   - Rewrite PORT_002 (no encoder on native; the leaf takes the boxed payload), PORT_004, PORT_006, PORT_007
     (flags as values; the table; Environment init), PORT_008 (becomes "PORT VALUES": the channel, the
     whole-`Bytes` fast paths), PORT_009 (checks by the builder and the drivers' texts), PORT_010 (callbacks get
     cursors; retain; emit unchanged) and PORT_011 (kinds IN/OUT).
   - Widen HEAP_083's text to any value read in a callback. Add HEAP_095 (snapshot space). Extend HEAP_036's
     hash-slot exception to snapshot space. Amend MONO_032, ECOT_001 and CGEN_099; add a CGEN row for the
     registration ids and `__eco_program_info`.
   - Update `design_docs/theory/runtime/runtime.md:26,71` and `scheduler-and-services.md:141,160-166`.
7. **Exit:**
   - `elm-tests` green;
   - JIT E2E: all port and flags tests in the step-0 inventory, the `PortBytes*` tests and test 1043;
   - `test/platform`, `test/kernel` and step 1-3 unit tests green;
   - the stress suite's flags path, run as a subset (`TEST_FILTER`).

### Step 6. The other hosts

1. `test/aot_port_host.cpp`: extend its `dlsym` table (`EmbedApi`, :50-75) with the value API; flags through
   `ecoFromJson`. `aot_e2e_main.cpp:476` (`ECO_AOT_FLAGS_JSON`) does the same through the producer.
2. `test/embed/{echo_host.c, kafka_host.c, bytes_host.cpp, header_check.c, header_check.cpp}`: rewrite against
   the value API. `header_check.*` checks that the header compiles as C and C++.
3. `examples/cpp-ports`:
   - `summary` (an outgoing record) is read with a cursor; `upcase` → `upcased` stays an emit; `inputEnded`
     (Int) is sent with a builder.
   - Add Appendix A (Orders) and Appendix B (Vault) as two more programs, each with an `.elm` file, a `.cpp`
     file and a Makefile target.
   - Until step 8, Orders' callback uses a snapshot builder (`eco::Builder{orderVerdict}`); step 8 switches it to
     `Builder::direct`. `writeVerdict` does not change.
   - Each program runs in `run-node-addon-tests.sh` (`node-addon/cpp-ports-example` already builds and runs
     cpp-ports) with its output compared to an expected transcript. They are built from the installed bundle in
     the Docker smoke stage, as cpp-ports is.
   - Update the README.
4. The Node addon, per its section; `embed_host.js` keeps every parity scenario. `lifecycle_host.js` and
   `echo_host.js` move to value-shaped expectations where their JSON-ness shows. Add addon-only scenarios for
   Char, a custom type, Dict, Set, Dynamic, and Bytes nested in a record. **Confirm decision 10 with the user
   before writing the custom-type and Dynamic conventions.**
5. `docker/static-build.Dockerfile:415-460, 570-580` (compiles `echo_host.c` and `bytes_host.cpp` against the
   bundle), `CMakeLists.txt:745/927/1029` (examples shipped in bundles), `docs/embedding.md` (rewritten around
   cursors, owned values and builders; a "migrating from JSON ports" section).
6. **Exit:** AOT port tests, `run-node-addon-tests.sh` (parity included), the cpp-ports example and the embed
   hosts green.

### Step 7. End-to-end coverage, measurement, close-out

1. **New E2E tests.** Elm types go in `test/elm`, so the JS backend runs them too; native-only types go in
   `test/eco-divergence`.
   - Bytes nested in a record, a list, a `Maybe` and a custom type.
   - Char.
   - Dict and Set with String, Int and tuple keys.
   - A recursive custom type.
   - An opaque package type.
   - An incoming custom value whose constructor compiled Elm never builds, matched by `case`. This pins that no
     pass assumes unconstructed constructors away (`knownCtorCase` folds only locally known constructors, and
     port types are deny-all roots).
   - Dynamic out and in.
   - Json.Value of every JSON kind.
   - Flags of each native type.
   - A DAG payload.
   - Flipped tests:
     - `PortBytesNestedNativeTest` and `FlagsBytesNativeTest` become passing E2E tests;
     - `PortProblemCharPayloadTest` gets a new `-- JS-ONLY: <reason>` directive. Parse it in
       `test/CheckPatterns.hpp` next to `-- XFAIL-NATIVE:` (:673, :827). The native harnesses skip the test and
       count the skip; `test/scripts/run-elm-e2e.js` and `run-js-e2e.js` ignore the directive, so stock Elm and
       eco's JS backend still check the `Char` rejection. `XFAIL-NATIVE` is wrong here: this divergence is
       intended, not a known bug;
     - a new native compile-error test refuses `Task` on a port (`PORT TYPE`).
2. Rerun the step-0 workloads once and compare with the baseline. Record the numbers here.
3. `design_docs/all-crashes.csv:45-54`: retire the stale `Optimize/Typed/Port.elm` rows.
4. **Exit:** green. Status becomes `partial`, with the full gate and the validate gate owed on the user's go.

### Step 8. Collections inside callbacks and the direct builder

Reworked with the user, 2026-12-07 (decision 6). After this step, a host can build any incoming value straight
into the Elm heap inside a delivery: no intermediate copy, no whole-build fallback. The design is "Collections
inside callbacks" above. Start after step 7, so that the snapshot path is complete and measured first.

**Before writing code.**
- Read HEAP_083, `StackUnwind.hpp/.cpp` (both platforms), `ThreadLocalHeap::collectStackRootsFromStackMap`
  (:1422-1511), `PauseEndHook` (:730-751), and PortRuntime's `emit` (:820-917) and subscribe flush (:961, :1015).
- TLA canary (test/tla/README.md, "The canary"): the step adds plain, eco-thread-only fields to
  `ThreadLocalHeap` (`host_boundary_`, `allowed_depth_`) and edits `collectStackRootsFromStackMap` and
  `PauseEndHook`. Neither is inside a TLA region, and plain fields do not change the census pins (M6), so the
  canary should stay green. Run it. If it fires, investigate the models it names before anything else. Record the
  reasoning in the AUDIT.md of the models that mention root collection either way.

1. **Capturing a context in a live frame.**
   - Today's `Context::Context()` captures inside its own out-of-line frame (StackUnwind.cpp:114-115, :51-52),
     which has returned by the time anyone walks from it.
   - Add `Context(NoCapture)`, and embed the platform storage (`unw_context_t` / `CONTEXT`) in `Context` instead
     of a `unique_ptr`, so a delivery allocates nothing.
   - Add `ECO_ALWAYS_INLINE void captureHere(Context&)` in a new `runtime/src/allocator/StackUnwindCapture.hpp`.
     It includes `<libunwind.h>` with `UNW_LOCAL_ONLY` (POSIX) or `<windows.h>`, and calls
     `unw_getcontext`/`RtlCaptureContext`.
   - `Cursor(Context&)` needs no change: `unw_init_local` (:128) and the Windows `CONTEXT` copy accept a context
     captured anywhere.
   - Give `test/gc-heap-tsan/stub_unwind.cpp` the same entry points.
   - **Fix the collector's own walk too:** `collectStackRootsFromStackMap` captures its local context with
     `captureHere`. The current code works only because the next calls happen at the same depth. Per the
     expose-bugs-first rule, first add a unit test that walks from a `Context()` made in a helper whose frame is
     then overwritten (a deeper call in between), and shows the walk going wrong. Then fix it.
   - Test, `test/allocator/StackUnwindTest.cpp` (new): from a three-deep `noinline` chain, a walk from a context
     captured in the middle frame (while the inner frame is running and has overwritten the stack below) visits
     the middle frame first, never the inner one, and then the outer frames, out to libc.
2. **The trampoline**, `PortRuntime::callHostWithBoundary(PortSink&, eco_value payload)`: `noinline`, no tail
   call. In order, it:
   1. constructs `Context ctx(NoCapture)` and calls `captureHere(ctx)` in its own body;
   2. if no outer delivery is active, sets `ThreadLocalHeap::host_boundary_ = &ctx` (a depth counter);
   3. makes the delivery's handle table, an `alloc::RootedElems`, and pushes the payload slot as entry 0
      (`eco_callback_payload` reads it);
   4. if outermost, assigns a new delivery id, or else keeps the outer id;
   5. opens `HostCallbackScope`, then records `allowed_depth_ = no_collect_depth_`, saving the outer value;
   6. calls the sink;
   7. on return:
      - marks this delivery's direct builders expired, unlinks their `ScannedStack`s from the scanner list and
        clears them, on the eco thread;
      - restores `allowed_depth_`;
      - closes the scope;
      - drops the handle table;
      - restores the boundary when outermost.

   Only deliveries go through it. Fills, segment callbacks and the subscribe flush do not.
3. **The walk.** In `collectStackRootsFromStackMap`:
   `Context local(NoCapture); captureHere(local); Context& c = host_boundary_ ? *host_boundary_ : local;`.
   The three callers (:815 minor, :918 major, :1139 mark-cycle start) do not change. Validate builds also assert,
   in `eco_apply_closure*` (RuntimeExports.cpp) and `Scheduler::callClosure*`, that `host_boundary_ == nullptr`:
   no Elm code runs above a boundary.
4. **`AllowCollectScope`** (Allocator.hpp, next to `NoCollectScope`). Its constructor checks, in order:
   1. `host_boundary_` is set;
   2. `no_collect_depth_ == allowed_depth_`;
   3. `!t_inFill`;
   4. the calling thread owns the heap;
   5. `pause_depth_ == 0`.

   If one fails, the calling builder call returns `ECO_BUILD_IN_FILL` (when check 3 fails) or
   `ECO_BUILD_NOT_IN_CALLBACK` (when any other check fails), without allocating. Otherwise it saves `no_collect_depth_`, sets it to 0, and restores it on exit.
   `t_inFill` (PortRuntime.cpp:119) is now also set around `eco_value_string_segments` callbacks and around the
   builders' own fills. Only direct-builder entry points open this scope. `PauseEndHook`'s HEAP_083 abort is
   otherwise unchanged.
5. **Epochs, pins, payload.**
   - `gc_epoch_` already exists (step 2.6); the trampoline now owns the delivery id.
   - The cursor check accepts any active delivery id, so a nested host call reads the outer delivery's cursors.
   - `eco_callback_payload` reads handle-table entry 0.
   - `eco_value_pin`/`eco_handle_value` use the table.
6. **The root audit.** The frames that assumed nothing collects during a host call:
   - The step-5 outgoing evaluator: it re-derives each sink's cursor from the rooted `values` slot for every sink,
     and holds no raw view across a sink. The old bytes evaluator's `view.data`/`borrowed` reuse (PortRuntime.cpp
     :216-219, :576-597) is gone with step 5. Confirm that no equivalent was reintroduced.
   - `emit`'s `blank`/`exact` (:830-845): unrooted across the fill. Kept safe by `AllowCollectScope`'s fill
     condition, not by rooting. A test proves a direct-builder call from inside an emit fill is refused.
   - The subscribe flush: owned values only, and refused by condition 2. A test proves `Builder::direct` there is
     `NOT_IN_CALLBACK`.
   - Not affected, which the review confirmed:
     - `gatherEffects` has returned before `onEffects` runs (PlatformRuntime.cpp:369-370);
     - `dispatchEffects` down to the evaluator already survives collections, because Elm-written managers
       allocate (`call_guard` :397-402, `activeBatch_`/`effectsScratch_` scanned while `dispatchActive_`
       :172-178, `callClosure4` Scheduler.cpp:285, `eco_apply_closure_eval`'s rooting).
7. **`DirectStore`.**
   - `ScannedStack` (words and kinds) is registered in the delivery's builder list, which the port root scanner
     (PORT_004) walks at every collection, kind-0 words only.
   - The scanner runs only on the eco thread inside the pause (semi-space NurserySpace.cpp:592, region
     NurseryRegion.cpp:968, parallel NurseryParallel.cpp:722 before work is shared, major and cycle t0
     ThreadLocalHeap.cpp:1100). Minors rewrite the `uint64_t&` in place; majors only mark.
   - The list is per delivery and touched only by the eco thread, never under `portsMutex_`. PORT_004 forbids
     holding that lock across an allocation.
   - Node building follows "Two builders, one API": copy the slice into a local `RootedElems`, call the helper,
     truncate, push.
   - `put_value`:
     - from a borrowed cursor: push its heap word with its kind (sharing);
     - from an owned value: materialize under the call's `AllowCollectScope`, then push;
     - from a synthetic JSON node: `json::valueOf` within the call, then push.
   - `put_bytes_fill_from`: push the source, allocate the `Bytes` (which may collect), resolve the source again
     from the stack, then run the fill with `t_inFill` set.
8. **The C API**, in `eco_value_api.inc`:
   - `eco_builder_new_direct` returns a spent builder outside a delivery, so the C++ layer adds nothing;
   - every builder call checks expiry;
   - `eco_port_send_builder` checks the port (`ECO_BUILD_WRONG_PORT` for a port other than the builder's own) and
     queues the finished root as a `Heap` `PendingSend`, rooted by the scanner and covered by the generation
     check.

   The C++ layer gets `eco::Builder::direct(port)`, `eco::callbackPayload`, `eco::Pin`, and
   `putBytesFillFrom`/`putValue` over a `Pin`. `EcoCppTest` gains `StaleValue` after a forced collection and a
   `Pin` surviving one. Switch Appendix A's Orders example to `Builder::direct`; `writeVerdict` is unchanged.
9. **Invariants.**
   - Rewrite HEAP_083: a collection inside a host callback happens only within a direct-builder call
     (`AllowCollectScope` and its five conditions), and the stack-map walk then starts at the boundary.
     Everything else in a callback stays non-collecting.
   - Add HEAP_096, "TRANSITION FRAME":
     - only deliveries use the trampoline;
     - the context is captured in the trampoline's live frame, and only the outermost one is recorded;
     - no Elm code runs while a boundary is set (validate assertion);
     - explicit roots live in thread-local arrays and need no stack walk.
   - Amend PORT_010 (direct builders, epochs and delivery ids, pins, `eco_put_bytes_fill_from`, refusal inside
     fills) and PORT_004 (scanned builder stacks, per-delivery list).

**Tests.**
- `test/embed/EcoDirectBuilderTest.cpp`:
  - every form built directly, `==` the same value from a snapshot builder;
  - a forced collection before every Nth allocation of a direct build, for N = 1, 2, 3, …, using
    `NurserySpace::requestMinor()` (NurserySpace.hpp:205), plus a forced major;
  - a borrowed cursor read after a collection is `ECO_VALUE_STALE`; `eco_callback_payload` and pins read the
    right value after it, Int-payload and Int-field pins included;
  - `put_value` from the payload shares (same address after build) and survives collections;
    `put_bytes_fill_from` survives them;
  - expiry after return; out-of-order frees of two builders;
  - `Builder::direct` in a flush callback, in an emit fill and in a segment callback is refused with the right
    code, and nothing collects;
  - off the eco thread it is `NOT_IN_CALLBACK`.
- **The transition frame, with host frames that have no unwind information.**
  - The test's callback is compiled with `-fno-asynchronous-unwind-tables -fno-unwind-tables` and reached
    through an assembly thunk with no CFI.
  - It builds directly with collections forced inside. The Elm program below it keeps a large live model across
    the port call and checks it afterwards.
  - Negative control: with the boundary disabled by a test hook, the validate build must detect the corruption
    (stale stack slots, caught by the heap validator) or abort. That proves the test bites.
  - Run under JIT and AOT, in the normal and the validate build.
- **E2E:**
  - `test/eco-divergence/src/PortDirectBuildTest.elm`: an echo whose host answers every payload with a direct
    build of a record holding the payload's bytes transformed (`put_bytes_fill_from`), a list built from the
    payload's list (`put_value`, shared), and a custom value.
  - `PortDirectBuildNamedTest.elm`: Appendix C, plus a variant that reads `in["data"]` inside the builder lambda
    and must report `eco::StaleValue`.
  - Both run with a forced collection inside every direct-builder call.
- **The root audit:** the whole E2E port suite with "collect inside every direct-builder call" and "build directly
  in every delivery" forced, in the validate build.
- **Measurement:** the step-0 workloads sent from inside deliveries with a direct builder. Run once, compared with
  step 7's snapshot numbers, and recorded here.

**Exit.**
- All of the above green, in the normal and the validate build.
- The TLA canary green, with the AUDIT.md note.
- Windows: the transition frame compiled; verifying it there may stay open (Windows is low priority).

### Step 9 (optional). External bodies: zero-copy lent memory anywhere in a value

Noted at the user's request, 2026-12-07. **Implemented 2026-12-08 on the user's go**, with the layout the
alternative below describes rather than the entry reservation: see "Step 9 as implemented" in the implementation
record. The text below is the design as planned.

**What exists.** A large `Bytes` or String is split in two (HEAP_026, HEAP_081):
- a 16- or 24-byte header object, which moves, ages and dies like any other;
- a header-less, pinned body in the large-object space.

Every read of a body goes through `largeBodyAddr`/`largeBytesData`/`largeStringChars` (Heap.hpp:604-612) or
`byteBufferView`/`flatBytesView`, enforced by `check-large-body-access.sh`. Compiled code never reads a body. The
collector tracks bodies by themselves, in `OldGenSpace::large_body_index_` keyed by address
(`LargeBodyMeta`, kinds 0 body, 1 young large object, 2 old large object). A young header's body is reached
through the minor colour (`markLargeBodySeen`; `lb_seen` in NurseryParallel.cpp:309, 846 and
NurseryRegion.cpp:512) and freed by `sweepNurseryLargeBodies`. `promoteLargeHeader` hands it to the major
collector and sets kind 2 (:7323); region tenure does the same (`lb_promoted`, NurseryTenure.cpp:137, 1115). An
old body dies through `losSweepAtMarkEnd` (OldGenSpace.cpp:7003-7018), `retireDeadLargeBodies` (:1767-1782)
and `classifyBlocksAfterMark` (:1798-1811), all of which look up the LOS block by address
(`contains(body) ? blockIdFor(body) : NO_BLOCK_ID`), then `freeLargeBodyCell`. Marking reaches a body through
`greyHPointer`, which returns early for any address outside the heap (:3168).

**The idea.** An external body is a body whose bytes live in memory someone else owns: a host buffer, or a
region of snapshot memory.
- A body word cannot hold a host address: it keeps 43 bits, and must be 8-aligned. So it points at an
  `ExternalBodyEntry`, kept in its own reservation below `HPOINTER_ADDRESS_LIMIT`.
- There is one entry per header, as with today's bodies.
- Each entry references a shared, refcounted `ExternalBuffer { data, length, release, ctx, refs }`.
- `largeBodyAddr` gains one range test: an address in entry space returns `entry->buffer->data`.
- The collector's body bookkeeping keys on the entry address. "External" is a separate `bool` in
  `LargeBodyMeta`, not a new kind: kinds 0 and 2 still describe its age, and `promoteLargeHeader` and
  `retireIndexEntry` (:7267) keep branching on kind.
- Marking: an entry-space mark bitmap, one bit per entry, set atomically in `greyHPointer` *before* its
  `isInHeap` filter. The serial, parallel and concurrent markers all go through it. Entries made during a mark
  cycle are allocated black.
- Freeing: every place that frees an unreached body gets an external branch that drops the buffer reference and
  never touches LOS metadata. That is `sweepNurseryLargeBodies`, the HEAP_084 deferred frees (:4885, :7396),
  `losSweepAtMarkEnd`, `retireDeadLargeBodies`, `classifyBlocksAfterMark` (skip), `freeLargeBodyCell` (a no-LOS
  branch), and the OldGenSpace reset (:430-433), which must release every external buffer.
- Writing: body writers (`BlankString`/`BlankByteBuffer` HeapHelpers.hpp:464, 1548, BytesOps.cpp:30,
  `tryAllocByteBufferNoCollect` ThreadLocalHeap.cpp:619, emit's shrink) assert they never get an external body.
  The accessors gain a const read path.
- An alternative, to weigh before starting: put entries in LOS raw cells, so marking and freeing come free and a
  header bit replaces the range test. The cost is that a snapshot header could no longer point at one, since
  snapshots never point into the heap (HEAP_095).
- When the last reference drops, `release(ctx)` is queued and run once, at the scheduler's next safe point:
  never in a pause, never in a callback, never under a runtime lock.

Snapshots are heap layout, so a snapshot header can point at an entry too. Retain and materialize then copy only
the header and take a reference.

**What it buys.**

| Case | Copies before | After |
|---|---|---|
| Whole-`Bytes` port, `eco_port_send_buffer` (lent) | 1 | 0 |
| `Bytes` nested in a value from host memory, snapshot builder | 2 (`put_bytes`) | 0 (`put_bytes_lent`) |
| The same, direct builder | 1 | 0 |
| Large leaves written into a snapshot (`put_bytes_fill`, big Strings) | 1 at drain | 0 (the snapshot's run is handed over) |
| Forwarding a retained value that holds external bodies | the body is copied | references only |

**API.** `eco_put_bytes_lent(b, data, n, release, ctx)` and `eco_put_string_utf16_lent(b, units, n, release,
ctx)`, for any builder and any position. Payloads below the large-object threshold are simply copied.
`eco_port_send_buffer` becomes zero-copy.

**The host's contract.**
- Lent memory stays valid and unchanged until `release`.
- The program, not the message, decides when release comes. A `Bytes` kept in the model holds the buffer for as
  long as the model keeps it.
- Release runs exactly once, on the eco thread or on the thread that dropped the last snapshot reference. That
  widens today's "eco thread" promise for lent buffers; docs/embedding.md must say so.
- A refused send or build never calls it.
- `ECO_CHECK_LENT=1` (debug, opt-in) checksums lent memory at lend and at release.

**Costs and risks.**
- It changes TLA-modelled collector code: the regions `OGH.LargeBodyMeta`, `OGS.sweepNurseryLargeBodies`,
  `OGS.freeLargeBodyCell`, `OGS.retireDeadLargeBodies` (models M1, M5, M8), `OGS.markLargeBodySeen` (M5),
  `OGS.registerLargeBody` (M3, M5, M8) and `OGS.classifyBlocksAfterMark` (M1, M8). Also `greyHPointer` and
  `losSweepAtMarkEnd`, which have no region but are what M1 and M5 describe. The models come first.
- External bytes must count toward HEAP_079's direct-allocation debt. Otherwise garbage headers too small to
  trigger a minor would pin host memory indefinitely.
- The validate-build address checks and the `check-large-body-access.sh` allow-list need the entry space.
- Not covered: turning heap-owned bodies external on retain. That means rewriting a live header's body word under
  the concurrent marker. Leave it out unless outgoing retains of large data prove to matter.

**If adopted, the order.**
1. Read the TLA models the change touches; update them, with AUDIT.md entries, before any code; re-pin the
   canary.
2. The entry reservation and `ExternalBuffer`.
3. The accessor branch.
4. The collector's external flag, entry mark bitmap and free branches; the release queue; debt accounting.
5. Snapshot and materialize hand-over.
6. The API.

Tests (`test/allocator/ExternalBodyTest.cpp`, plus E2E in eco-divergence):
- lifetimes through minor collection, promotion, major collection and compaction;
- a lent `Bytes` kept in the model, released only when the model drops it;
- the release count and thread;
- `ECO_CHECK_LENT` catching a write;
- pressure: lend 10 GiB as 1 MiB garbage messages, and the resident set stays bounded;
- all in the validate build.

Measure against step 8's numbers and record them here.

## Implementation record (2026-12-07/08)

Steps 0-8 were implemented in one pass; step 9 was left out, as decided, then implemented on the user's go
(2026-12-08; "Step 9 as implemented" at the end of this section). What differs from the text above, and what
was found on the way:

- **Steps 1-3** as planned, with these deviations: the validate-only snapshot-child aborts in NurseryRegion,
  NurseryParallel and NurserySpace::evacuate were not added (materialize checks every object it makes in validate
  builds); snapshot memory is one pointer list of objects in refcounted 64 KiB-granule chunks, not three tiers with
  post-order offsets; `buildElmArray`/`dictFromSorted` were not templated: SnapshotStore makes the same shapes.
- **Step 4** (compiler, by an agent): as planned. `typedGraphFormatVersion` 8; wipe `eco-stuff` and `~/.eco`'s
  typed artifacts after it.
- **Step 5:** PortRuntime, PlatformRuntime flags, the registration kernels, `__eco_program_info` (EcoToLLVMGlobals
  `createProgramInfo`), the host API with every JSON and bytes-channel function deleted, `eco_port_api.inc` (the port
  C functions written once, weak in the runtime and strong in the embedding library, as `eco_value_api.inc`), the
  JSON entry points of JsonExports.cpp deleted (licence re-audit rows). `eco_app_stop` is allowed from a callback (it
  only sets a flag and briefly takes the scheduler mutex, as a send does). The JIT harness's echo keeps the value when
  `echoOut` and `echoIn` have the same type and goes through the test JSON driver otherwise; a refusal ends the run
  with exit 1 (CoreIssue1043). Flags reach JIT programs through `PlatformRuntime::setFlagsProducer`.
- **Step 6:** the AOT port host reaches the API through a dlsym table that also backs the JSON driver (`ECOJSON_CALL`)
  and the step-8 hosts (`ECOH_CALL`). The Node addon converts per element, except at `Json.Value` positions, which go
  through JSON text in both directions (`JSON.stringify`/`JSON.parse`, with shared arrays and objects rendered once):
  per-node N-API calls made a shared DAG 3.2x slower than the old path. Addon-only scenarios:
  `test/embed/native_values_host.js` with `NativeValuesService.elm`. Examples Orders (Appendix A, a direct builder
  since step 8) and Vault (Appendix B) are in `examples/cpp-ports` and run in `run-node-addon-tests.sh`.
  **Decision 10's conventions were implemented as proposed and are not yet confirmed with the user.**
- **Step 7:** new E2E tests PortCharEchoTest, PortDictSetEchoTest, PortCustomEchoTest (recursive, Bytes inside,
  `Time.Posix`), PortUnbuiltCtorTest, FlagsNativeTypesTest, PortTypeTaskTest (PORT TYPE), PortEchoDagTest (test/elm),
  PortDynamicEchoTest (test/eco-system); PortBytesNestedNativeTest and FlagsBytesNativeTest flipped (the flags one
  uses `Maybe`, since the JSON driver cannot carry Bytes); `-- JS-ONLY:` added (CheckPatterns.hpp `hostSkipReason`).
- **Step 8:** as planned, with: the direct store's stacks (`dyn::ScannedStack`) register themselves in a thread-local
  list for their lifetime, so the builder front end's temporary stacks are scanned too, not only the builder's own;
  `put_bytes_fill_from` keeps its source on the builder's stack across the allocation (also for the snapshot and heap
  stores); the test hook `ECO_TEST_DIRECT_COLLECT=N` / `embedapi::setDirectCollectForTest` collects before every
  allocation of the direct store and after every call (not after `finish`). The C++ layer's `Builder::direct`,
  `callbackPayload`, `Pin` exist; the E2E hosts (`test/support/DirectHarness.hpp`) use the C API so that the AOT host
  serves them too. Unit tests: `test/platform/PortDirectTest.cpp` (equality with snapshot builds under forced
  collections, sharing, stale and pinned cursors, expiry, out-of-order frees, IN_FILL in emit fills and segment
  callbacks, NOT_IN_CALLBACK off thread and outside deliveries, WRONG_PORT) and `test/allocator/StackUnwindTest.cpp`.
  **Finding:** a port is delivered from the scheduler loop inside `initWorker`, below only `main`'s Elm frame, and no
  Elm frame holds a live stack-map root across a delivery; so a stack walk that stopped at a host frame with no unwind
  information would lose nothing today. PortDirectBuildNoCfiTest (an assembly thunk with no CFI) passes with the
  transition frame, and its negative control (`ECO_TEST_NO_HOST_BOUNDARY=1`, the walk ignoring the boundary) passes
  too: it cannot bite in this architecture. The boundary keeps the walk right for any future delivery from inside
  Elm code. Not done: the validate-build runs of the step-8 tests (owed with the validate gate), EcoCppTest's
  StaleValue/Pin cases (the C API equivalents are in PortDirectTest), the AOT run of the NoCfi test (JIT harness
  only).

**Measurements** (one run each, against the step-0 baseline; µs per round):

| Workload | JSON echo | value echo | JSON rebuild | snapshot rebuild | direct rebuild | Node JSON | Node value |
|---|---|---|---|---|---|---|---|
| rows (100k records) | 186,358 | 3,288 | 244,018 | 71,143 | 69,775 | 246,039 | 229,097 |
| doc | 333 | 6.7 | 441 | 244 | 193 | 466 | 648 |
| ascii 1 MiB | 1,433 | 27 | 4,183 | 3,797 | 2,226 | 7,606 | 3,696 |
| unicode 1 MiB | 4,325 | 42 | 5,584 | 2,754 | 2,471 | 9,632 | 1,302 |
| blob 64 MiB | 15,471 | 15,655 | 15,215 | 15,202 | 16,106 | - | - |
| dag (depth 20) | 183,462 | 2,626 | 184,764 | 2,653 | 2,589 | 356,635 | 515,881 |

The Node addon is slower than the old path on `doc` (+39 %, per-element N-API calls on small records) and on `dag`
(+45 %, building a million JSON nodes through builder calls rather than parsing into the heap); both are follow-ups.

### Step 9 as implemented (2026-12-08)

**Layout: the alternative, not the entry reservation.** The design above puts entries in a reservation of their own,
with an entry mark bitmap set in `greyHPointer` before its `isInHeap` filter, external branches in every free path
and changes to the TLA-modelled marking. The alternative it lists was weighed first and taken, because it changes
none of that:
- An entry (`ExternalBodyEntry { data, buffer }`, Heap.hpp) is a header-less **raw LOS cell**
  (`OldGenSpace::allocateExternalEntry`: `allocateRawCell` then `registerLargeBody`, kind 0, owned). To every
  collector it is a body: marked by `greyObject`'s no-push arm, coloured, promoted (re-kinded) and freed by
  address, never moved. No pinned TLA region changed.
- The header bit is `kLargeExternalFlag`, bit 0 of `header.refcount` on the two large header tags. The accessors
  (`largeBodyAddr`, hence `largeStringChars`, `largeBytesData`, `flatStringChars`, `byteBufferView`) read
  `entry->data` when it is set. **Found on the way:** compiled code also reads a large body, inline, in EcoBackend's
  `expandStringDataMarkers` (`largeBody`, plans/eco-span-04), which HEAP_081's "compiled code never reads a body"
  did not mention; it now loads the entry's first word unconditionally (a body is at least 8 bytes) and selects it
  by the flag. HEAP_081 is corrected.
- The cost the plan named: a snapshot header cannot point at a heap entry. It does not need to: a snapshot's
  external header points at an entry in **snapshot memory** (`snapshot::externalEntry`), which the snapshot holds
  a reference for (`Snapshot::externals`); retain and materialize each make their side's entry and take a
  reference. An entry costs a 1 KiB LOS granule in the heap, 16 bytes in a snapshot.
- The one collector change: `freeLosCell`, through which every heap entry dies (minor sweep, deferred frees,
  `losSweepAtMarkEnd`), drops the entry's reference when the cell is in `OldGenSpace::external_.cells`; the
  `OldGenSpace` destructor drops what is left and runs the releases. `OldGenSpace::reset` is unused and was left
  alone. The external flag is in that side map, not in `LargeBodyMeta`.

**Release.** `ext::Buffer` (ExternalBody.hpp/.cpp) is the refcounted record. The last reference dropped on a thread
with a heap queues the release (and always from the collector, `unrefFromCollector`); on any other thread it runs
there. The queue runs from the event loop as a Scheduler async source plus a stop hook, which
`PortRuntime::ensureExternalReleases` installs (with the ports, and at `initWorker` for flags) rather than the
Scheduler constructor, because Scheduler.cpp is licence-pinned to six kernels. A lend refused by its call is
disarmed (`ext::disarm`) and never released; that is how "a refused send or build never calls it" was read: per
call. A lend accepted by a builder that is later dropped unfinished is released.

**Sources.** `eco_put_bytes_lent` and `eco_put_string_utf16_lent` (C), `Builder::putBytesLent` / `putStringLent`
(C++, with a raw release or an owner object moved to the heap), for snapshot and direct builders alike
(`BasicBuilder::putBytesLent` / `putStringUtf16Lent`, each store's `lent()`); below the large-object threshold the
value is copied and the lend released at once. `eco_port_send_buffer` with a release makes a large payload external
at drain (`Port::sendBuffer(std::vector&&)` too, and an emit's off-heap fallback, whose malloc'd buffer is freed at
the release). Retain of an external value shares it. **Hand-over:** a large body of at least
`SnapshotSpace::kOwnChunkMin` (256 KiB) that a snapshot builder writes (`put_bytes_fill`, a long String) or a
retain copies goes into a chunk of its own (`Snapshot::ownBodies`), and materialize makes it an external body whose
buffer holds a reference on that chunk instead of copying it. Below 256 KiB a chunk's 64 KiB rounding would waste
too much, so those bodies are still copied. Not done, as the plan said: making a heap-owned body external at
retain.

**Accounting.** `allocExternalLarge` adds the entry and the payload to the HEAP_079 debt. Promoted external bytes
(`promoteLargeHeader`) count as allocation since the last major in the garbage-fraction and live-budget triggers
(`external_promoted_since_major_`, reset in `losSweepAtMarkEnd`), so promoted garbage that holds host memory brings
a major. `ECO_CHECK_LENT=1` hashes (FNV-1a) host-lent memory at the lend, at delivery for `eco_port_send_buffer`,
and again at the release.

**TLA.** No model change: the canary fired on SnapshotSpace.cpp's census (the hand-over's chunk reference, M1) and
on the P6.M16 grep (`post_sweep_live_bytes_` in the triggers, M4), and the new files got census pins (M1, M8);
AUDIT.md entries in M1, M4 and M8 give the reasoning. `tla-check` was not run (no spec changed).

**Tests.** `ExternalBodyTest` (10 cases in the isolated LargeBodyChurn suite): a dead young value released from the
queue and not inside the minor; a kept value through six minors (promotion), majors and release only at the major
after it is dropped; a compaction around an old external value; a lent String read through `forEachSegment`; retain
and materialize sharing the buffer, released after the snapshot, the original and the copy are all gone; the
own-chunk hand-over (no copy, the chunk alive after the snapshot, freed with the heap value); builder lends refused
(type, null address, spent builder: no release), small (copied, released), large into a snapshot and dropped
unfinished; release on a host thread; ECO_CHECK_LENT (a forked child aborts after a write, and passes without one);
10 GiB lent as 1 MiB values that die young (at most a few hundred buffers alive at once). E2E
`test/eco-divergence/src/PortBytesLentTest.elm` (JIT and AOT, host in test/support/DirectHarness.hpp): 64 KiB lent
through `eco_port_send_buffer`, a direct builder and a snapshot builder sent as an owned value, kept in the model
across a collection (none released), two dropped (two released), all dropped (three), then a lent 20000-unit String
read by compiled code and the String kernels and released after it is dropped. **Found while writing it:** the
message that carries a value is a root while it is dispatched, so a collection forced from the update that
received it does not free it yet; the test lets one round pass. Also run: every `Port` test (JIT 49, AOT 46), the
String (234), Bytes (102) and Large (34) filters, Snapshot, EcoValue, EcoBuilder, EcoJsonDriver, EcoCpp,
StackUnwind, TypeGraph, Dynamic, JsonKernel, LOS (54), span (120), the Node addon suite and the header checks.
**Found on the way:** `check-large-body-access.sh` failed on SnapshotStore.cpp, which writes body words and has
done so since step 3; it is now on the allow-list.

**Measurements** (one run each, µs per round; `share` is a new benchmark mode: Bytes are retained and sent back as
they are, every other workload as in `echo`):

| Workload | echo | rebuild | direct | share |
|---|---|---|---|---|
| rows | 3,187 | 72,140 | 68,972 | 3,043 |
| doc | 6.9 | 246.6 | 196.4 | 6.7 |
| ascii 1 MiB | 25.6 | 3,554 | 2,239 | 27.8 |
| unicode 1 MiB | 42.8 | 2,621 | 2,518 | 40.6 |
| blob 64 MiB | 14,774 | 14,380 | 14,758 | 2,467 |
| dag | 2,586 | 2,654 | 2,607 | 2,628 |

Everything but `share` matches step 8 (the blob's echo, rebuild and direct rounds still copy, through the emit).
The 64 MiB blob in `share` costs nothing per round: the host lends it once, and every round's retain and delivery
share that buffer. The 2,467 µs is the host's 64 MiB seed fill, inside the timed region, over 20 rounds: 220
rounds take the same 60 ms in total (`echo`: 289 ms for 20 rounds, 2,488 ms for 220, 11 ms per round).

### Gates (2026-12-08)

Full gate (wipe, `full`, elm-tests, bootstrap, `run-aot-e2e`, `run-js-e2e`, kernel overrides, `stress`) and the
ECO_HEAP_VALIDATE gate (build-validate build, `check`, `stress`), on the user's go. Green after these fixes, each
re-gated:
- **Static TLS over budget** (`check-static-tls.sh`: 1,232 B of 1,024, 1,405 in build-validate): the per-thread
  scratch the JSON plan (plans/json-value-native-representation.md) put in function-local `thread_local`s in
  JsonExports.cpp (`JsonScratch`) and JsonMapping.cpp (the sentinel cache) moved to the heap behind one
  `thread_local` pointer each; licence re-audit rows for the 33 JSON kernels pinned to JsonExports.cpp. Now 814 B
  and 987 B. This plan's own thread-locals add about 37 B.
- **HEAP_046 in the effect dispatch** (validate only, G1 at PlatformRuntime.cpp `listFromEncoded`): since step 4 an
  outgoing port's Fx_Leaf value is the payload, so an Int, Float or Char port put boxed primitives in the cmd list
  handed to onEffects (6 E2E tests aborted: PortEcho, PortEchoInt, PortEchoFloat, PortCharEcho, CmdBatchOrder,
  PortBytesLent). The list now stores them unboxed with their kind (`arrayKindOf`, `convertToKind`,
  `listFromUnboxables`) and PortRuntime's `gatherList` boxes them again. PORT_002 amended.
- **PortDynamicEchoTest** (step 7) ran in the JS E2E, where Dynamic is no port payload: `-- SKIP-JS`. The
  `run-js-e2e` target exits 0 with a failed test, so only the log showed it.
Also found and fixed: a stale per-project cache (`examples/cpp-ports/eco-stuff`, from before `typedGraphFormatVersion`
8) failed `eco-system-examples` as "CORRUPT CACHE" (the gate's wipe now clears `examples/*/eco-stuff`); and the
pre-existing flaky property "Size class and class-to-size are consistent" (OldGenSpaceTest.cpp), which expected no
class above 256 B although medium classes exist, failed when RapidCheck drew 257; the test now expects a medium class.
Final counts: unit + JIT E2E 3,374/3,374, AOT 1,608 (10 skipped), JS eco-system 277 (15 skipped), elm-conformance
69, elm-tests 22,511, overrides 31, stress 115, bootstrap green, build-validate unit + E2E 3,375/3,375 and stress
115/115 with no `[heap-validate]` line but the validators' 6 negative controls, Node addon, driver CLI and MAX smoke
all passed.

## Constraints and limits

- Type ids are per build, so an owned value is meaningful only in the process that made it. Persisting or
  transmitting it needs a serialization, which is out of scope; the snapshot is its natural starting point.
- Snapshot objects are read only through the cursor and the runtime's readers. Nothing may change their
  structure.
- Snapshot space is a 64 GiB reservation. A build or retain that does not fit fails with a reason. Document this
  in docs/embedding.md.
- Building off the eco thread, nested `Bytes` below 256 KiB cost one copy from snapshot to heap on the way in;
  from 256 KiB the snapshot's chunk is handed over (step 9). Inside a delivery, a direct build avoids the copy, and
  so does `eco_port_emit` to a whole-`Bytes` port (zero copies). Lent memory (`eco_put_bytes_lent`,
  `eco_put_string_utf16_lent`, `eco_port_send_buffer`) is never copied when large (step 9). Retaining a large body
  the heap owns still copies it.
- Inside a callback, a raw pointer obtained from a cursor (a Bytes span, a String segment) is valid only until the
  host's next direct-builder call. The epoch check catches stale cursors, but cannot catch raw pointers the host
  already holds. `eco_put_value` and `eco_put_bytes_fill_from` are the safe ways to read while writing.
- A direct build holds the program paused at the port for as long as the host takes, as any callback does.
- Native-only payload types make a program native-only, which is decision 1's intended consequence.
- Windows keeps its current level of embed support: no weak runtime copies, so the JIT test path is Linux/macOS.
  The transition frame is compiled for Windows (`RtlCaptureContext`) but may stay unverified there.

## Not verified

- That json step 7.2 leaves every port payload type in a form the `SnapshotStore` writes. The step-3 tests compare
  materialized values with compiled Elm values, form by form.
- The Node workload: N-API per-element conversion against `JSON.parse` for large arrays. Step 0 records it and
  step 7 compares.
- That the 2 KiB small-snapshot tier does not pin memory under long-lived tiny snapshots. Step 1 has a test that
  frees out of order.
- That every runtime frame between the boundary and the Elm frames can be rooted without restructuring the effect
  dispatch. Step 8.6 audits it; the forced-collection E2E run proves it.
- That libunwind's `unw_init_local` accepts a context captured in an outer, still-live frame while inner frames
  run, on every supported libunwind (the system one on macOS, the vendored or system one on Linux). The review
  found nothing against it (the cursor copies the context; `__unw_getcontext` records its caller), and step
  8.1's test proves it per platform.
- That the collector's current walk from a returned `Context()` frame (StackUnwind.cpp:114-115, used at
  ThreadLocalHeap.cpp:1444-1445) has never produced a wrong root. Step 8.1 adds the test that would show it,
  then fixes the capture.
- That N-API per-element conversion keeps the Node addon at least as fast as today's `JSON.parse` for large
  arrays (step 0 measures, step 7 compares).

## Review log

**Second adversarial review, 2026-12-07 (after the rework and the C++ layer).** Two reviews, of the GC side
against the code and of the API with compile probes. What changed:

*Collector and stack walk.*
- The collector's own stack walk already starts from a returned constructor frame (`Context()`). Step 8.1 now
  adds `captureHere`, fixes both uses, and adds the test that exposes the old one first.
- Collection is allowed only under five conditions (`AllowCollectScope`), never inside emit's fill (which holds an
  unrooted Bytes), builder fills, segment callbacks, or a subscribe flush. Only deliveries use the trampoline.
  Nested host calls keep the outer delivery id.
- `ScannedStack` and the pin table keep slot kinds, so unboxed words are never scanned as pointers. The pin table
  is a `RootedElems`.
- `put_value` of a borrowed source into a direct builder shares the heap word: zero copy.
- The root audit is narrowed to the port-runtime frames; the effect-dispatch frames already survive collections.
- The helpers' two rooting contracts are spelled out; `DirectStore` copies a slice into a local root for each
  call. The tree-shaping algorithms, not just `buildElmArray`, are templated on `Store`.
- Step 9: a promoted external body would have leaked (old bodies die through `losSweepAtMarkEnd`,
  `retireDeadLargeBodies` and `classifyBlocksAfterMark`, and `greyHPointer` skips non-heap addresses). External
  is now a flag with its own mark bitmap and free branches. The list of TLA regions is complete, and writers
  assert they never get an external body.

*API.*
- One return convention per function family; `ECO_VALUE_NOTHING`; `eco_iter_next` returns 1, 0 or a negative
  code.
- New `ECO_BUILD_*` codes, for every C++ `BuildStatus` and for misuse. `eco_builder_new_direct` returns a spent
  builder instead of NULL. Errors from consuming calls come through `eco_last_build_status`/`eco_last_error`.
- `_n` (pointer, length) variants of every name parameter; UTF-16 JSON strings and keys. `eco_put_*` scalars are
  accepted at `Json.Value` positions.
- `eco_type_print`/`eco_type_lookup`/`eco_type_count`, for Dynamic in the Node addon and the JSON driver.
  Segment encodings are UTF-16, ASCII or UTF-8.
- The `eco_value` layout is specified, so it fits 64 bytes with no allocation.
- The C++ `put` overload set is now constrained templates: the probe found `long long`, `size_t` and `char32_t`
  ambiguous, and `u"..."`, pointers and by-value lambdas silently becoming Bool. `field`/`entry` reject class
  arguments that are not builder functions. `putBytesFillFrom` gains a `Value` overload. `Field`'s cache is keyed
  on the graph generation.

*Consistency.*
- Materialize may run inside a direct-builder call. PORT_004 has builder roots after step 8. "Four ways".
- Copy counts are corrected in "Forwarding", the constraints and Appendix B. `eco_port_kind`'s codes are a
  breaking change. Paths start at `_`.
- Step ordering fixed:
  - the `Port` constructor of `eco::Builder` moves to step 5;
  - step 2 gets a borrowed-cursor test hook and runs the TLA canary;
  - the fixture graph gains Appendix A's types;
  - step 1 gets the out-of-order chunk test.
- Flags: the Environment row, and the producer's signature and failure. The JSON driver's conventions for the
  native-only types. Flush callbacks are documented. Appendix B no longer hangs or races at exit.

**Rework with the user, 2026-12-07 (after the review below).** The user asked for zero-copy incoming values for
general ports, as for Bytes, with the safety model kept. Changes:
- Decision 6 changed: direct builders inside callbacks may collect, made safe by a transition frame and
  epoch-checked cursors.
- Step 8 rewritten: no longer optional or no-collect, and no whole-build refusal.
- New design section "Collections inside callbacks"; new API: `eco_builder_new_direct`, `eco_builder_status`,
  `eco_value_status`, `eco_callback_payload`, `eco_value_pin`/`eco_handle_value`, `eco_put_bytes_fill_from`,
  `eco_put_ctor`.
- The snapshot and direct builders share one front end and one API.
- Epochs are added to cursors from step 2.
- Invariants: HEAP_083 rewritten, HEAP_096 added (in step 8).
- Step 9 added as optional and undecided: external bodies (lent memory anywhere in a value, zero-copy).
- The C++ layer is specified ("The C++ layer"): reads throw, builders keep a sticky error, and the subscription
  thunk catches exceptions.
- API fixes from the worked examples:
  - `eco_put_ctor` for nullary constructors;
  - read failure codes and `eco_last_value_status`;
  - `eco_type_field_index`/`eco_type_ctor_index` and `eco::Field` for cached field reads;
  - `putBytes`/`putBytesFill` named apart from `put`;
  - `ECO_BUILD_CANCELLED`;
  - `SendResult` becomes a struct with a message;
  - the `eco_app_stop`-in-callback question goes to step 5.
- The worked examples are kept as Appendix A-C and become programs and tests in steps 6 and 8.

Adversarial review of the first draft, 2026-12-07, against the code: compiler, allocator, and port runtime with
its hosts. What changed:

**Address space.**
1. Lent host buffers cannot be snapshot bodies. `LargeByteHeader::body` is an HPointer that keeps 43 bits
   (`hpToAddr`), and host memory sits above 2^43 and may be misaligned. Lent buffers now exist only for whole
   `Bytes` payloads (decision 7).

**Readers and copying.**
2. In validate builds every `resolveFast` asserts heap-or-permanent, so every snapshot read would abort. The asserts
   now accept snapshot space.
3. "No lazy writes on read" contradicted the hash-slot fills of HEAP_088/090. They are now allowed, as HEAP_036
   allows them for permanent space.
4. `eco_caf_promote`'s walk visits large bodies as children (HEAP_081), and its order is pre-order. Retain now
   uses a post-order policy that copies bodies raw.

**Materialize and the builder.**
5. The "fast path, then slow on first refusal" materialize lost unrooted objects. There is now one rooted
   algorithm. (The later rework allows it inside a direct-builder call as well; see decision 6.)
6. The builder did not check types beyond slot kinds. An expected-type tracker is added.
7. `dyn::Builder` cannot exist off the eco thread (`RootedSlots`, LIFO range records). The value stack is
   templated as well.
8. Builder heap leaves contradicted "snapshots never point into the heap". They are removed.
9. No validator check enforced "the heap never points into snapshot space" in region mode. One is added.

**Host API.**
10. `eco_value` (4 words) and `eco_iter` (8 words) were too small (`tg::View` 96 B, `DictCursor` 1 KiB,
    `json::Cursor` 1.6 KiB). They are now 8 words and heap-allocated.
11. Types were not available before start: the graph registers on the eco thread, and the weak schema symbol is
    absent on Windows. There is now a strong `__eco_program_info`, an atomic `g_graph`, and a JIT flags producer.
12. The release timing of lent buffers in refcounted snapshots was wrong. That case is gone.
13. The snapshot root was a word; it is now a `tg::Slot` (unboxed roots).
14. Environment flags still decoded JSON. They now use `System.environmentInit` and `registerFlagsInit`.
15. Small API errors fixed: `eco_owned_unref` name clash, JSON kind numbering, ownership on refusal,
    `const`-ness of flags.

**Inventory.**
16. The step-0 list was wrong. eco-system has no port test, one echo pair differs (1043), and the 115 `StressFlags`
    programs were missing. It is now corrected.

**Compiler.**
17. Type ids made while generating `@__eco_register_ports` were outside the type table, which `generateTrailer`
    builds first. Ids are now pre-registered.
18. The bare leaf with `paramType` broke the kernel ABI for Int/Float/Char payloads. It is now typed
    `MVar CEcoValue`.
19. `PORT TYPE` had no path to the user. There is now a string error with an `Exit.elm` branch, naming the port.
20. The cache bump was in the wrong place: `LocalOpt.Error` is in-process only. `typedGraphFormatVersion` bumps
    instead (TOpt port nodes change).
21. The flags decoder node cannot go: Environment uses it. It is kept for Environment only.
22. The native flags check lives in `LocalOpt.Typed.Module.addDefHelp`, not Canonicalize. It now passes the
    native target.
23. `decoderSpecId` and its demand, prune and remap sites were missing from the deletions. They are added.
24. Constructor shapes of nested-only payload types were never computed. The shape closure is extended, and fixes
    the same gap for Dynamic witnesses.
25. Licence pins: PlatformExports.cpp and JsonExports.cpp need re-audit rows.
26. TLA canary pins: SnapshotSpace, `g_graph`, the moved PermanentSpace walk.
27. Files missed by the first draft are now listed: KernelExportsTest K20, JsonKernelTest, the Dockerfile, the
    bundle example lists, the theory docs, `all-crashes.csv`.

## Appendix: worked examples (the target API)

These are the target shape of the API after step 8. Step 6.3 makes the first two real programs under
`examples/cpp-ports/` (Orders, Vault), built in CI and run by `run-node-addon-tests.sh`. docs/embedding.md is
written around them. The third becomes an E2E test in step 8.

### A. A record out, a custom type back (Orders)

```elm
port module Orders exposing (main)

import Platform


type alias Line =
    { sku : String, quantity : Int, unitPrice : Float }


type alias Order =
    { id : Int, customer : String, lines : List Line, coupon : Maybe String }


type Reason
    = OutOfStock String
    | OverLimit Float


type Verdict
    = Accepted { orderId : Int, total : Float }
    | Rejected Int Reason
    | Held Int (List String)


port submitOrder : Order -> Cmd msg


port orderVerdict : (Verdict -> msg) -> Sub msg


port finished : Int -> Cmd msg


type alias Model =
    { pending : Int, accepted : Int }


type Msg
    = GotVerdict Verdict


orders : List Order
orders =
    [ { id = 1, customer = "ada", lines = [ { sku = "apple", quantity = 3, unitPrice = 0.5 } ], coupon = Nothing }
    , { id = 2, customer = "bob", lines = [ { sku = "pear", quantity = 1, unitPrice = 2.0 } ], coupon = Nothing }
    , { id = 3, customer = "cy", lines = [ { sku = "plum", quantity = 2, unitPrice = 400.0 } ], coupon = Nothing }
    , { id = 4, customer = "dee", lines = [ { sku = "apple", quantity = 1, unitPrice = 0.5 } ], coupon = Just "VIP10" }
    ]


main : Program () Model Msg
main =
    Platform.worker
        { init = \() -> ( { pending = List.length orders, accepted = 0 }, Cmd.batch (List.map submitOrder orders) )
        , update = update
        , subscriptions = \_ -> orderVerdict GotVerdict
        }


update : Msg -> Model -> ( Model, Cmd Msg )
update (GotVerdict verdict) model =
    let
        _ =
            Debug.log "verdict" verdict

        next =
            { pending = model.pending - 1
            , accepted =
                case verdict of
                    Accepted _ ->
                        model.accepted + 1

                    _ ->
                        model.accepted
            }
    in
    ( next
    , if next.pending == 0 then
        finished next.accepted

      else
        Cmd.none
    )
```

```cpp
#include <eco/eco_embed.hpp>

#include <cstdio>
#include <future>
#include <optional>
#include <string>
#include <unordered_map>

namespace {

const std::unordered_map<std::string, int64_t> kStock{{"apple", 10}, {"pear", 0}, {"plum", 3}};
constexpr double kCreditLimit = 500.0;

eco::Port submitOrder{"submitOrder"};
eco::Port orderVerdict{"orderVerdict"};
eco::Port finished{"finished"};

const eco::Field kId{"id"}, kLines{"lines"}, kSku{"sku"}, kQuantity{"quantity"}, kUnitPrice{"unitPrice"},
    kCoupon{"coupon"};

// What C++ decided, in C++ terms. Reading ends before building starts.
struct Decision {
    enum class Kind { Accepted, OutOfStock, OverLimit, Held } kind = Kind::Accepted;
    int64_t id = 0;
    double total = 0.0;
    std::string detail;   // the SKU, or the hold note
};

Decision decide(const eco::Value& order) {
    Decision d;
    d.id = order[kId].asInt();
    for (const eco::Value& line : order[kLines].elements()) {
        std::string sku = line[kSku].asString();
        const int64_t quantity = line[kQuantity].asInt();
        const auto stock = kStock.find(sku);
        if (stock == kStock.end() || stock->second < quantity)
            return {Decision::Kind::OutOfStock, d.id, 0.0, std::move(sku)};
        d.total += static_cast<double>(quantity) * line[kUnitPrice].asFloat();
    }
    if (d.total > kCreditLimit) {
        d.kind = Decision::Kind::OverLimit;
    } else if (std::optional<eco::Value> coupon = order[kCoupon].maybe()) {
        d.kind = Decision::Kind::Held;
        d.detail = "coupon " + coupon->asString() + " needs approval";
    }
    return d;
}

// Writes a Verdict from plain C++ data, so it fills a direct or a snapshot builder alike.
void writeVerdict(const Decision& d, eco::Builder& v) {
    switch (d.kind) {
    case Decision::Kind::Accepted:
        v.ctor("Accepted", [&](eco::Builder& a) {
            a.record([&](eco::Builder& r) { r.field("orderId", d.id).field("total", d.total); });
        });
        break;
    case Decision::Kind::OutOfStock:
        v.ctor("Rejected", [&](eco::Builder& a) {
            a.put(d.id).ctor("OutOfStock", [&](eco::Builder& r) { r.put(d.detail); });
        });
        break;
    case Decision::Kind::OverLimit:
        v.ctor("Rejected", [&](eco::Builder& a) {
            a.put(d.id).ctor("OverLimit", [&](eco::Builder& r) { r.put(d.total); });
        });
        break;
    case Decision::Kind::Held:
        v.ctor("Held", [&](eco::Builder& a) {
            a.put(d.id).list([&](eco::Builder& notes) { notes.put(d.detail); });
        });
        break;
    }
}

}  // namespace

int main(int argc, char** argv) {
    std::promise<int64_t> accepted;

    // On the eco thread, with `order` borrowed from the Elm heap for this call only.
    eco::Subscription onOrder = submitOrder.subscribe([](const eco::Value& order) {
        const Decision d = decide(order);                              // 1. read in place
        eco::Builder verdict = eco::Builder::direct(orderVerdict);    // 2. build straight into the heap
        writeVerdict(d, verdict);
        if (eco::SendResult sent = orderVerdict.send(std::move(verdict)); !sent)
            std::fprintf(stderr, "verdict refused: %s\n", sent.message.c_str());
    });
    eco::Subscription onFinished = finished.subscribe([&](const eco::Value& n) { accepted.set_value(n.asInt()); });

    if (eco::start(argc, argv) != 0) {
        std::fprintf(stderr, "start failed: %s\n", eco::lastError());
        return 1;
    }
    std::printf("host: %lld accepted\n", static_cast<long long>(accepted.get_future().get()));
    eco::stop();
    return eco::join();
}
```

Off the eco thread, the same functions with a snapshot builder (one copy at drain instead of none):

```cpp
eco::Subscription onOrder = submitOrder.subscribe([&pool](const eco::Value& order) {
    pool.post([owned = order.retain()] {
        const Decision d = decide(owned.root());
        eco::Builder verdict{orderVerdict};
        writeVerdict(d, verdict);
        orderVerdict.send(std::move(verdict));
    });
});
```

A misspelt constructor, or a host that puts a Float where `Rejected` expects an Int, gets a refused send whose
`message` reads like Elm's decoder errors: "Verdict has no constructor `Rejectd`", or
"Expecting an INT at _.Rejected[0]".

### B. Bytes ports (Vault)

```elm
port module Vault exposing (main)

import Bytes exposing (Bytes)
import Platform


port readFile : String -> Cmd msg


port fileRead : ({ path : String, contents : Bytes } -> msg) -> Sub msg


port seal : Bytes -> Cmd msg


port sealed : (Bytes -> msg) -> Sub msg


port writeFile : { path : String, contents : Bytes } -> Cmd msg


type Msg
    = GotFile { path : String, contents : Bytes }
    | GotSealed Bytes


main : Program () () Msg
main =
    Platform.worker
        { init = \() -> ( (), readFile "notes.txt" )
        , update = update
        , subscriptions = \_ -> Sub.batch [ fileRead GotFile, sealed GotSealed ]
        }


update : Msg -> () -> ( (), Cmd Msg )
update msg () =
    case msg of
        GotFile file ->
            ( (), seal file.contents )

        GotSealed data ->
            ( (), writeFile { path = "notes.txt.sealed", contents = data } )
```

```cpp
#include <eco/eco_embed.hpp>

#include <cstdio>
#include <future>
#include <span>
#include <string>
#include <thread>

namespace {

eco::Port readFile{"readFile"}, fileRead{"fileRead"}, seal{"seal"}, sealed{"sealed"}, writeFile{"writeFile"};
constexpr uint8_t kKey = 0x5A;
std::promise<void> written;

}  // namespace

int main(int argc, char** argv) {
    // Bytes nested in an incoming record, built on a worker thread: the disk writes into snapshot memory;
    // the eco thread copies it into the heap once.
    eco::Subscription onRead = readFile.subscribe([](const eco::Value& path) {
        std::thread([p = path.asString()] {
            std::FILE* f = std::fopen(p.c_str(), "rb");
            if (!f) { std::perror(p.c_str()); written.set_value(); return; }   // end the run: nothing to seal
            std::fseek(f, 0, SEEK_END);
            const size_t size = static_cast<size_t>(std::ftell(f));
            std::fseek(f, 0, SEEK_SET);
            eco::Builder file{fileRead};
            file.record([&](eco::Builder& r) {
                r.field("path", p);
                r.field("contents", [&](eco::Builder& c) {
                    c.putBytesFill(size, [&](std::span<uint8_t> out) {
                        return std::fread(out.data(), 1, out.size(), f);   // a short read gives a shorter Bytes
                    });
                });
            });
            std::fclose(f);
            if (eco::SendResult sent = fileRead.send(std::move(file)); !sent)
                std::fprintf(stderr, "fileRead refused: %s\n", sent.message.c_str());
        }).detach();
    });

    // Whole Bytes out and in: read the Elm value in place, write the result straight into a new Elm Bytes.
    // emit never collects, so `in` stays valid inside the fill.
    eco::Subscription onSeal = seal.subscribe([](const eco::Value& plain) {
        std::span<const uint8_t> in = plain.asBytes();
        eco::EmitResult r = sealed.emit(in.size(), [&](std::span<uint8_t> out) {
            for (size_t i = 0; i < in.size(); ++i) out[i] = in[i] ^ kKey;
            return in.size();
        });
        if (r != eco::EmitResult::Queued) std::fprintf(stderr, "seal: emit failed\n");
    });

    // Bytes nested in an outgoing record. retain() copies the value into snapshot space once, so a worker thread
    // can write it after the delivery has returned.
    eco::Subscription onWrite = writeFile.subscribe([](const eco::Value& file) {
        std::thread([owned = file.retain()]() mutable {
            {
                const eco::Value v = owned.root();
                const std::string path = v["path"].asString();
                std::span<const uint8_t> data = v["contents"].asBytes();   // valid while `owned` lives
                if (std::FILE* f = std::fopen(path.c_str(), "wb")) {
                    std::fwrite(data.data(), 1, data.size(), f);
                    std::fclose(f);
                } else {
                    std::perror(path.c_str());
                }
            }
            owned = eco::Owned{};   // drop the snapshot before signalling, so nothing races eco::stop / exit
            written.set_value();
        }).detach();
    });

    if (eco::start(argc, argv) != 0) {
        std::fprintf(stderr, "start failed: %s\n", eco::lastError());
        return 1;
    }
    written.get_future().wait();
    eco::stop();
    return eco::join();
}
```

### C. Transforming nested Bytes with a direct build

`port sealNamed : { name : String, data : Bytes } -> Cmd msg` out, and
`port sealedNamed : ({ name : String, data : Bytes } -> msg) -> Sub msg` in:

```cpp
eco::Subscription onSealNamed = sealNamed.subscribe([](const eco::Value& in) {
    const std::string name = in["name"].asString();     // 1. read
    const eco::Pin data{in["data"]};                      //    and pin what the build will read
    const size_t n = in["data"].asBytes().size();
    eco::Builder out = eco::Builder::direct(sealedNamed);  // 2. build; any call may collect
    out.record([&](eco::Builder& r) {
        r.field("name", name);
        r.field("data", [&](eco::Builder& c) {
            c.putBytesFillFrom(data, n, [](std::span<const uint8_t> src, std::span<uint8_t> dst) {
                for (size_t i = 0; i < src.size(); ++i) dst[i] = src[i] ^ 0x5A;
                return src.size();
            });
        });
    });
    sealedNamed.send(std::move(out));
});
```

Writing `in["data"]` inside the builder lambdas instead would throw `eco::StaleValue` whenever an earlier builder
call had collected. That is the epoch check catching what would otherwise be a stale read.

