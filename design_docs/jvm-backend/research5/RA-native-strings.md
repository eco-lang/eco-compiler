# RA: the native Elm String design, for the JVM port

Research report, phase 5 (2026-12-13). Read-only survey of the native runtime. All paths are relative to
`/work`; `file:line` refers to the tree as of this date. Invariant ids are from
`design_docs/invariants.csv`. The prose theory pages that cover the same ground are
`design_docs/theory/runtime/data-structures.md` §Strings (lines 13-89),
`design_docs/theory/runtime/value-hash.md` (v4 String hash, lines 102-123; cached hashes, lines 213-235)
and `design_docs/theory/kernels/elm-kernel.md` (line 33: kernels never look inside a String).

Summary in one paragraph: a native String is any of **six heap forms**: two flat UTF-16 forms (leaf, large),
a UTF-16 slice, a rope, and two strictly all-ASCII "UTF-8" forms (leaf, view). Every form keeps its length
in **UTF-16 code units** in `header.size`, so length is O(1) and every index is a UTF-16 unit index. The
empty String is never an object; it is the shared Empty constant. Forms are chosen only for speed and
memory: equality, ordering, hashing, printing and every kernel result are form-independent. Objects are
immutable after publication. Nothing ever converts a form in place; flattening and widening make copies.
The one memo is a per-thread side cache of four rope-to-flat copies (`eco_string_flat`).

---

## 1. Heap forms

### 1.1 The six forms (HEAP_025, HEAP_032)

The tags are at `runtime/src/allocator/Heap.hpp:98-121` (`Tag_String`, `Tag_StringRope`, `Tag_StringSlice`,
`Tag_LargeStringHeader`, `Tag_StringUtf8View`, `Tag_StringUtf8Leaf`). The overview comment is at
`runtime/src/allocator/StringOps.hpp:1-40`. Every object starts with the 8-byte `Header`
(`Heap.hpp:158-167`: tag, color, pin, age, `unboxed:6`, `refcount:15`, builder, `size:32`).

| Form | Struct (Heap.hpp) | Layout after the 8-byte header | `header.size` | Other header use |
|---|---|---|---|---|
| UTF-16 leaf `Tag_String` | `ElmString` :528-532 | `u16 chars[n]`, then an optional 4-byte hash slot in the last 4 bytes of the object | n UTF-16 units | `refcount` bit 14 = `kHashSlotFlag` (short String with a slot) |
| Large `Tag_LargeStringHeader` | `LargeStringHeader` :575-581 (24 B) | `HPointer body` (address of the first unit of a header-less, pinned, never-moving payload), `u32 hashSlot`, `u32 _padding` | n units (the only record of the length, HEAP_081) | `refcount` bit 0 = `kLargeExternalFlag` (external body, HEAP_097, :607-610) |
| Slice `Tag_StringSlice` | `ElmStringSlice` :541-547 (24 B) | `HPointer base`, `u32 offset`, `u32 hashSlot` | length of the run | `unboxed` = 0 |
| Rope `Tag_StringRope` | `ElmStringRope` :558-565 (32 B) | `HPointer left`, `HPointer right`, `u32 hashSlot`, `u32 leafCount` | left + right length | `unboxed` = height, saturated at `kRopeHeightMax` = 63 (:1188) |
| UTF-8 leaf `Tag_StringUtf8Leaf` | `ElmStringUtf8Leaf` :1162-1166 | `u8 bytes[n]`, each < 0x80, no NUL terminator, optional 4-byte hash slot last | n bytes = n units | `refcount` bit 14 = `kHashSlotFlag` |
| UTF-8 view `Tag_StringUtf8View` | `ElmStringUtf8View` :1147-1153 (24 B) | `HPointer base`, `u32 offset` (byte offset), `u32 hashSlot` | n bytes = n units | |

The encoding is recorded only by the tag. There is no encoding flag bit, and a rope's children may mix
widths. Compiled code reads the form through `eco.string.shape`, which returns 0 for Empty, 1 for a UTF-8
form, 2 for a flat UTF-16 form (leaf, large or slice) and 3 for a rope (SPAN_009;
`runtime/src/codegen/EcoStringOps.td:174`, lowering at `SpanToLLVM.cpp:2392`).

The empty String is the Empty constant (word 0x6, shared with `()`, `[]`, `Nothing`, `{}` and empty Bytes).
No constructor allocates a String of length 0 (HEAP_010, HEAP_071; `StringOps::makeLeafFromBuffer`
`StringOps.cpp:96-99`, `makeSlice` :101-102, `makeRope` :167-169, `makeUtf8View` :226,
`makeUtf8LeafFromBytes` :259; `allocAsciiOut` asserts `len > 0` at :328). A rope with one empty side
returns the other side (`makeRope` :168-169).

Base rules:

- A slice's base is always a UTF-16 leaf or a large String's **header** (never its body).
- A UTF-8 view's base is always a `ByteBuffer`, a `LargeByteHeader` (the header, not the body) or a UTF-8 leaf.
- A view is never based on a Bytes slice or on another view: those collapse onto the root base
  (`makeUtf8View` `StringOps.cpp:229-243`; HEAP_032).
- A slice of a slice adds the offsets and points at the deeper base (`sliceMode` `StringOps.cpp:546-552`).

So there are no chains of slices.

### 1.2 Large Strings (HEAP_026, HEAP_081, HEAP_097)

`alloc::allocString` (`runtime/src/allocator/HeapHelpers.hpp:410-433`) switches to a large String when
`flatStringByteSize(n, 2) >= large_object_threshold`. The default threshold is 8 KiB
(`AllocatorCommon.hpp:117`), so a UTF-16 String of n ≥ 4087 units is a large header plus a pinned body.
Callers treat a large String exactly as a leaf (`StringOps::isLeaf` `StringOps.hpp:82-85`;
`flatStringChars` `Heap.hpp:644-648`).

There is **no large UTF-8 form**:
- `makeUtf8LeafFromBytes` widens a leaf that would reach the threshold to a large UTF-16 String
  (`StringOps.cpp:269-276`).
- `tryMakeAsciiString` and `allocAsciiOut` instead put the bytes into large Bytes and make a UTF-8 view of
  all of it (`StringOps.cpp:308-341`, `finishAsciiOut` :343-351).

### 1.3 The "safe ASCII set"

No such named set exists in the code. A search for "safe ascii", "ascii safe" and "safe set" over
runtime/, elm-kernel-cpp/, compiler/src, plans/ and design_docs/ finds nothing. The actual rule is
HEAP_032: **every byte of a UTF-8 form is strictly below 0x80**, i.e. the full 7-bit range 0x00-0x7F,
including NUL and every control character.

| What | Where |
|---|---|
| The struct comment | `Heap.hpp:1157-1165` ("Each below 0x80") |
| The cheap test | `Utf8::allAscii` (`runtime/src/allocator/Utf8.hpp:99-104`) |
| The strict validator | `Utf8::scan` (`Utf8.hpp:51-95`) |
| Asserted only under `ECO_HEAP_VALIDATE` | `StringOps.cpp:300-303`, :344-347 |

