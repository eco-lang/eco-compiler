# JVM backend: strings, bytes and lists

How the JVM backend represents and operates on Elm Strings, value hashes, `elm/bytes` values and lists,
and the research behind each decision. Code: `runtime/jvm/src/eco/runtime/`, `<lib>-kernel/jvm/src/eco/kernel/`
and `runtime/src/codegen/jvm/`. Related pages: [README.md](README.md) (pipeline, the JVM profile,
testing), [lowering.md](lowering.md), [values-and-shapes.md](values-and-shapes.md) (shape and cell
classes, boxing), [closures-and-calls.md](closures-and-calls.md) and
[kernels-and-platform.md](kernels-and-platform.md).

The rules are invariants in `design_docs/invariants.csv`: JVM_STR_001-010, JVM_HASH_001-002, JVM_KERN_004,
JVM_ARRAY_001, JVM_EQ_001-002, JVM_SPAN_001, JVM_REP_007, JVM_REP_010, JVM_LIST_001-004 and
JVM_CGEN_011-015. "Native" means the design in `runtime/src/allocator/StringOps.{hpp,cpp}`,
`ValueHash.cpp`, `Heap.hpp` and `design_docs/theory/runtime/value-hash.md`, which the JVM follows.

A **unit** is one UTF-16 code unit; every length and position of an Elm String counts units. A **Char** is
a code point. A **form** is one way of holding the same text; forms are never observable.

## 1. Strings

### 1.1 Why `java.lang.String` was replaced

Until phase 5 an Elm String was a `java.lang.String`. Profiling the JVM-hosted self-compile showed that
most of its wall time and nearly all of its allocation went to copying Strings in the lexer:
`unsafeIndex str i = String.uncons (String.dropLeft i str)` is constant-time natively (slices over 128
units are shared, and `EcoUnconsFusion` reads the Char in place), but on the JVM both kernels called
`String.substring`, copying the rest of the source file twice per Char read, plus the JDK's compression
scan for non-Latin-1 sources. Turning on `spanIntrinsics` would not have fixed it. The response is the
slice-sharing `EStr` (1.2-1.4) and JVM uncons fusion (1.7); the lexer step now allocates nothing.

Research RB first established that the change could be made behind `Rt.str` / `Rt.fromJavaString`: no
kernel descriptor names `java.lang.String` and generated code never looks inside a String. It then
measured candidates with profiles polluted by every form, as the compiler's are:

- a **sealed hierarchy** (one subclass per form, virtual accessors) lost inlining ("no static binding")
  once a site saw three subclasses. Rejected;
- **one class with a mutable kind** that flattens ropes in place defeated escape analysis and broke
  immutability. Rejected;
- **one final flat class and one final rope class**, with kernels whose fast path is
  `if (s instanceof EStr e)` and whose Empty and rope handling is out of line, stayed fast in both
  profiles. Chosen;
- `ByteBuffer` and `MemorySegment` read slower than arrays and make larger slices; `char[]` beat UTF-16LE
  bytes for random access and conversion. Chosen: `byte[]` for ASCII, `char[]` otherwise;
- copying on every `++` is quadratic and native's leaf merging costs linear work per append. Chosen: copy
  small results, else a plain rope node.

### 1.2 Representation

An Elm String is one of three things (JVM_STR_001):

| Value | Class | Holds |
|---|---|---|
| `""` | `Empty.INSTANCE` | the one object that is also `()`, `{}`, `[]` and `Nothing` (JVM_REP_002) |
| flat, at least one unit | `EStr` (final) | `byte[] a` or `char[] w` (exactly one non-null), `off`, `len`; caches `hash`, `view` |
| a concatenation | `ERope` (final) | `left`, `right` (`EStr` or `ERope`, never Empty), `len`, `meta`; caches `flat`, `hash` |

The **byte form** holds bytes all below 0x80, one per unit (native's UTF-8 leaf and view use the same full
7-bit range, HEAP_032); the **char form** holds UTF-16 units. The form is not canonical: ASCII text may be
in either. No zero-length `EStr` or `ERope` exists. `ERope.meta` holds the height (saturated at 63, native
`kRopeHeightMax`) and whether every leaf is in the byte form. The caches are the only fields written after
construction; each receives at most one value (`view` a marker, then one value), so racing fills are
benign.

There is no virtual dispatch on form. Hot `EStrs` entries stay under HotSpot's 325-byte inlining limit and
the small accessors under its 35-byte one. Classes: `EStr` (accessors; a `CharSequence`), `ERope`, `EStrs`
(all static operations), `EStrBuilder` (bytes until the first unit of 0x80 or more, then widened once),
`EStrView` (section 4), `StringLoops` (section 3.2), `StrCheck` (section 1.6).

### 1.3 Semantics