Why the restriction is safe, from HEAP_032 and `data-structures.md:28`:
- For ASCII, one byte equals one UTF-16 unit, so `header.size` is both the byte count and the unit count.
- A unit index equals a byte offset, so length, charAt and slice stay O(1) with no index translation.
- No code point spans units, and no lone surrogate is representable.
- Byte order equals UTF-16 unit order, so `memcmp` orders correctly.
- The bytes are already valid UTF-8, so a String moves to and from Bytes without transcoding.

Bytes ≥ 0x80 (valid multi-byte UTF-8) never create a UTF-8 form. They are transcoded to UTF-16
(`ElmBytesRuntime.cpp:275-297`, `HeapHelpers.hpp:496-556`). `HeapConfig::utf8_strings_enabled`
(default true, `AllocatorCommon.hpp:146`) switches every creation site off. When it is off, only the
UTF-16 forms exist.

### 1.4 Which form each producer makes (default configuration)

| Producer | Result form | Cite |
|---|---|---|
| String literal, all bytes < 0x80 (and ASCII `case` string patterns) | interned UTF-8 leaf in PermanentSpace, with a hash slot filled at intern | `EcoToLLVMTypes.cpp:147-151,199-205`, `EcoToLLVMControlFlow.cpp:620-626`, `RuntimeExports.cpp:863-893` |
| String literal with any non-ASCII | interned UTF-16 leaf, hash slot filled | `RuntimeExports.cpp:848-861` |
| `""` literal | Empty constant | `EcoToLLVMTypes.cpp:182-188` |
| `String.fromInt` / `fromFloat` (and `eco.string.from_int/from_float`) | UTF-8 leaf (via `makeUtf8LeafFromBytes`) | `StringOps.hpp:1777-1784`, :1867-1871 |
| `String.fromChar c` | UTF-8 1-byte leaf if c < 0x80, else UTF-16 (1 or 2 units) | `StringOps.hpp:1878-1886` |
| `String.cons c s` | UTF-8 if c < 0x80 and s is UTF-8, else UTF-16 copy | `StringOps.hpp:1893-1932` |
| `String.fromList` | UTF-8 if every Char < 0x80, else UTF-16 | `elm-kernel-cpp/src/core/String.cpp:50-100` |
| `++` (total ≤ 128 Ki units and both < 16 Ki) | copy; UTF-8 if both operands UTF-8, or if the UTF-16 result is all ASCII ("chain healing"); else UTF-16 | `StringOps.hpp:569-633` |
| `++` (otherwise) | rope (see §3) | `StringOps.hpp:635-640` |
| `concat` / `join` (total ≤ 128 Ki) | one copy, healed to UTF-8 if all ASCII | `StringOps.cpp:651-735`, :754-… , `healAsciiResult` :633-649 |
| `concat` / `join` (total > 128 Ki) | balanced rope of the non-empty parts | `StringOps.cpp:737-751`, `buildBalancedRope` :585-626 |
| `slice` ≤ 128 units | copy (see §4) | `StringOps.cpp:433-532` |
| `slice` > 128 units | share (slice / view / rope of slices) | `StringOps.cpp:534-565` |
| `uncons` rest | always shares (slice or view), never copies | `StringOps.cpp:1335-1435` |
| `toUpper`/`toLower`/`reverse`/`repeat`/`filter` on a UTF-8 form | UTF-8 | `StringOps.hpp:1300-1426`, :1506-…, `StringOps.cpp:1453-1498` |
| the same on UTF-16 | UTF-16 (`toUpper`/`toLower` of an all-ASCII UTF-16 String stay UTF-16, `StringOps.hpp:1319-1333`) | |
| `StringOps::map` | always UTF-16 | `StringOps.cpp:1437-1451` |
| the kernel `Elm_Kernel_String_map` / `filter` | healed: UTF-8 when all ASCII | `materializeString` `StringExports.cpp:282-295` |
| `trim*` | `slice` of the source (so the slice rules apply), or the source itself | `StringOps.hpp:1441-1504` |
| `split` | UTF-8 inputs: pieces are `slice`s; otherwise each piece a new UTF-16 String | `StringOps.hpp:1636-1645`, `StringOps.cpp:1160-` |
| `toList` | list of `fromChar` Strings | `StringOps.cpp:1254-1279` |
| Text from C++ (files, env, console, HTTP, ports, Url, Json errors, eco/system: `alloc::allocStringFromUTF8`) | all-ASCII → UTF-8 leaf, or large Bytes + whole view at ≥ LOT; else **lenient** UTF-8→UTF-16 decode (bad lead bytes dropped, continuation bytes not checked, truncated tail zero-filled, > 0x10FFFF dropped) | `HeapHelpers.hpp:488-556`, `tryMakeAsciiString` `StringOps.cpp:308-324` |
| `Bytes.Decode.string` (`Elm_Kernel_Bytes_read_string`) | **strict** `Utf8::scan`; invalid → decoder fails; ASCII ≥ `utf8_view_min_len` (32) bytes → UTF-8 view over the Bytes; ASCII < 32 → UTF-8 leaf with hash slot; non-ASCII → UTF-16 | `BytesExports.cpp:609-630`, `ElmBytesRuntime.cpp:253-297`, `AllocatorCommon.hpp:142` |
| JSON parser strings | UTF-8 leaf for ASCII, UTF-16 otherwise | `JsonExports.cpp:619-626`, `stringOfWtf8` :1116-1120 |
| Regex results | UTF-16, or UTF-8 when all ASCII | `RegexExports.cpp:166-188` |

### 1.5 Do forms convert?

**Never in place.** Published objects are never written again (HEAP_SNAPSHOT_001). The one write allowed
after publication is filling a hash slot (HEAP_088). `data-structures.md:9` says a widened copy cannot be
cached on the original. Conversions are always new objects or C++ buffers:

- **Widening ASCII → UTF-16** (a copy):
  - `flattenToLeaf` and `ensureFlat` widen a UTF-8 form whatever its length (`StringOps.cpp:353-394`).
  - `toStdU16String` copies to C++ memory (`StringOps.hpp:2024-2093`).
  - `forEachSegment` widens UTF-8 segments in 512-unit stack chunks for a callback (`StringOps.hpp:368-384`).
  - A mixed-width `append` copies through UTF-16 (`StringOps.hpp:612-632`).
- **Narrowing UTF-16 → UTF-8** ("healing"): only at build time, when the producer sees all-ASCII content:
  - `append` (`StringOps.hpp:619-630`)
  - `concat` and `join` (`healAsciiResult` `StringOps.cpp:633-649`)
  - short slice copies (`tinyFromFlat` `StringOps.cpp:409-427`, only n ≤ 512)
  - `fromList`, the kernel map/filter (`materializeString`) and Regex
  - `eco_string_flat` of an all-ASCII rope (`RuntimeExports.cpp:5039-5062`)
- **Flattening a rope** is always a copy. It happens:
  - in `flattenToLeaf`;
  - in `ensureFlat` when the rope is ≤ `string_flatten_limit` (128 Ki units); a larger rope is returned
    unchanged and the caller must walk it (`StringOps.cpp:377-394`);
  - through the cache `eco_string_flat` (§3.4).

  No rope is ever replaced by its flat copy. There is no forwarding or in-place flattening.

**Consequence for equality and hashing.** The same text **can** exist in both a UTF-8 form and a UTF-16
form at once. Examples:
- a UTF-16 slice of an all-ASCII UTF-16 leaf;
- `StringOps::map` output;
- `flattenToLeaf` of a UTF-8 form;
- an ASCII run longer than 512 units copied out of a rope;
- any String built while `utf8_strings_enabled` is off.

So every comparison and the hash must be form-independent, and they are (§5).

---

## 2. Index semantics

All Elm String positions are **UTF-16 code unit** indices: `String.length`, `slice`, `left`, `right`,
`dropLeft`, `dropRight`, `indexes`. `StringOps.hpp:15-17` states this, and so do SPAN_009 and
`data-structures.md:9`. `String.length` is `header.size` (`StringOps.hpp:254-257`;
`Elm_Kernel_String_length` `StringExports.cpp:20-29`). In compiled code it is `eco.span.length` of the
string family (it stays on under the JVM profile: `stringLengthOp`, JVM lowers it to `Rt.stringLength`,
`EcoToJvmHeap.cpp:450-460`).

| Operation | flat UTF-16 / large | slice | UTF-8 leaf/view | rope |
|---|---|---|---|---|
| length | O(1) | O(1) | O(1) | O(1) (header) |
| unit at i (`charAt`, `StringOps.hpp:400-438`) | O(1) | O(1) via base + offset | O(1), byte = unit | O(height): loop descending by the left child's length, no recursion |
| slice | O(1) share / O(k) copy | O(1), collapses onto the base | O(1) view / O(k) copy | O(height) recursion; spans both children → new rope of two slices |

`slice`/`left`/`right`/`dropLeft`/`dropRight` (`StringOps.hpp:676-727`, `sliceMode` `StringOps.cpp:433-565`):
- A negative index counts from the end and is then clamped to ≥ 0; both indices are clamped to [0, len].
- start ≥ end gives Empty.
- The whole range gives `str` itself.
- `left n` with n ≤ 0 gives Empty; `dropLeft n` with n ≤ 0 gives `str`.
- **Slicing is by units and can cut a surrogate pair**, leaving lone surrogates. Nothing adjusts the
  indices (as in JS).

**Chars are code points** (KERN_008, CGEN_015): a Char is an i32 code point 0..0x10FFFF.

- **Decoding** (`StringOps.hpp:449-506`: `nextCodePoint`, `prevCodePoint`, `codePointAt`):
  - A high surrogate followed by a low surrogate is one code point.
  - **Any other unit, a lone surrogate included, is a Char of its own unit value.**
  - Decoding backwards (`prevCodePoint`) pairs a low surrogate only with a preceding high one, so it
    yields the forward sequence reversed.
- **Encoding** (`encodeCodePoint` → `CaseMap::writeUnits`): one unit, or two above 0xFFFF; a value above
  0x10FFFF becomes U+FFFD (KERN_008).
- **Divergence from Elm-on-JS:** JS glues a high surrogate to *any* next unit. Eco joins only valid pairs.
  Pinned as DIVERGENCE in `test/eco-divergence/src/StringLoneSurrogateTest.elm`.

Per function:

- `uncons` (`StringOps.cpp:1335-1435`):
  - The first code point comes from `firstCodePoint` (:1282-1296): 2 units for a valid pair, else 1.
  - The rest is **always shared**, never copied, whatever its length:
    - a slice of a flat form, or of a slice's base;
    - a UTF-8 view, at offset + 1;
    - for a rope, `slice(str, used, len)`, i.e. the normal tiny/share policy.
  - The rest, the `Tuple2` (Char unboxed, kind 3) and the `Just` are allocated in one nursery region.
- `foldl` / `foldr` (`StringOps.cpp:1500-1536`):
  - The String is copied to C++ memory first (the callback may allocate).
  - foldl decodes forward; foldr decodes backward with `prevCodePoint`.
  - UTF-8 forms pass bytes directly.
- `map` (`StringOps.cpp:1437-1451`): decodes forward, re-encodes each result Char (1 or 2 units), result UTF-16.
- `filter` (`StringOps.cpp:1453-1498`): keeps the original units of each accepted code point, so a lone
  surrogate is kept as is. It returns `str` itself when everything is kept and `str` is flat.
- `any` / `all` (`StringOps.hpp:1998-2019`): code points through `codePointAt` (charAt per unit),
  first to last. elm/core JS walks any/all from the end; only Debug.log could tell (SPAN_014).
- `reverse` (`StringOps.hpp:1383-1426`): reverses units, then swaps each L,H back to H,L, so a valid pair
  stays in order and lone surrogates move as units. A UTF-8 source gives a reversed UTF-8 form.
- `toList` (`StringOps.cpp:1254-1279`): one `fromChar` String per code point.
- `split sep s` with an empty `sep` is `toList s`, so pieces are **code points**, not units
  (`StringOps.cpp:1173-1175`).
- `indexes` (`StringOps.cpp:1082-1135`):
  - unit indices of non-overlapping matches, resuming after each match (`indexes "aa" "aaaa"` = [0,2]);
  - an empty needle gives [].
- `toUpper` / `toLower`: Unicode simple case mapping per code point; the length never changes (KERN_008).
- Parser kernel `isSubChar` (`elm-kernel-cpp/src/parser/ParserExports.cpp:195-235`):
  - advances 2 units for **any** surrogate unit (`(c & 0xF800) == 0xD800`, :141-143), as JS does;
  - joins only a valid pair into the Char.
  - This is JS-exact behaviour a port must copy.
- UTF-8 output (`toStdString`, `StringOps.cpp:1538-1599`):
  - a valid pair becomes 4 bytes;
  - a **lone surrogate becomes its 3-byte encoding (WTF-8)**.
  - `Bytes.Encode.string` and `getStringWidth` do the same (`BytesExports.cpp:251-275`, :348-375).
- The Debug printer's raw-content printer writes a lone surrogate as U+FFFD (`RuntimeExports.cpp:3329-3334`).

---

## 3. Ropes

### 3.1 Node

`ElmStringRope` (`Heap.hpp:558-565`) holds `left`, `right`, `hashSlot` and `leafCount`, with the height in
`header.unboxed`:
- height = 1 + max(child heights), a non-rope having height 0;
- saturated at 63 (`kRopeHeightMax`, `Heap.hpp:1188`);
- "nothing bounds the height of a chain of appends, and nothing decides anything on it" (`Heap.hpp:553-556`).

`leafCount` = sum of the children's counts, a non-rope counting 1 (`makeRope` `StringOps.cpp:183-196`). It
is used only to size walk stacks (`ropeWalkReserve` `StringOps.hpp:287-289`).

### 3.2 When a rope is built (thresholds, `AllocatorCommon.hpp:126-146`)

| Setting | Default | Meaning |
|---|---|---|
| `string_flatten_limit` | 128 Ki = 131072 units | copy limit for `++`/`concat`/`join` and `ensureFlat` |
| `string_append_rope_min` | 16 Ki = 16384 units | an operand of `++` at least this long forces a rope |
| `kRopeLeafMergeMax` | 1024 units (`StringOps.hpp:179`) | leaf-merge bound in `appendRope` |
| `string_tiny_slice_limit` | 128 units | slice copy/share limit (§4) |
| `utf8_view_min_len` | 32 bytes | Bytes-decoded ASCII view vs leaf |
| `large_object_threshold` | 8 KiB | large String split |