Native's, whatever the form (JVM_STR_002): positions are units and a slice may cut a surrogate pair; only a
high surrogate followed by a low one is one Char, any other unit is a Char of its own value, and a backward
walk yields the forward sequence reversed; equality compares units; ordering compares unsigned units, a
proper prefix first, Empty first, with an unclamped sign (code-unit order, not code-point order); UTF-8
output writes a valid pair as 4 bytes and any other unit, a lone surrogate included, as its own 1-3 byte
sequence. Results are narrowed to the byte form where native narrows them (copied slices, `++`, `join` and
`concat` copies, `cons`, `fromList`, `EStrBuilder`, `fromInt`, `fromFloat`). Kernel quirks are native's
too (parser `isSubChar` advances two units for any surrogate; `indexes` is non-overlapping; `split ""`
gives code points).

### 1.4 Slices, appends and ropes

Constants of `EStrs` (JVM_STR_003):

| Operation | Rule |
|---|---|
| slice (`slice`, `left`, `right`, `dropLeft`, ...) | up to `SLICE_COPY_MAX` = 128 units a copy (byte form when ASCII; a one-unit ASCII slice is one of 128 shared objects), longer a new `EStr` sharing the array, the whole range the String itself |
| rest of an uncons (`unconsRest`, `restFrom`) | always shares |
| `++` | Empty gives the other side; up to `APPEND_COPY_MAX` = 1,024 units one copy, longer one `ERope` node, no leaf merging |
| `join`, `concat` | up to `CONCAT_COPY_MAX` = 131,072 units (native `string_flatten_limit`) one copy, longer a balanced rope by a merge stack |

The slice limit is native's `string_tiny_slice_limit`. The append limit is the JVM's own: native copies up
to 128 Ki units while both parts are under 16 Ki, which on the JVM makes "build a text by small appends"
quadratic. The merge stack merges while the part below is no longer than the top, keeping the height
logarithmic.

Slices never chain (a slice of a slice points at the root array), and a shared slice pins its array, as
natively. A slice of a rope descends (at most 64 steps) while the range lies in one child. A reader that
needs indexed access to a rope (equality, ordering, uncons, search, templates, `Rt.str`) flattens it once
(`EStrs.flat`) and caches the copy in `ERope.flat`. No walk recurses with a rope's depth (loops or explicit
stacks: `EStrs.fill`, `Segments`), except the composed hash, bounded by the height. Lengths are `int`.

### 1.5 Literals and edges

A non-empty literal is a static field `$s<k>` of the generated class that uses it, one per distinct text,
set once in `<clinit>` by `EStrs.lit` from an `ldc_w` text (in pieces beyond the 65,535-byte constant
limit), used by `getstatic` (JVM_STR_005). Fields are `private static final` when the initialiser fits in
60,000 bytes; otherwise `<clinit>` calls helpers `$lits<j>`, keeping every method under the 64 KB limit. A
String `case` compares with the same fields through `Rt.stringEq`; `""` is `Empty.INSTANCE`; no
`invokedynamic`. There is no global intern table: native interns each literal once in permanent space with
its hash filled; the JVM shares per class and hashes a literal on first use. The only process-wide shared
Strings are the 128 one-unit ASCII ones.

Edges (JVM_STR_006): a kernel handing text to a JDK API converts with `Rt.str` (one copy; a rope flattened
first) and back with `Rt.fromJavaString` (`EStrs.fromJava`), which is fine at edges and never inside
per-Char loops. Text entering or leaving as bytes (files, streams, sockets, HTTP, `Bytes` codecs, ports)
never passes through a `java.lang.String`: `EStrs.fromUtf8` is native's lenient decoder,
`fromUtf8Strict` is `Bytes.Decode.string`'s strict one (null on malformed input), and `utf8Length`,
`writeUtf8`, `toUtf8` and `eco.kernel.system.io.stream.Utf8Text` encode (`Utf8Text` walks rope leaves and joins a
pair split across two). `EStr` is a `CharSequence` with content `equals` and `hashCode` (the value hash),
so kernels may key Java maps with Elm Strings; `ERope` has the same `equals`/`hashCode` but is flattened
before any JDK API sees it.

### 1.6 The check mode and the differences from native

A stray `java.lang.String` as an Elm value is invisible to `javac` (the type is `Object`), so `Rt.isStr`
and the failure paths of `Rt.str`, `Structural` and `ValueHash` throw `StrCheck.Violation` (an `Error`).
`-Deco.strings.check=true` makes the `Rt.string*` helpers, the `Shapes` store helpers, `Structural`,
`ValueHash` and Json fail at the first one; `=log` records each text and site once (to
`-Deco.strings.check.file`). It is a `static final`, free when off. `run-jvm-e2e.js --strings-check` runs
the tier in log mode and fails a test that leaves a record.