- `append a b` (`StringOps.hpp:569-641`):
  - if either is empty, return the other;
  - if total ≤ 131072 **and** max(|a|,|b|) < 16384, copy (§1.4);
  - otherwise `appendRope`.
- `appendRope` (`StringOps.cpp:121-151`):
  - if |b| ≤ 1024 and `a` is a rope whose right child r is not a rope and |r|+|b| ≤ 1024, the result is
    `makeRope(a.left, append(r, b))`;
  - symmetrically for a short `a` and a rope `b`'s left child;
  - else `makeRope(a, b)`.
- `concat` / `join` above the flatten limit use `buildBalancedRope` (`StringOps.cpp:585-626`). This is a
  merge stack: push each part; while the top is no longer than the one below, merge the two into a rope;
  at the end fold the stack.
- **No rebalancing ever happens.** `ensureFlat` has no rebalance branch, and the `rope_max_height`
  setting is read by nothing (`AllocatorCommon.hpp:148`; `data-structures.md:66,176`).

### 3.3 How readers cope with ropes (none flattens unless stated)

- **Segment walk:** `forEachSegmentEx(str, u16cb, u8cb)` (`StringOps.hpp:291-361`) visits contiguous runs
  in order, using an explicit `std::vector` stack (no recursion). `forEachSegment` is the
  UTF-16-only wrapper (:368-384). `copyInto` (:388-393).
- **Equality and ordering never flatten** (HEAP_025, `data-structures.md:83`):
  - the fast paths are `equal`/`compare` inline (`StringOps.hpp:2145-2230`);
  - otherwise `equalSlow`/`compareSlow`/`firstMismatch` walk both sides' segments in lockstep
    (`StringOps.cpp:1699-1753`).
- **Hash:** the raw CRC32C state of a rope is composed from its children's (`rawFill` `ValueHash.cpp:140-157`),
  filling their slots, recursion bounded by the height. A rope at the saturated height is read unit by unit.
- **Search** (`contains`/`startsWith`/`endsWith`/`indexes`/`split`, `StringOps.cpp:1007-1250`):
  - flat/slice/UTF-8 pairings are searched in place;
  - a rope haystack is searched segment by segment with a carry, and a rope needle is copied (`NeedleRun`);
  - `indexes` and `split` use the flat copy (`searchHaystack` :985-1005) from the **second** consecutive
    search of the same rope of 4096..8 Mi units on this thread;
  - `contains` uses the copy only if it is already cached (`cachedFlatHaystack` :977-981; Facts says
    contains is GcNone).
- **charAt:** descends from the root each call (O(height)). Users are the eco/kernel `Hash` (string32/64,
  `eco-kernel-cpp/src/eco-kernel/Hash.cpp:46-81`) and the Debug printer (`RuntimeExports.cpp:3314-3327`).
- **Copy-out:** `toStdU16String` (`StringOps.hpp:2024-2093`) and `toStdString` (`StringOps.cpp:1538`) walk
  segments into C++ memory. They are used by:
  - fold/map/filter/toList/trim (StringOps);
  - the kernel closure loops (`CharSnapshot` `StringExports.cpp:243-280`);
  - Regex, VirtualDom, Url, Http, Debug, Json error text and all of eco/system (`toStdString`).
- **Parser kernel:** `ParserStr` (`ParserExports.cpp:41-125`) reads a flat or slice String in place and a
  rope one leaf at a time, re-descending from the root only when the index leaves the cached leaf. It never
  copies.
- **Compiled templates** (native only; the JVM profile turns them off, §6):
  - the String callback templates walk a rope's leaves in place on a rooted per-thread leaf stack, carrying
    a surrogate pair split across leaves (SPAN_009);
  - the elm/parser span sequences flatten with `eco.string.flat`.
- **`Bytes.Encode.string` and the width:** a non-leaf is copied out once with `toStdU16String`
  (`BytesExports.cpp:251-264`, :348-361).

### 3.4 Memoised flattening

The only memo is `eco_string_flat` (`RuntimeExports.cpp:4966-5104`; declared `RuntimeExports.h:218-225`).
- It is a per-thread cache of the last **4** ropes and their flat copies (`kFlatCacheEntries`), LRU.
  Entries other than the newest may keep at most 16 MiB alive (`kFlatCacheBudget`).
- Both the rope and the copy are GC roots via an external root scanner.
- A hit is an identity match on the rope's word.
- An all-ASCII rope flattens to a UTF-8 form; otherwise it flattens to UTF-16 via `flattenToLeaf`.
- It is reset on heap generation change.
- Users: `eco.string.flat` (parser span sequences) and the search functions above.

It is a side table. The rope object is not modified.

---

## 4. Slices

- **Representation:** `{base, offset, len=header.size, hashSlot}`, in units (`Heap.hpp:541-547`). The base is
  a UTF-16 leaf or a large header, asserted in the tiny path (`StringOps.cpp:497-504`). A UTF-8 view is the
  same shape with a byte offset (`Heap.hpp:1147-1153`).
- **Tiny copy vs share** (`sliceMode` `StringOps.cpp:433-565`; SPAN_011): with `k = end - start` after
  clamping, `copyRange = k <= string_tiny_slice_limit` (128 units, compared in units:
  `data-structures.md:166` notes a stale "bytes" comment). Mode 1 (`sliceCopy`, `eco.span.extract`) always
  copies, and mode 2 (`sliceShare`, `eco.span.view`) always shares.

  | Source | k ≤ 128 (copy) | k > 128 (share) |
  |---|---|---|
  | UTF-8 form | new UTF-8 leaf with hash slot (`StringOps.cpp:460-465`) | view collapsed onto the root base (:466-476) |
  | UTF-16 leaf / large | `tinyFromFlat` (:409-427): UTF-8 leaf with hash slot if all ASCII and k ≤ 512 and UTF-8 enabled, else a UTF-16 copy | `makeSlice(str, start, k)`, base = the leaf or the large **header** (:534-544) |
  | slice | `tinyFromFlat` of the base at base offset + start (:487-506) | `makeSlice(slice.base, slice.offset + start, k)` (:546-552) |
  | rope | a **UTF-16** copy (no ASCII narrowing) via `forEachSegmentFrom` (:507-531) | recurse into the child holding the range; if it spans both, `makeRope(slice(left…), slice(right…))` (:554-565) |

  Compiled `String.slice` uses its own copy of the limit (`Config.stringTinySliceLimit`, default 128,
  `compiler/src/Compiler/Config.elm:117-120,768`). This applies only with `spanIntrinsics` on, so not
  under the JVM profile.
- **Slice of a slice:** collapses onto the deepest base (above). A slice of a UTF-8 view collapses onto
  the view's base.