Differences from native change no output (Debug output of Strings is byte-identical): two forms instead of
six (no large String, no separate slice or view objects); no String views onto `Bytes` (decoding ASCII
copies); ropes from 1,025 units instead of 16 Ki; rope readers flatten once and cache the copy in the node
rather than walking segments in lockstep or using native's per-thread side cache; uncons fusion also
matches 0xFFFD; `int` lengths.

### 1.7 Uncons fusion

Shared slices remove the lexer's copying but not its allocation (a dropped String, a rest, a `Maybe`, a
tuple per Char). `eco-jvmc` rewrites the eco module before conversion (`EcoToJvmUncons.cpp`, JVM_STR_007):

- `Elm_Kernel_String_uncons` whose result is only tag-tested and projected to its Char and rest becomes
  `unconsChar(s)` (an `i32`, -1 for empty; each tag test a comparison with 0) and, per rest use,
  `unconsRest(s)`.
- When `s` is the only use of a call of elm/core's `String.dropLeft`, recognised by its body
  (`if n < 1 then s else slice n (length s) s`, directly or through one forwarding wrapper), the pair
  becomes `charFrom(n, str)` / `restFrom(n, str)` and the drop disappears. Native fuses only the uncons.

The match conditions repeat native's `EcoUnconsFusion.cpp`, plus a tag test against 0xFFFD (Empty, which is
`Nothing` under the JVM profile). The native pass is not shared because it emits native span ops the JVM
does not lower. The four kernels in `eco.kernel.elm.String` take constant time on an `EStr`; `restFrom`
shares the array; a lone low surrogate at the position is its own Char. `ECO_UNCONS_FUSION=0` turns it off;
`eco-jvmc --emit=eco-mlir` shows the result.

## 2. Hashing

### 2.1 The String hash

Native's definition v4 (JVM_STR_004): the raw state is the CRC32C register (reflected 0x82F63B78) from
0xFFFFFFFF over every unit as two little-endian bytes (a byte-form unit `b` as `b`, 0), without the final
inversion; the hash is `nonZero(fmix32(raw XOR length))`; the walker mixes `kString` and the hash, or
`kEmpty` for Empty. Being over units, it is form-independent, which it must be since forms are not
canonical. Short runs use slicing-by-16 tables; from 256 char-form or 4,096 byte-form units the JDK's
`CRC32C` intrinsic runs over the widened units, joined by CRC combine (`combineRaw`).

`EStr.hash` and `ERope.hash` cache the raw state (0: not computed). A rope's state is composed from its
children's (`rawFill`), never by flattening. Equality uses the cache: two Strings whose states are both
known and differ are unequal without reading a unit (HEAP_088(d); for two byte-form Strings only from
`HASH_MIN` = 32 units). Equality never computes a hash.

**The append hash rule** is native's policy (`composeTwo`, `composeRaw`, `composeParts`): a `++`, `join` or
`concat` result of at least 32 units gets a state at build when a part is long or already hashed and the
unhashed short parts hold at most 32 units; a long unhashed part is hashed only where native would copy
(both parts under `NATIVE_ROPE_MIN` = 16 Ki, result at most 128 Ki). The JVM builds ropes from 1,025 units
but gives results native's hash. Open item: workloads that append fresh shared slices of a few hundred
units hash each one, below the intrinsic's threshold; accepting this, a faster mid-size CRC, or not filling
the hash of short-lived slices await a user decision (`plans/jvm-phase5-00-master.md`).

### 2.2 The walker

`eco.runtime.ValueHash` ports native `ValueHash.cpp` (definition v6) behind `FNV.hash`, `Hash.hashed`
and every `SeqDict`, `SeqSet`, `HashedDict` and `HashedSet`, bit-exact with native for the same
representation (JVM_KERN_004). The JVM profile's representation differs from native's default (no erased
wrappers, nullable Maybe or tagged unions), so a value hashes as a native build with that representation
would. Program output depends on hash values (`Kv` folds visit in trie order); the compiler's output does
not. The walker dispatches by `instanceof` chains, never a pattern `switch` (which is `invokedynamic`),
split so hot methods stay under 325 bytes. `eco.kernel.eco.Hash` gives eco/kernel's String hashes over units
(`string64` FNV-1a 64 via `EStrs.fnv1a64`; `stringWithSeed`), reading ropes run by run.

### 2.3 Hash ops and hash slots