- **Slice of a rope:** see the table. The result may be a rope of slices.
- **Retention:** a shared slice or view keeps its whole base alive, with no compaction or trimming
  anywhere. The GC only traces `base` (`NurseryChildWalk.hpp:119-120`). The tiny-copy limit exists partly
  so that "a short slice that is kept would otherwise hold a large buffer alive" (`data-structures.md:62`).
  A ≥ 32-byte ASCII String decoded from Bytes is a **view of the Bytes value**, so it keeps the whole
  Bytes buffer alive (`ElmBytesRuntime.cpp:281-286`). `uncons` rests always share, even 1-unit rests. GC
  correctness tests are `test/eco-elm-core/src/StringSliceOfLargeParentGCTest.elm` and
  `test/eco-elm-bytes/src/BytesSliceOfLargeParentGCTest.elm`.

---

## 5. Equality, ordering, hashing

**Equality** (`StringOps::equal` `StringOps.hpp:2145-2170`):
- Null (Empty) equals only null.
- Different `header.size` means unequal.
- If both are ≥ 32 units and both hash slots are filled and differ, the Strings are unequal; equality never
  computes a hash (HEAP_088(d)).
- The fast paths are two UTF-16 leaves (`memcmp`) and two UTF-8 forms (`memcmp`). Otherwise `equalSlow`
  (`StringOps.cpp:1731-1743`) compares two single-segment UTF-16 runs with `memcmp`, else walks segments,
  comparing a byte as its unit.
- Entry points:
  - `eco_string_eq` (`RuntimeExports.cpp:5106-5113`, target of `eco.string.eq`);
  - `Elm_Kernel_Utils_equal` (`Utils.cpp:607,654`);
  - the inline `eco.value.eq` diamond (CGEN_076).
- Empty against a heap String of length 0 is defined as equal on these paths (HEAP_071 SD-26 amendment;
  `eco_string_cmp3` `UtilsExports.cpp:43-52`). No producer builds such a String.

**Ordering** (`StringOps::compare` `StringOps.hpp:2179-2230`, `compareSlow` `StringOps.cpp:1745-1753`):
- **UTF-16 code units compared as unsigned numbers**, first difference wins, and a proper prefix orders
  first. Null orders before any non-null.
- This is code-unit order, **not** code-point order: U+FFFF > U+10000 (0xD800…) is reversed relative to
  code points, as in JS.
- The result is an unclamped sign. Consumers test <0, ==0, >0 only (CGEN_075(b)).
- Entry points: `eco_string_cmp3` / `eco_string_cmp_order` (`UtilsExports.cpp:43-62`), `Utils.cpp:388,426`.

**Value hash of a String** (value-hash.md v4, still current through v6; `ValueHash.cpp:103,126-157`):
- `raw(s)` is the CRC32C (Castagnoli, reflected poly 0x82F63B78) register after the String's n UTF-16 units,
  each fed as two little-endian bytes, starting from 0xFFFFFFFF, without the final inversion. A UTF-8 form's
  byte b is fed as the pair (b, 0). `raw("") = 0xFFFFFFFF`.
- `stringHash(s) = nonZero(fmix32(raw(s) ^ n))`, mixed into the walk as `mix(kString); mix(stringHash(s))`.
  Empty mixes `kEmpty`.
- Over **units**, never bytes of an encoding, so every form of the same text hashes equal. This is
  required, since the same text can exist in both widths (§1.5).
- Composition: `raw(a ++ b) = combine(raw(a), raw(b), |b|)` (`Crc32c.cpp`). It is used to give built
  Strings their hash without reading them (`partRaw`/`composeRaw`/`giveBuiltHash` `StringOps.cpp:31-94`).

**Hash cache (HEAP_088):** a 32-bit slot holds `raw(s)`, or 0 for "not computed".
- Which Strings have one:
  - a slice, rope, view or large header always (a field);
  - a flat leaf (either width) when n ≥ 32 (`kStringHashSlotMinUnits`, `Heap.hpp:1186`) or when
    `kHashSlotFlag` is set: literals, short slice copies, short Bytes-decoded leaves, and compiled short
    UTF-8 slice copies. The slot is in the object's last 4 bytes (`stringHashSlot` `Heap.hpp:1209-1225`).
- How it is written:
  - every allocation writes 0;
  - the walker fills it with a relaxed atomic store, the one write allowed after publication;
  - built Strings get a composed value before publication;
  - `flattenToLeaf` copies propagate the slot.

The eco/kernel `Hash` module (FNV-style string32/string64, `eco-kernel-cpp/src/eco-kernel/Hash.cpp`) also
runs over UTF-16 units: bytes for UTF-8, `charAt` otherwise. It is form-independent.

---

## 6. `EcoUnconsFusion` and other string-level MLIR machinery

### 6.1 The pass

File: `runtime/src/codegen/Passes/EcoUnconsFusion.cpp` (315 lines). It is registered as `eco-uncons-fusion`
and runs in the native Stage 1 eco→eco pipeline after `EcoCompareCaseRewrite`, before
`UndefinedFunction` (`runtime/src/codegen/EcoPipeline.cpp:96-98`).

**Pattern: not `String.uncons (String.dropLeft i s)`.** It matches any
`eco.call @Elm_Kernel_String_uncons(%s)` whose result is used **only** as follows (`matchSite` :96-138):
- by `eco.get_tag`, all of whose uses are `arith.cmpi eq|ne` against an i32 constant 0;
- by `eco.project.custom` field 0, all of whose uses are `eco.project.tuple2` field 0 with an i32 result
  (the Char) or field 1 with a `!eco.value` result (the rest).

Any other use (the Maybe stored, passed, or matched by an `eco.case` on its constructor) leaves the site
alone. This is exactly what `case String.uncons s of Just (c, rest) -> …; Nothing -> …` compiles to.

`String.uncons (String.dropLeft index str)` does appear in the compiler's own lexer
(`compiler/src/Compiler/Lexer/Primitives.elm:690-697`, `unsafeIndex`). There `dropLeft` is ordinary Elm
(`elm/core String.elm:268-273`: `slice n (length s) s`). The pass fuses only the `uncons` half; the slice
stays separate. Natively the slice is the span `StringSpan.sub`, and on the JVM it is
`Elm_Kernel_String_slice`.

**What it emits** (`rewrite` :159-249):
- The call is replaced by `%c : i32` = the first code point, or −1 for Empty. Then:
  - `%shape = eco.string.shape %s`; `flat = (shape - 1) <u 2`.
  - If flat: `eco.string.width` picks a `!eco.span.cursor<string,u16|u8>` (`eco.span.cursor`, published),
    and `eco.span.read_char` gives the code point.
  - Else (Empty or rope): `eco.call @eco_string_uncons_char(%s) : (!eco.value) -> i32`, declared
    `is_kernel`, `eco.gc_leaf`.
- Tag tests become `c >= 0` (for `eq 0`) or `c < 0` (for `ne 0`).
- Projection field 0 → `%c`.
- Projection field 1 → the rest:
  - `len = eco.span.length` (string family);
  - `used = c > 0xFFFF ? 2 : 1`; `rl = len - used`;
  - if `flat && rl > 0`: `eco.string.rest_view %s, used, rl` (an inline slice or UTF-8 view, collapsed
    like `unconsRest`; HEAP_025, `SpanToLLVM.cpp:2566`);
  - else `eco.call @eco_string_uncons_rest(%s) : (!eco.value) -> !eco.value`, declared `is_kernel`, not
    gc-leaf.
- Runtime targets:
  - `int32_t eco_string_uncons_char(HPtr)` (`RuntimeExports.cpp:4931-4936` → `StringOps::unconsChar`
    `StringOps.cpp:1298-1304`);
  - `HPtr eco_string_uncons_rest(HPtr)` (`RuntimeExports.cpp:4938-4943` → `StringOps::unconsRest`
    `StringOps.cpp:1306-1333`).

**Switch:** only the environment variable `ECO_UNCONS_FUSION` (:63-75). Exactly `0` disables the pass; any
other non-empty value prints a census line. There is **no compiler `Config` switch**. The pass is in the
native backend (ecoc) only.

**JVM:** `eco-jvmc` runs only `convert-eco-to-jvm` plus per-class `jvm-peephole`/`jvm-stackify`
(`runtime/src/codegen/jvm/EcoJvmDriver.cpp:191-235`). It does not run `buildEcoToEcoPipeline`, so
EcoUnconsFusion never runs on JVM input. The JVM receives the **un-fused** pattern. Verified on the
JVM-profile corpus output `build/test-jvm/corpus/jvm/elm/CharToCodeFromStringTest.gen.mlir:4-9`:

```
%5 = "eco.call"(%4) {callee = @Elm_Kernel_String_uncons} : (!eco.value) -> !eco.value
%6 = "eco.get_tag"(%5) : (!eco.value) -> i32
%8 = "arith.cmpi"(%6, %7) <{predicate = 0 : i64}> ...
%15 = "eco.project.custom"(%5) {field_index = 0 : i64, layout = array<i8: 0>} ...
%16 = "eco.project.tuple2"(%15) {field = 0 : i64, layout = array<i8: 3, 0>} : (!eco.value) -> i32
```

So `String.uncons (String.dropLeft i s)` arrives on the JVM as **two kernel calls**:
`Elm_Kernel_String_slice(i, length s, s)` (inside the `dropLeft` Elm function, behind an `n < 1` test and
a `String.length`, which is `eco.span.length`), then `Elm_Kernel_String_uncons`, followed by
get_tag/project ops on the returned `Just (c, rest)`. A JVM equivalent of the fusion would have to be a new
pass in eco-jvmc or a peephole; today none exists (grep for "uncons" in `runtime/src/codegen/jvm/` finds
nothing).

### 6.2 Other string MLIR ops, passes and switches

- **eco dialect String ops** (`runtime/src/codegen/EcoStringOps.td`):
  - basic ops: `eco.string_literal` :13, `eco.string.from_int` :39, `from_float` :51, `append` :70,
    `cmp_order` :100, `cmp3` :116 (unclamped sign), `eq` :136;
  - span-support ops: `eco.string.width` :159, `shape` :174, `rest_view` :190, `utf8_enabled` :209,
    `flat` :222, `reverse` :237;
  - callback template ops: `eco.string.foldl/foldr/any/all/map/filter` and `eco.parser.is_sub_char`
    :283-295;
  - bytes-fusion ops: `eco.string.utf8_width/utf8_encode/utf8_decode` :302-336.
- **Compiler switches** (`compiler/src/Compiler/Config.elm:84-120`):

  | Switch | Default | JVM profile | What it emits |
  |---|---|---|---|
  | `stringLengthOp` | on | on | `eco.span.length` |
  | `appendSplit` | on | on | `eco.string.append` |
  | `stringOrderIntrinsic` | on | on | `eco.string.cmp3`/`cmp_order` |
  | `valueEq` | on | on | `eco.string.eq`, `eco.value.eq` |
  | `spanIntrinsics` (SPAN_020) | on | **off** | see below |
  | `bytesFusion` | on | **off** | `eco.string.utf8_*` |

  The JVM profile is `test/jvm/eco-jvm-profile.json`. With `spanIntrinsics` on, String's slice (so
  left/right/drop*), reverse, startsWith/endsWith, toUpper/toLower, toInt, cons and `++` compile to
  `eco.span.*` sequences with `eco.string.shape/width/utf8_enabled/rest_view/reverse`
  (`Compiler/GenerateMlir/StringSpan.elm`, SPAN_011, SPAN_019). foldl/foldr/any/all/map/filter and
  `Parser.isSubChar` become template ops (SPAN_013), and the elm/parser span sequences
  (`GenerateMlir/ParserSpan.elm`) are emitted. Off, all of these are plain kernel calls.
  - `Config.stringTinySliceLimit` (128) also exists.
  - SPAN_013 mentions switches `stringTemplates` and `stringSpanOps`. **Neither exists in `compiler/src`**
    (grep finds nothing). Both are governed by `spanIntrinsics`, so that invariant text is stale.
- **JVM converter's handling** (`runtime/src/codegen/jvm/EcoToJvmHeap.cpp:450-479`):
  - `eco.span.length` → `Rt.stringLength`;
  - `eco.string.append/from_int/from_float/cmp_order/cmp3/eq` → `Rt.stringAppend/…`;
  - it rejects any other `eco.span.*`, `eco.string.shape/width/rest_view/flat/utf8*`, and other
    `eco.string.*`, naming the switch to turn off (`EcoToJvmFunction.cpp:169-185`).
- **Native-only passes touching strings:**
  - `EcoSpanTemplate` (`Passes/EcoSpanTemplate.cpp:291-…`) expands the String template ops over rope leaves;
  - `SpanToLLVM` (`StringWidthOpLowering` :2374, `StringShapeOpLowering` :2392, `StringFlatOpLowering`
    :2422, `StringRestViewOpLowering` :2566);
  - `EcoCompareCaseRewrite` (string `cmp_order`/`cmp3` into sign tests, CGEN_075(c));
  - `expandValueEqFastPath` and `expandStringDataMarkers` (`EcoBackend.cpp:2681`, ~2850);
  - literal slot caching (`EcoToLLVMGlobals.cpp:832-965`).
- **Runtime helpers for those ops** (`RuntimeExports.cpp` ~4950-5240):
  - `eco_string_data`, `eco_string_check_width`;
  - `eco_string_flat`, `eco_string_flat_cached`;
  - `eco_string_eq`, `eco_string_extract`/`eco_string_view` (`sliceCopy`/`sliceShare`);
  - `eco_string_builder_alloc`, `eco_utf8_strings_enabled`;
  - `eco_string_scratch_mark/push_cp/push_unit/finish` (SPAN_012);
  - `eco_string_leaves_mark/push/pop`, `eco_string_leaf_at`.

---

## 7. String-touching kernel entry points, and how they read content

**The accessor API** (the boundary every kernel uses; `StringOps.hpp`, `HeapHelpers.hpp`;
`data-structures.md:142-148`, `elm-kernel.md:33`):

- **Shape and length:**
  - `StringOps::length(void*)` / `rawLen` / `alloc::stringLength`: the unit count from the header;
  - `isEmpty(HPointer)`: the Empty constant;
  - form predicates `isLeaf`, `isSlice`, `isRope`, `isUtf8`, `isUtf8Leaf`, `isUtf8View`.
- **Random access:** `charAt(void*, i64) -> u16`, O(1) or O(height); `codePointAt(str, len, i&)`.
- **Contiguous views:**
  - `utf8Bytes(o) -> (const u8*, n)` for a UTF-8 form;
  - `singleSegmentView(o) -> (const u16*, n)` for a leaf, large String or slice;
  - `UnitRun unitRun(o)` (wide or bytes);
  - `flatStringChars` / `alloc::flatStringView` for a leaf or large String only.