Under `hashIntrinsic` and `hashedSpine` (on in the JVM profile) the compiler emits `eco.hash`, typed
`eco.hash.mix` chains ending in `eco.hash.finish`, `eco.hash.walk` for fields it does not unroll,
`eco.hashed.value`, and for `Hash.hashed (Ctor ...)` a construct carrying `hash_slot` plus
`eco.hashed.view`; `hashedSpine` adds `<f>$hashed` workers, ordinary functions to the JVM.
`EcoToJvmHash.cpp` lowers each op to one `invokestatic` of a helper of a few dozen bytes that HotSpot
inlines: `ValueHash.hashInt/hashFloat/hashChar/hash` and `eco.runtime.HashOps` (JVM_HASH_001). Helpers
are not kernel symbols. A running state is a u32 zero-extended in a `long`; `eco.hash.walk`'s two results
come back packed (items in bits 32-63, signed; state in 0-31) and are unpacked by mask and arithmetic
shift. Each helper is exactly the walker's step (CGEN_095): a key hashed by a chain in one function and by
the kernel in another must agree, or lookups silently miss. `ECO_HASH_INLINE=0` routes Bool and Hashed
hashes through the walker, as natively.

**Hash slots.** `hashedSpine` pays off natively because the compiler's type-interning constructors build a
node with a hash slot and later `Hash.hashed` calls read it instead of rewalking. The JVM's `Hashed` is a
wrapper, which `Hash.value` strips, so the slot had to travel with the object; and since projections
`checkcast` the per-layout class, a slotted object must be that class or a subclass. Research RC compared
an `int` slot in the base `Custom` (every constructor object of every program pays) with **slotted
subclasses** (only slotted objects pay, as natively). Chosen: subclasses (JVM_HASH_002). For each layout a
module constructs with `hash_slot`, `eco-jvmc` emits `Custom<RLE>$H` implementing `eco.runtime.HashSlot`;
a generated constructor class is final unless its `$H` is needed, the runtime's 1-3-slot constructor
classes are never final, records, tuples and cells always are. Only a top-level hash reads or fills the
slot (`ValueHash.hash`, `FNV.hashed`, `HashOps.view`, which fills it from one walk); the walker never
trusts a nested slot. Equality, ordering and printing are the layout class's.

## 3. Span intrinsics, templates and equality

### 3.1 What stays off

`spanIntrinsics` mixes three things (research RD): span sequences for JsArray get/set/length/push/slice;
span sequences for String slice/reverse/affix/case/toInt/cons/`++` and parser intrinsics; and the
String/Parser callback templates. The first two encode native memory and native String forms (widths,
shapes, `rest_view`, small-u8 builders), meaningless for `EStr`, and the JVM kernels they replace are tiny
static calls C2 inlines anyway. So `spanIntrinsics` stays off and the wanted parts got their own
native-neutral switches (JVM_PROFILE_002, see [README.md](README.md)): `stringTemplates` (the callback
templates alone), `eco.string.append` for String `++` instead of the polymorphic `Utils.append`,
`arrayTemplates` (already independent), and `valueEqTypes` (3.4). The only span family lowered is bytes
(5.2).

Templates matter because a kernel loop that applies closures has one call site shared by every closure of
the program, which C2 sees as megamorphic and does not inline; a loop at the call site calls one known
static method.

### 3.2 String and array templates

String (JVM_STR_008, `EcoToJvmString.cpp`): `String.foldl`, `foldr`, `any`, `all`, `map`, `filter` and
parser `isSubChar` are `eco.string.*` / `eco.parser.is_sub_char` ops. With a direct callee (captures, the
Char as `i32`, the accumulator for a fold; known, not wide, not a CAF, one result) the op is a loop at the
call site over the flat String's code points (`StringLoops.flat`), forward with `codePointAt` or backward
with `codePointBefore` for `foldr`, calling the callee by `invokestatic`; `any`/`all` stop early; `map` and
`filter` build through `EStrBuilder`. Otherwise it is the kernel call or its typed twin. Native walks rope
leaves in place; the JVM flattens once.

Array (JVM_ARRAY_001, `EcoToJvmArray.cpp`): JsArray `map`, `indexedMap`, `initialize`, `foldl` and `foldr`
follow the list recipe (6.4): with a direct callee, a counted loop over the array in its element class,
obtained through `JsArrays.longsOf/doublesOf/charsOf/objectsOf` (an empty array of that class for the
shared empty JsArray, an exception on a real kind mismatch, so a `checkcast long[]` never meets the shared
empty `Object[]`); results stored into a typed array adopted by `JsArrays.of*`; the closure not built.
Callback order everywhere is native's (SPAN_014): first to last, `foldr` last to first.

### 3.3 String operations and compare