- **Iteration:**
  - `forEachSegmentEx(str, u16cb, u8cb)` (zero-copy, both widths);
  - `forEachSegment(str, cb)` (UTF-16 only, widening);
  - `forEachSegmentFrom(str, off, len, …)`;
  - `copyInto(str, u16*)`; `SegCursor`/`collectSegs` for lockstep walks.
- **Copy-out:**
  - `toStdU16String(str) -> std::u16string`;
  - `toStdString(str) -> std::string` (WTF-8 for lone surrogates);
  - `narrowAsciiToStack`.
- **Flattening:** `ensureFlat(HPointer)` (≤ flatten limit) and `flattenToLeaf(HPointer)` (always). Cached
  rope copies via `eco_string_flat`.
- **Builders:**
  - `alloc::allocString(u16*, n)` and `allocStringBlank(n)`;
  - `alloc::allocStringFromUTF8(std::string)` (lenient, ASCII → UTF-8 form);
  - `StringOps::makeUtf8LeafFromBytes`, `allocAsciiOut` + `finishAsciiOut`;
  - `makeSlice`, `makeUtf8View`, `makeRope`/`appendRope`, `fromChar`, `fromInt`, `fromFloat`.

**Entry points (each line: how it reads content):**

- **elm/core String** (`elm-kernel-cpp/src/core/StringExports.cpp:20-491` → `String.cpp` → `StringOps`):
  - `length`: header.
  - `append`, `join`, `concat`: §3.2.
  - `cons`: segments/bytes.
  - `uncons`: `firstCodePoint` via `unitRun`/`charAt`, rest shared.
  - `fromList`: list walk.
  - `slice`: `sliceMode`.
  - `split`, `contains`, `indexes`, `startsWith`, `endsWith`: `unitRun` in place, segment walk for ropes,
    cached flat copy for repeat searches.
  - `lines`, `words` (`String.cpp:133-330`): copy-out.
  - `reverse`, `toUpper`, `toLower`: UTF-8 bytes or segments.
  - `trim*`: `toStdU16String`, then `slice`.
  - `toInt`, `toFloat`: `narrowAsciiToStack`.
  - `fromNumber(_Int/_Float)`: `fromInt`/`fromFloat`.
  - `map`, `filter`, `any`, `all`, `foldl`, `foldr`: the `CharSnapshot` copy (≤ 256 units inline on the C
    stack, else a vector; `StringExports.cpp:243-280`), then closures per code point.
- **elm/core Char** (`CharExports.cpp`): no String content.
- **Utils** (`Utils.cpp:388,426,607,654,966`; `UtilsExports.cpp:43-62,188-195`): equality and compare via
  `StringOps::equal`/`compare`; `++` via `StringOps::append`.
- **Debug.toString / Debug.log** (`RuntimeExports.cpp:3682-3690` `print_value`): `print_string` uses
  `for_each_code_point` (`charAt` per unit, joins valid pairs) with `_Debug_addSlashes` escapes
  (`print_escaped_cp` :3293). `DebugExports.cpp` uses `toStdString` for tags.
- **Json** (`elm-kernel-cpp/src/json/JsonExports.cpp`):
  - encode and field names via `forEachSegmentEx` (:585-588, :639-652, :775);
  - error and message text via `toStdString` (:106-109);
  - parsed strings via `makeUtf8LeafFromBytes` or `allocStringBlank` (:619-626);
  - WTF-8 tape strings via `stringOfWtf8` (:1116-1120);
  - `JsonWrite.cpp` uses `forEachSegmentEx`.
- **Regex** (`RegexExports.cpp:161-201`): input as `toStdU16String`/`forEachSegmentEx` into a
  `std::u16string`; outputs via `allocString` or `AsciiOut`.
- **Bytes** (`BytesExports.cpp`):
  - `getStringWidth` (:335-) and `write_string` encoding (:236-275): UTF-8 form bytes directly; a flat leaf
    in place; others via `toStdU16String`.
  - `read_string` (:609-630) → `decodeUtf8Bytes` (`ElmBytesRuntime.cpp:253-`): strict scan.
  - Fused codecs use `elm_utf8_*` (BFOPS_032), native only.
- **Parser** (`ParserExports.cpp:182-360`: `isAsciiCode`, `isSubChar`, `isSubString`, `findSubString`,
  `chompBase10`, `consumeBase`, `consumeBase16`): the `ParserStr` view (bytes, wide units, or a rope read
  leaf by leaf), zero-copy.
- **Url** (`UrlExports.cpp`): `toStdString` in; `allocStringFromUTF8`/`allocString` out.
- **Http** (`HttpExports.cpp`, `HttpEffectManager.cpp`): `toStdString` in; `allocStringFromUTF8` out.
- **VirtualDom** (`VirtualDomExports.cpp:84`, `HtmlWriter.cpp`): `toStdU16String`/`toStdString`.
- **eco/kernel** (`eco-kernel-cpp/src/eco-kernel/KernelHelpers.hpp:46-58`): `toString` = `toStdString`,
  `fromString` = `allocStringFromUTF8` (File, Console, Env). `Hash.cpp:20-82` uses `utf8Bytes` or `charAt`.
- **eco/system** (`system-kernel-cpp/src/eco-system/Core/Core.cpp:33-35` `toStdString` → eco/kernel
  `toString`; 53 `allocStringFromUTF8` sites): copy in as UTF-8 and out through the lenient decoder.

---

## 8. Native tests that pin representation behaviour

C++ unit tests (`test/allocator/`), not portable as-is, but they are the spec of each case:
- `StringFormsCompareTest.cpp`: equality and compare across all six forms (HEAP_025).
- `SliceRepresentationTest.cpp`, `StringOpsTest.cpp`.
- `Utf8StringTest.cpp`, `Utf8Test.cpp`: the UTF-8 forms and the scanner.
- `StringHashSlotTest.cpp`, `StringHashComposeTest.cpp` (HEAP_088).
- `StringRopeSearchTest.cpp`.
- `test/codegen/uncons_fusion_inline.mlir` (the pass).

Elm E2E tests reusable by a JVM port (each has `-- CHECK:` lines). The ones that build ropes, slices,
large and UTF-8 forms on purpose:
- `test/elm-conformance/src/`:
  - `UnconsFusionTest.elm` (fused and unfused sites over flat, slice, rope; text with é and U+1F600)
  - `UnconsFormsTest.elm` (uncons over every flat form incl. large ASCII/UTF-16, slice-of-slice, 1-unit)
  - `SliceFormsTest.elm` (lengths around 31/32 and 128/129, slices of slices and views, ropes, negative indices)
  - `StringEqFormsTest.elm` (`==` across forms)
  - `StringSliceReverseSpanTest.elm`
  - `RopeSearchRepeatTest.elm` and `StringRopeSearchTest.elm` (repeat search on ≥ 4096-unit ropes)
  - `ParserRopeSourceTest.elm` and `ParserRopeAlternationTest.elm`
  - `StringCallbackTemplatesTest.elm`, `StringAffixTest.elm`, `StringCaseTest.elm`, `StringConsTest.elm`,
    `StringKernelEdgeTest.elm`, `NonBmpStringTest.elm`, `BytesDecodeStringTest.elm`, `DebugToStringTest.elm`,
    `UrlPercentDecodeInvalidUtf8Test.elm`
- `test/eco-mlir/src/`:
  - `StringRopeLeavesTest.elm` (a surrogate pair split across rope leaves; ropes built from ≥ 16 Ki operands)
  - `StringTemplateGcTest.elm`, `StringTemplateTiersTest.elm`, `StringSpanSliceReverseTest.elm`,
    `StringEqOpTest.elm`
- `test/elm-core/src/`:
  - `StringRopeContentTest.elm` (140 000 units by 1400 appends)
  - `StringRopeFoldlSliceTest.elm`, `StringLargeSliceTest.elm`, `StringCreationMatrixTest.elm`
    (same text four ways: `==`, Dict, `case`)
  - `StringOpChainSurvivalTest.elm`, `StringZeroLen*Test.elm` (6 tests)
  - `StringAstral*Test.elm` (7 tests: uncons, fold, map, reverse, toList/fromList, any/all/filter)
- `test/elm/src/StringLengthFormsTest.elm` (length of empty, ASCII, UTF-16, 5000-repeat, 290-unit slice,
  140 000-unit `++`).
- `test/elm-parser/src/ParserLargeRopeInputTest.elm` (140 000-unit rope, sliced and wide inputs).
- `test/eco-elm-core/src/StringSliceOfLargeParentGCTest.elm`, `test/eco-elm-bytes/src/BytesSliceOfLargeParentGCTest.elm`.
- `test/elm-bytes/src/`: `DecodeStringReprMatrixTest.elm` (decoded lengths 31/32/33/200 vs literals),
  `DecodeStringUtf8ViewTest.elm`, `DecodedStringAsKeyTest.elm`.
- `test/eco-divergence/src/StringLoneSurrogateTest.elm` (only valid pairs join) and `DecodeStringStrict*Test.elm`.
- `test/elm-bugs/src/CoreIssue1060StringToListLoneSurrogateTest.elm`.

The rope tests size their ropes past the default thresholds (16 Ki operand, 128 Ki total, 4096-unit search
copy). A Java port with different thresholds still gets correct results, but does not exercise its own
rope paths unless its thresholds are no larger than native's.

---

## What a faithful Java port must reproduce

1. Every index, length and slice position in **UTF-16 code units**. Slicing may cut surrogate pairs.
2. **Char = code point**:
   - only a valid high+low pair joins;
   - a lone surrogate is a Char of its own unit value;
   - encoding above 0x10FFFF gives U+FFFD;
   - `foldr` decodes backwards with the same pairing;
   - `reverse` keeps valid pairs in order;
   - `filter` keeps original units;
   - `split ""` gives code points.
3. **One empty String = `Empty.INSTANCE`.** Never a zero-length String object, from every constructor
   (append with an empty side returns the other; slice of an empty range; filter keeping nothing;
   Bytes/JSON/Regex/IO producers).
4. **Ordering by unsigned UTF-16 units**, prefix first, unclamped sign tested against 0. Equality is by
   units across all forms.
5. **Value hash = CRC32C over the units as LE byte pairs** (ASCII byte b → (b, 0)), then
   `nonZero(fmix32(raw ^ n))`. It must be form-independent (already JVM_KERN_004). A cached slot is
   optional, but if kept it must cache `raw`, use 0 for "not computed", and be filled with a racy-benign
   write.
6. **The text the outside world sees** (byte-exact):
   - UTF-8 output writes lone surrogates as 3-byte WTF-8 (`toStdString`, `Bytes.Encode.string`, `getStringWidth`);
   - the Debug content printer writes U+FFFD and `print_string` escapes per `_Debug_addSlashes`;
   - IO input decodes leniently (`allocStringFromUTF8`);
   - `Bytes.Decode.string` decodes strictly (`Utf8::scan`: rejects overlong, surrogates, > 0x10FFFF,
     truncated, stray).
7. **Kernel quirks:**
   - Parser `isSubChar` advances 2 for any surrogate unit;
   - `indexes` is non-overlapping and `[]` for an empty needle;
   - `toInt` accepts `+`, ASCII only, ≤ 64 units;
   - JS whitespace set for trim and words (`isJsWhitespace` `StringOps.hpp:1429-1439`);
   - simple case mapping, length-preserving.
8. **If the port adopts forms** (recommended shapes from native):
   - an ASCII byte[] form gated on strictly all bytes < 0x80, so `length = bytes.length`;
   - UTF-16 char[] flat;
   - slice `{base, offset, len}` that always collapses to the root base;
   - rope `{left, right, len}` with an iterative (non-recursive) walk;
   - thresholds: tiny slice copy ≤ 128 units, rope when total > 131072 or an `++` operand ≥ 16384, leaf
     merge ≤ 1024, balanced merge-stack for concat/join, `uncons` rest always shared;
   - no reader may recurse proportionally to rope height (`charAt` loops; segment walks use an explicit stack).
9. **No in-place conversion of a published String.** The flattening memo is a side table
   (`eco_string_flat`: 4 entries per thread, 16 MiB budget). Widening and healing make new objects.
10. **`String.uncons` on the JVM always arrives un-fused** (kernel call + get_tag/project). A Java
    `uncons` that returns a shared rest (slice) is what makes the lexer's `uncons (dropLeft i s)` loop
    linear instead of quadratic in allocation. The `dropLeft` is an `Elm_Kernel_String_slice` call, so
    whether it copies (≤ 128) or shares decides the cost.

## Open questions (not settled from the code)

1. **"Safe ASCII set":** no code or doc uses the term. If the master plan means something narrower than
   0x00-0x7F (for example excluding control characters or `"`/`\` for printing), that is a new JVM-side
   design, not a native one.
2. `string_tiny_slice_limit` (runtime) and `Config.stringTinySliceLimit` (compiler) can diverge by
   configuration (SPAN_011). Which one a JVM runtime should read, if it becomes configurable, is not
   specified.
3. HEAP_071's amendment says Empty equals a zero-length heap String on equality and ordering paths.
   `data-structures.md:170` says only the kernel's boxed comparison does. The two disagree. Moot while no
   zero-length String exists.
4. SPAN_013 names `stringTemplates` / `stringSpanOps` switches that do not exist in `compiler/src`; only
   `spanIntrinsics` gates them. The invariant text looks stale.
5. Whether the JVM should reproduce native's **memory retention** (a 32-byte Bytes-decoded view pinning a
   whole Bytes buffer; `uncons` rests pinning their source) is a design choice. Native does no
   compaction, and nothing observable depends on it.
6. `StringOps::padLeft`/`padRight` take a `u16 padChar` (`StringOps.hpp:1548,1593`), which cannot hold an
   astral Char. Whether any export reaches them with an astral Char was not checked (elm/core's
   `padLeft` is Elm code over `repeat`/`++`).
7. The forms are chosen only for performance, and the six native forms are not observable from Elm. Native
   gives no guidance on which subset the JVM needs. The measurements belong to RB (JVM census).