`eco.string.append`, `eq`, `cmp3`, `cmp_order`, the String `eco.span.length`, `from_int` and `from_float`
lower to small `Rt` helpers over `EStrs` (JVM_STR_009). `Structural`, `ValueHash` and `Printer` reach
Strings through the same operations, so every path agrees. `EStrs.compare` tests the first unit, then
compares byte runs under `SHORT_BYTES` = 8 units and char runs under `SHORT_CHARS` = 4 in a scalar loop and
longer runs with `Arrays.compare`: the JDK's own limits, below which `ArraysSupport.mismatch` also loops
per element. A longer scalar limit regressed String-keyed `Dict`s; plain `Arrays.compare` lost on very short
keys.

### 3.4 Structural and typed equality

**Split walker** (JVM_EQ_001). `Structural.equal` used to allocate a work list per call and run a slot
walker far over the inlining limit. Now `equal` is `a == b || notSame(a, b)` and `cmp` tests Int and String
pairs first; each entry stays under 325 bytes and settles identity, Strings, scalars, different families
and different tags without allocating. Each family (Customs, Records, tuples, cells, Dicts, JsArrays) has
its own slot loop, because one generic fast walker was measured to turn megamorphic once Customs and
Records shared it. Nesting recurses to `MAX_DEPTH` = 6, then an explicit work list takes over.

**Typed methods** (JVM_EQ_002, `EcoToJvmEquality.cpp`). The compiler knows the Mono type at every
`eco.value.eq`; under `valueEqTypes` it records it as a discardable `type_id`, which native ignores.
`eco-jvmc` lowers such a site to `Rt.stringEq` for a String, to a generated `Eq.eq$<id>(Object,Object)Z`
when it can specialise the type, else to `Rt.valueEq`. A method is `Structural.equal`, only faster:
identity first, fast paths guarded by `instanceof` of the layout's class and the type's tags, anything else
handed to `Structural`. A list loops over cells and hands over at the first chunk view whose run continues
(6.2). No method for a type that can reach itself (so methods never recurse with the data), type
variables, functions, Bool, Unit, wide layouts, empty records, erased kinds, elm/core's Dict, Set and
Array, or reserved tags (0xFFF0 and up). Large constructor types get one helper per constructor, keeping
hot methods under 325 bytes.

## 4. String search

`String.contains`, `indexes`, `split` and parser `findSubString` go to `EStrs.indexOf`, which searches the
flat form and chooses among three filters per search (JVM_STR_010; research R1;
`plans/jvm-phase6-02-string-search.md`).

**The problem.** Native tests 64 positions per step with SIMD compares of the needle's first and last
units and jumps to each candidate by count-trailing-zeros. Plain Java has neither: C2 vectorises the
JVM's branch-free filter only in `int` lanes, widening every byte, and handling a firing block costs far
more than native's jump. A second flaw: a
needle whose first and last units are both frequent made the filter fire in every block.

**Block filter** (`searchBytes`/`searchChars`). After `SEARCH_HEAD` = 32 positions walked one by one,
blocks of `SEARCH_BLOCK_MIN` = 128 to `SEARCH_BLOCK_MAX` = 1,024 positions (doubling while the unit is
absent) are tested for the needle's first unit by a vectorised minimum; a firing block is walked in
sub-blocks of `SEARCH_SUB` = 64. After `SEARCH_SWITCH` = 4 firing blocks without a match the filter moves to
the last unit, and after 4 more (or at once when first and last are equal) to the pair filter.

**Pair filter** (`pairBytes`/`pairChars`): a block is walked only where some position has the first unit
and, `m - 1` on, the last: native's filter without SIMD. Blocks of `PAIR_BLOCK` = 256 doubling to
`PAIR_BLOCK_MAX` = 2,048 while no pair occurs. Slower on clean text, so a fallback.

**View search** (`EStrView`). The one memchr Java reaches without a launch flag is HotSpot's `indexOfChar`
intrinsic behind `java.lang.String.indexOf(int, int)`, which matches native's scan rate but needs a
`java.lang.String`. So a haystack of `VIEW_MIN` = 4,096 to `VIEW_MAX` = 8 Mi units may get a **view**, a
`java.lang.String` copy of its units (Latin-1 from the byte form), made at a search from position 0 of an
`EStr` already searched once (the first search only sets the marker `EStrView.SEEN`). One `indexes` or
`split` walk therefore never pays for a copy, and a second whole search does: native's policy for caching a
rope's flat copy. The search picks the needle's rarest unit by a fixed rank (controls, DEL and non-ASCII,
then other ASCII, then digits, then space and lower case; ties to the earliest), the `memchr` crate's
heuristic, finds candidates with `view.indexOf(unit, at)` and verifies with `regionEq`. After
`VIEW_FALSE_MAX` = 64 false candidates beyond one per 64 units scanned, the rest goes to the block filter.
The view is a cache, never an Elm value; positions stay units.

**A field, not a cache.** The prototype kept a few views in a static array. The product keeps the view in
`EStr.view` (a rope's on its flat copy): with compact object headers the field does not enlarge an `EStr`;
the view lives exactly as long as its String, so nothing global pins a dropped haystack and there is no
eviction policy; and racy benign writes need no thread confinement, where a static cache would.

**Rejected** (measured): the incubating Vector API (needs `--add-modules`, which a jar manifest cannot
carry, warns at every start, is slow on cold calls and fragile under mixed profiles); JDK
`String.indexOf(String)` (slower, pathological on a frequent first unit); SWAR (slower; its `VarHandle`
form is barred from kernels); a byte mask with `Arrays.mismatch`; a one-pass `indexes`; the pair filter as
the primary filter. Two-way and Horspool do not help short needles whose time is in finding candidates.
Searching rope leaves in place was not pursued: flattening once is what makes JVM rope searches cheap.

## 5. Bytes

### 5.1 Representation and the unfused path

A non-empty `Bytes` is an `ElmBytes` (`data`, `offset`, `length`); the empty Bytes is
`Empty.INSTANCE` (JVM_REP_007, the JVM's HEAP_071). Producers go through `of`, `copyOf`, `slice` and `wrap`
(which owns an array the caller never writes again), all returning Empty for zero bytes. Nothing writes
`data` after construction, so a slice of at least `SLICE_MIN_LEN` = 32 bytes shares the root array, as
native `makeByteBufferSlice`; a shorter one copies. Equality is by content, there is no ordering, and other
kernels make and read Bytes only through this API.

Unfused encoding (`Encoder`): `size` reads only the root (a `Seq` or `Utf8` node carries its width), and
`write`/`writeAt` walk the tree with an explicit stack of list tails, using a `ListCursor` inside chunk
runs. Decoding is always unfused: `Reads` returns `Tuple2(offset, value)` through typed tuple factories,
and a failing read throws the shared stackless `DecodeFailure.INSTANCE`, caught only by `Bytes.decode`.
`Utf8` is hand-written because the JDK's codec writes `?` for a lone surrogate and substitutes U+FFFD
where native fails; decoding is strict, eco's deliberate divergence from elm/bytes' JavaScript.

### 5.2 Encoder fusion

Natively the compiler recognises encoder shapes such as `Encode.encode (Encode.sequence (List.map f xs))`
and its length-prefixed twin, precomputes the width, and emits one buffer allocation and direct stores,
with no encoder value (`bytesFusion.enabled`). Research R2 found the JVM profile's old "off" a scope decision, not an obstacle: the unfused path allocates a tree of short-lived nodes per record and walks it again, and cheaper walking
(a shape-aware `Encoder.write`, direct tag reads in the width sum) could not approach fusion, because the
cost is building the tree. So the profile turns `bytesFusion.enabled` on (a profile setting
only, native-neutral) and `EcoToJvmSpan.cpp` lowers the bytes family (JVM_SPAN_001):

- **A cursor is an `int`.** Nothing moves under a JVM reference, so there is no raw-pointer cursor, rebase
  or builder state; control flow carries it as any `int`.
- **Cursor classes.** `eco.string.utf8_encode` and `eco.bytes.encoder_write` carry only a cursor.
  `analyseCursors` groups cursor values by union-find through the advancing ops and the operands, block
  arguments, results and yields of `scf.while/for/if`, `eco.case` and `eco.joinpoint`/`eco.jump`, and
  resolves each class to one root, an `eco.span.alloc` or an `eco.span.cursor`. No root, or two, is an
  error, never a guess.
- **A hidden array local per root** holds the `byte[]` (and a published object's offset), so no write
  re-reads the buffer object, which the research measured as worth having.

`alloc` is `SpanBytes.alloc(n)` (the width read as u32, with `Encoder.checkedSize`'s limit) and
`ElmBytes.wrap` (Empty for 0), cursor 0; `cursor` is `SpanBytes.arrayOf`/`offsetOf`; `length` is
`ElmBytes.width`; `write` and `write_scalar` are `SpanBytes.putU8` / `put<W><LE|BE>` over byte-array view
`VarHandle`s (integers truncated, f32 rounded from the f64 and stored by raw bits, NaN payload kept);
`copy` is `System.arraycopy`; `finish` emits nothing (SPAN_003: nothing reads the Bytes before it, which is
why filling after `wrap` is safe); `utf8_width`/`utf8_encode` are `Utf8.width`/`encodeInto`;
`encoder_width`/`encoder_write` are `SpanBytes.encoderWidth`/`Encoder.writeAt`. A plain `byte[]` was chosen
over `ByteBuffer` (an extra bounds-checked object and indirection) and `MemorySegment` (a second object,
`VarHandle` accessors anyway), and matches how `ElmBytes` stores Bytes. The same research led to the list
tag peephole: `get_tag == 0xFFFD` is `x == Empty.INSTANCE`, a proven list's tag test `instanceof Cons`
(JVM_CGEN_011, see [lowering.md](lowering.md)).

Not adopted: **decoder fusion** (`bytesFusion.decode` stays off: unfused decoding was already on par with
native; `eco-jvmc` names the switch if a decoder span op arrives), and the **shape-aware `Encoder.write`**
(a modest gain only for unfused encoders).

## 6. Lists

### 6.1 Forward construction

A list is a chain of `Cons` cells with typed heads (`ConsO/J/D/C`, see
[values-and-shapes.md](values-and-shapes.md)) and chunk views (6.2), ending in `Empty.INSTANCE`. `::`
always makes a cell.

With a final `Cons.tail`, every runtime builder collected elements into a growing array and built cells
back to front, and `ListOps.take` walked the whole input to compare `n` with the length, so `List.take k`
cost O(length) (research R3). The fix is **forward construction** (JVM_REP_010): `Cons.tail` is non-final,
and builders make each cell with the empty tail and link it from its predecessor. The rule: *a cell's tail
is written only by the runtime builder that allocated it, only before that builder returns the list, and
never after the cell is reachable from Elm code.* The only writers are the constructor and package-private
`Cons.linkTail`, called only from `ListOps`, `ListBuilder` and `Rt`; generated code never writes a tail; a
cell's tail is never null. Elm values stay on the eco thread (JVM_SCHED_002), so no published cell needs
the final-field guarantee, and HotSpot does not trust instance `final` fields anyway.
`check-jvm-cons-tail-writes.sh` enforces it. `take` now makes one walk of at most `n` elements and returns
the list itself when it ends within them. `ListBuilder` links cells as the map-family templates add them;
`foldr` reads backwards, so it uses `FoldrBuilder`, a subclass holding typed arrays and no cells.

### 6.2 Chunk views

Natively a spine mixes cells with `ConsChunk` views over immutable typed backings (HEAP_037), making
`length` and `drop` constant-time and folds array loops. Research R4 studied carrying this over and
recalled native's history: chunks alone were a net loss natively too (every `x :: rest` outside a loop
allocates a successor view); the gain came from chunk-aware consumers plus producers together, and the map
family returns cells because chunked map results made later hand-written walks pay a view per element.

Two designs: **D1, a separate node class**, the literal port, where an `instanceof Cons` loop would stop
silently at the first chunk and a generated `checkcast Cons<x>` would throw, so a missed site is a wrong
answer (rejected); and **D2, a chunk view is a `Cons`** (chosen, JVM_LIST_003). `eco.runtime.shape.ChunkJ
extends ConsJ` (and `ChunkD/C/O`, from `gen_shapes.py`) implements `ListChunk` with public final fields
`a`, `off`, `end`, `next`: the run `a[off, end)` followed by `next`. The head is the inherited typed field;
the tail field is null while the run continues, and `Cons.tail()` (final, inlined) then computes the next
view. Every walker using `tail()` stays correct: a missed consumer is slow, never wrong. A view at its run's
last element reads exactly as a cell. Views are made only through `Shapes.chunkJ/D/C/O` (via
`shape.Chunks`, so view classes load only with the first view), which check the run; backings are never
written once viewed; `withTail` and `cellAt` on a view make cells. A view records only its run, not
native's total length to the end, so `length` is O(cells + chunks) and an append need not walk its shared
right operand.

Chunk boundaries are not list identity (JVM_LIST_004): equality, ordering, both printers, the value hash,
ports' JSON, Bytes encoding and every kernel and `ListOps` operation see only the element sequence.
`check-jvm-chunk-views.sh` forbids exact-class tests of cell classes and view construction outside
`Shapes`.

Producers before consumers was a measured net loss on the JVM too (escape analysis cannot remove a
loop-carried view), so consumers came first:

- **Runtime and kernels** walk runs: `Cons.chunk()` (non-null for a view whose run continues), then the run
  and `next()`, or `ListCursor`, a small `(node, idx)` position that is scalar-replaced when local.
- **`scf.while` walks** in generated code carry a hidden `int` index beside the node (JVM_CGEN_012,
  `EcoToJvmListCursor.cpp`, the twin of native `EcoListCursor`): a head read inside a run is an array load,
  a step reads the tail field and treats null as "run continues", and only an escaping position becomes a
  view. Non-loop sites keep the allocating `tail()`.
- **Tuple scrutinees** (JVM_CGEN_015): `case (xs, ys) of (x :: xs2, y :: ys2)` in a loop arrives as a
  tuple read only by projections, which hid the lists from the cursor analysis; `eco-jvmc` forwards the
  projections and erases the tuple (tuples are immutable, so this is sound).

### 6.3 Producers

`ChunkBuilder` (native's `ListChainWriter`) builds views over fresh typed backings for `ListOps`
take/reverse/concat/sortWith, `Rt.listAppend`, the List kernel's reverse, take, concat and sorts,
`String.split/lines/words/indexes`, the JSON list decoders and `List.fromArray`. Rules: copy, never share,
except what was shared before (an append's right list, `take`'s list itself); classify each element by
value, a change of kind ending the run; chunk only results of `MIN` = 16 elements or more (native: 4; on the
JVM a short chunk's backing and views cost more than they save, while a larger minimum slowed lists that
are dropped into repeatedly); copy a dropped suffix of fewer than `SUFFIX_CELLS` = 8 run elements to cells;
chain runs of at most `RUN_MAX` = 32,768 elements so a `long[]` stays under G1's humongous threshold.
Native's backing-size rules do not apply: primitive arrays are not scanned and G1 has card marking.
elm/core's `List.range`, recognised by its exact body, is lowered to `ChunkBuilder.range`: cells up to
`RANGE_CELLS` = 32 elements, `long[]` runs above (JVM_CGEN_013). `::` and the map family make cells.

Rejected: rewriting every `scf.while` cons accumulator into a chunk builder (native `EcoListTemplate` Phase
1). It met the list-length and take-drop targets but its per-iteration bookkeeping slowed build-heavy
programs even when no chunk was made, and element-wise building lost to TLAB cell allocation. So
`foldl (\x acc -> x :: acc) []` still gives cells; `plans/jvm-phase6-04-chunked-lists.md` (partial)
records the remaining misses.

### 6.4 List templates and callback order

The JVM profile keeps `list.chunks` on (JVM_LIST_001) first for order: eco's `List.map` calls its callback
first element first only through the `eco.list.*` templates (SPAN_014, SPAN_015), and `Debug.log` makes
the order visible. On the JVM the switch also means the producers above make views and the templates walk
runs.

A template with a direct callee (known, not wide, not a CAF, one result, taking exactly the captures plus
the callback's arguments, with `in_kinds` and `result_kind`) is expanded inline (JVM_LIST_002,
`EcoToJvmList.cpp`): `map`, `indexed_map`, `map2`-`map5`, `filter`, `foldl`, `foldr`, `any`, `all`,
`filter_map`. Heads are read at their kind; a view of the element class is read by its run (a counted loop
for single-list templates, a reader keeping the run in locals for mapN and `filter_map`); the callee is
called by `invokestatic` with captures first and every value at its JVM type, no closure, argument array or
box, and the closure is not built if nothing else reads it. Order is `ListOps`'s: first to last, `foldr`
last to first over the collected heads, `any`/`all` stopping at the first deciding element, mapN at the
shortest list. `sort_with` always stays on `ListOps.sortWith` (native's comparator sequence), as does any
template without a usable callee.

HotSpot never compiles a method over 8,000 bytecode bytes unless run with `-XX:-DontCompileHugeMethods`,
which `java -jar` does not pass, and chunk arms make expansions large. A function whose method would exceed
that budget therefore gets its templates outlined as private static helpers (`<method>~lt<n>`), mapN and
`filter_map` first, identical instances shared (JVM_CGEN_014, `eco-jvmc --arm-budget`).

**Test modes.** Forced-chunk mode (`-Deco.lists.forceChunks=true`) chunks every producer from one element,
splits runs at random, makes one run in five cells, and rechunks map results; the E2E and stress tiers must
match normal mode. `-Deco.lists.viewCount=true` counts views made after a chunk's first, exposing missed
consumers. Self-tests: `test/jvm/selftest/runtime/{ChunkEquivTest,ChunkBuilderRangeTest,ListOpsTest}.java`.

## 7. Tests

Self-tests: `test/jvm/selftest/runtime/EStrsTest.java` (thresholds, a 1,000,000-leaf rope, the hash against
`java.util.zip.CRC32C`), `test/jvm/selftest/eco/runtime/{EStrOracleTest,StringSearchTest,StrCheckTest,StructuralAgreementTest}.java`,
`test/jvm/selftest/eco/runtime/HashOpsTest.java`, `test/jvm/selftest/kernel/BytesTest.java`. Fixtures in
`test/jvm/lowering/` and `test/jvm/dialect/` ([lowering.md](lowering.md)): `string*`, `uncons-fusion`,
`hash*`, `hashed-*`, `value-eq-*`, `array*`, `list*`, `tuple-forward`, `bytes-spans`, `span-error-*`.
E2E: the tier under `--strings-check` and under forced chunks; `UnconsFusionTest`,
`StringCallbackTemplatesTest`, `ArrayCallbackOrderTest`, `ListMapTemplate*`, and the Hash, Hashed, Kv and
SeqDict tests.
