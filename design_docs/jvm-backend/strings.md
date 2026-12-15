# JVM Strings: representation, thresholds, hashing and fusion

This page describes how the JVM backend represents an Elm `String` and how the runtime, the kernels and
the lowering treat it. The decisions are H1 to H9 and H12 to H13 of
[plans/jvm-phase5-00-master.md](../../plans/jvm-phase5-00-master.md); the research behind them is in
`research5/` (RA: native strings, RB: the JVM census and the design measurements, RC: hashing). The rules
are invariants JVM_STR_001 to JVM_STR_010 in `design_docs/invariants.csv`. The native String model, which
this page follows and refers to as "native", is in `runtime/src/allocator/StringOps.{hpp,cpp}`,
`Heap.hpp` and [value-hash.md](../theory/runtime/value-hash.md).

Terms used below:

- A **unit** is one UTF-16 code unit. Every length and position of an Elm String counts units.
- A **Char** is a Unicode code point, as Elm's `Char` is.
- A **form** is one of the ways the runtime can hold the same text. Forms are not part of the value: two
  Strings with the same units are equal, order equal, hash equal and print the same whatever their forms.
- A **rope** is a String made of two other Strings without copying them.

## 1. Representation

An Elm String is a `java.lang.Object` that is one of three things (JVM_STR_001):

| Value | Class | Holds |
|---|---|---|
| `""` | `eco.runtime.Empty.INSTANCE` | nothing: the one object that also stands for `()`, `{}`, `[]` and `Nothing` (JVM_REP_002) |
| a flat String of at least one unit | `eco.runtime.EStr` (final) | `byte[] a` or `char[] w` (exactly one is non-null), `int off`, `int len`, `int hash` |
| a concatenation | `eco.runtime.ERope` (final) | `Object left`, `Object right` (each an `EStr` or `ERope`, never `Empty`), `int len`, `int meta`, `EStr flat`, `int hash` |

An `EStr` is in the **byte form** when it holds a `byte[]`: every byte is below 0x80 and stands for one
unit, so the byte form holds only ASCII text. It is in the **char form** when it holds a `char[]` of UTF-16
units. An all-ASCII text may be in either form. `off` is the index of the first unit in the array and
`len` the number of units, at least 1: no zero-length `EStr` or `ERope` exists, and every operation that
would make one returns `Empty`.

An `ERope`'s `meta` holds its height in bits 0 to 7 (one more than its taller child's, a flat child
counting 0, saturated at 63 as native's `kRopeHeightMax`) and in bit 8 whether every leaf is in the byte
form. `flat` caches a flattened copy and `hash` the String's raw hash state (section 4). These caches and
`EStr.hash` are the only fields written after construction; each only ever receives one value, so two
threads filling one at the same time write the same thing.

A `java.lang.String` is never an Elm value. `Rt.isStr`, `Rt.str`, `Structural` and `ValueHash` fail with
`StrCheck.Violation` (an `Error`, so no kernel's exception handler hides it) when they meet one where an
Elm value belongs.

There is no class hierarchy over the forms and no virtual call that dispatches on the form. Every hot
operation of `eco.runtime.EStrs` tests `instanceof EStr` first, handles the flat case inline, and leaves
`Empty` and ropes to an out-of-line `...Slow` method. This keeps the flat path small enough for HotSpot to
inline (it does not inline a hot method of more than 325 bytecode bytes). RB measured a sealed hierarchy
at 17 to 25 ns a step against a few nanoseconds for this design.

The classes:

- `EStr`: the flat String and its accessors (`length`, `unitAt`, `codePointAt`, `codePointBefore`,
  `isByteForm`, `asciiArray`, `wideArray`, `offset`). It implements `CharSequence`.
- `ERope`: the concatenation node.
- `EStrs`: every static operation, each taking and returning the `Object` String: construction
  (`lit`, `fromJava`, `fromUnit`, `fromCodePoint`, `fromAscii`, `ownAscii`, `fromUnits`, `ownUnits`,
  `fromUtf8`, `fromUtf8Strict`), reading (`length`, `unitAt`, `codePointAt`, `flat`, `toJava`,
  `Segments`, `utf8Length`, `writeUtf8`, `toUtf8`), slicing (`slice`, `sub`), uncons (`unconsChar`,
  `unconsRest`, `charFrom`, `restFrom`), building (`append`, `cons`, `concat`, `join`, `joinArray`,
  `concatArray`), comparing (`equal`, `compare`, `equalsJava`, `startsWith`, `endsWith`, `indexOf`) and
  hashing (`hashRaw`, `hash`, `crcUpdate`, `combineRaw`, `fnv1a64`).
- `EStrBuilder`: a growable buffer that holds bytes until the first unit of 0x80 or more arrives, then
  widens to chars once, so an all-ASCII result comes out in the byte form without a second pass.
- `StringLoops`: the helpers of the String template loops (section 8).
- `StrCheck`: the check mode (section 9).

## 2. Semantics

The semantics are native's (JVM_STR_002):

- Positions and lengths are units. A slice may cut a surrogate pair.
- A high surrogate followed by a low surrogate is one Char. Any other unit, a lone surrogate included, is
  a Char of its own value. Reading backwards (`codePointBefore`) pairs a low surrogate only with the high
  surrogate before it, so a backward walk gives the forward sequence reversed.
- Equality compares units. `Empty` equals only `Empty`.
- Ordering compares unsigned units; the first difference decides and a proper prefix comes first. `Empty`
  comes before every other String. The result is an unclamped sign.
- Encoding to UTF-8 writes a valid pair as one 4-byte sequence and every other unit, a lone surrogate
  included, as its own sequence of 1 to 3 bytes (native `StringOps::toStdString`).
- A result whose units are all ASCII is narrowed to the byte form where native narrows it: copied slices,
  `++` copies, `join` and `concat` copies, `String.cons`, `fromList`, `EStrBuilder`, and the text of
  `String.fromInt` and `String.fromFloat`.

## 3. Slices, appends and ropes

The thresholds are constants of `EStrs` (JVM_STR_003):

| Operation | Rule |
|---|---|
| slice (`String.slice`, `left`, `right`, `dropLeft`, `dropRight`, ...) | at most `SLICE_COPY_MAX` = 128 units: a copy (byte form when all ASCII; a one-unit ASCII slice is one of 128 shared objects). Longer: a new `EStr` sharing the source's array. The whole range: the String itself |
| the rest of an uncons (`unconsRest`, `restFrom`) | always shares, whatever its length |
| `++` (`EStrs.append`) | `Empty` on either side gives the other. A result of at most `APPEND_COPY_MAX` = 1,024 units: one flat copy. Longer: one `ERope` node over the two parts, without merging leaves |
| `String.join`, `String.concat` | up to `CONCAT_COPY_MAX` = 131,072 units (native `string_flatten_limit`): one flat copy. Longer: a balanced rope of the parts (native `buildBalancedRope`) |

A slice of a shared slice points at the root array, so slices never chain. A shared slice keeps its whole
source array alive, as a native slice keeps its base. A slice of a rope first descends, at most 64 steps,
while the range lies inside one child, so slicing one part of a rope does not flatten or copy the rest.

A reader that needs indexed access to a rope (equality, ordering, `uncons`, the template loops, `Rt.str`)
flattens it once through `EStrs.flat`, which caches the copy in the node. Nothing walks a rope by
recursion in proportion to its depth: walks use loops or an explicit stack (`EStrs.fill`,
`EStrs.Segments`). The one recursion, the composed hash of a rope (section 4), is bounded by the height,
which is at most 63.

Lengths are Java `int`s, so a String of more than 2^31 - 1 units cannot be built: the operation throws
`OutOfMemoryError`.

## 4. Hashing

### Definition

The String hash is native's value-hash definition v4 (JVM_STR_004):

- The **raw state** `raw(s)` is the CRC32C register (Castagnoli, reflected polynomial 0x82F63B78),
  started at 0xFFFFFFFF and fed every unit as two little-endian bytes (a byte-form unit `b` as `b`, then
  0), without the final inversion. For `Empty` it is 0xFFFFFFFF (`EStrs.RAW_EMPTY`).
- The String's **hash** is `nonZero(fmix32(raw XOR length))`, where `fmix32` is MurmurHash3's finaliser
  (`EStrs.hash`, `finishRaw`).
- The value-hash walker mixes the marker `kString` and then the hash (`ValueHash.stringHash`,
  `HashOps.mixString`). For `Empty` it mixes `kEmpty` instead.

Both numbers are the same for every form of the same units. Short runs are hashed with slicing-by-16
tables; long ones (from 256 char-form units, or from 4,096 byte-form units) through the JDK's `CRC32C`
intrinsic over the units widened to byte pairs, joined to a running state by the CRC combine operation
(`EStrs.combineRaw`, native `crc32c::combine`).

### Caching

`EStr.hash` and `ERope.hash` cache the raw state; 0 means "not computed yet". A rope's raw state is
composed from its children's states, which are filled in turn, never by flattening it (`EStrs.rawFill`,
native `rawFill`). A rope at the saturated height 63, whose depth nothing bounds, is instead read leaf by
leaf without recursion.

`EStrs.equal` uses the caches: two Strings whose raw states are both known and differ are unequal, decided
without reading a unit (for two byte-form Strings only from 32 units on, native HEAP_088(d)). Equality
never computes a hash itself.

### The append hash rule

`++`, `join` and `concat` give their result a raw state at build time under native's policy 4
(`StringOps.cpp:37-83`, `StringOps.hpp:582-596`; `EStrs.composeTwo`, `composeRaw`, `composeParts`):

- Only a result of at least `HASH_MIN` = 32 units gets a state.
- It gets one when a part is long (32 units or more) or already hashed, and the parts that are short and
  not hashed hold at most 32 units together.
- A long part that is not hashed yet is hashed, and its own cache filled, only where native would copy
  the result: both parts under 16 Ki units (`NATIVE_ROPE_MIN`, native `string_append_rope_min`) and the
  result at most 128 Ki units. Otherwise nothing is composed and the result's cache stays empty.

The JVM's `++` makes a rope from 1,025 units while native makes one from 16 Ki units, but the hash a result
gets at build follows native's rule, not the JVM's choice of form.

## 5. Literals

A non-empty String literal is a static field of the generated class that uses it (JVM_STR_005):

- Each distinct decoded text used in a class gets one field `$s<k>`, numbered in first-use order, and each
  use is a `getstatic`. An empty literal is `getstatic Empty.INSTANCE`.
- The class initialiser sets each field once with `EStrs.lit(java.lang.String)`. The Java text is loaded
  with `ldc_w`; a text longer than 65,535 bytes of modified UTF-8 (the class-file limit of one constant)
  is loaded in pieces and concatenated first.
- When the initialiser code fits in 60,000 bytes the fields are `private static final` and `<clinit>`
  sets them. Otherwise the fields are `private static`, and `<clinit>` calls helper methods `$lits<j>` in
  order, each under that size, so no method approaches the JVM's 64 KB code limit. (`eco-jvmc
  --literal-split-bytes N` lowers the threshold for tests.)
- A case on a String compares the scrutinee with the same fields, in pattern order, through
  `Rt.stringEq`.
- A literal that is not valid UTF-8 is decoded to the units the native lowering stores for it (the
  lenient decoder of `EcoToLLVMRuntime.cpp`).

No `invokedynamic` is used.

## 6. Edges

Text leaves and enters the Elm world in two ways (JVM_STR_006):

- **To and from a JDK API that takes Java text** (number parsing, file paths, process arguments,
  environment variables, URIs, socket addresses): `Rt.str(Object)` gives the `java.lang.String` (`""` for
  `Empty`; an `EStr` copied once; a rope flattened, cached, then copied), and `Rt.fromJavaString(String)`
  gives the Elm String (`EStrs.fromJava`: `Empty` for `""`, the byte form when every char is below 0x80,
  else the char form, lone surrogates kept).
- **To and from bytes** (files, streams, sockets, HTTP bodies, `Bytes.Encode.string`,
  `Bytes.Decode.string`, ports): no `java.lang.String` in between. `EStrs.fromUtf8` is native's lenient
  `allocStringFromUTF8` and never fails. `EStrs.fromUtf8Strict` is `Bytes.Decode.string`'s strict
  decoder: it returns `null`, failing the decoder, on malformed input (a truncated sequence, a stray
  continuation byte, an overlong form, an encoded surrogate, a value above 0x10FFFF). All-ASCII input
  becomes a byte-form copy. `EStrs.utf8Length`, `writeUtf8` and `toUtf8`, and
  `eco.kernel.io.stream.Utf8Text`, encode; `Utf8Text` walks a rope leaf by leaf without flattening it and
  still joins a pair split across two leaves.

`EStr` implements `CharSequence` with content `equals` and `hashCode`: it equals an `EStr` or `ERope` with
the same units, and its `hashCode` is the String's value hash. Kernels may therefore keep Elm Strings as
keys of Java maps. An `ERope` has the same `equals` and `hashCode` but is not a `CharSequence`; it is
flattened or converted before a JDK API sees it.

## 7. Uncons fusion

The compiler's lexer reads its source with `String.uncons (String.dropLeft i src)`. Built literally, that
copies or shares the rest of the source and allocates a `Maybe` and a tuple for every character. `eco-jvmc`
removes those allocations with a rewrite of the eco module before `convert-eco-to-jvm`
(`runtime/src/codegen/jvm/EcoToJvmUncons.cpp`, JVM_STR_007):

- A call of `Elm_Kernel_String_uncons` whose result is only tested for its tag and projected to its
  Char and its rest loses its `Maybe` and tuple. The Char becomes `Elm_Kernel_String_unconsChar(s)`, an
  `i32` that is -1 for the empty String, each tag test a comparison of that number with 0, and each use of
  the rest `Elm_Kernel_String_unconsRest(s)`.
- When the argument is the only use of a call of elm/core's `String.dropLeft`, the pair becomes
  `Elm_Kernel_String_charFrom(n, str)` and `Elm_Kernel_String_restFrom(n, str)`, and the `dropLeft` call
  goes away. `dropLeft` is recognised by its body, `if n < 1 then s else slice n (length s) s`, directly
  or through one wrapper that only forwards its two arguments, not by its name.

The match conditions are those of native's `Passes/EcoUnconsFusion.cpp`, plus one: a tag test against
0xFFFD, the tag `eco.get_tag` gives `Empty`, which is `Nothing` under the JVM profile. The native pass is
not shared because its rewrite builds native span operations.

The four kernels are `eco.kernel.elm.String.unconsChar (Object)I`, `unconsRest (Object)Object`,
`charFrom (J Object)I` and `restFrom (J Object)Object`; the pass declares them when the module does not.
On an `EStr` each takes constant time: `charFrom` reads one or two units, and `restFrom` shares the array.
A lone low surrogate at the position (a pair cut by the drop) is a Char of its own. A rope is flattened
once and the copy cached.

`ECO_UNCONS_FUSION=0` in the environment turns the rewrite off; any other non-empty value prints one
census line on standard error, as natively. `eco-jvmc --emit=eco-mlir` prints the rewritten module.

## 8. Other String operations in compiled code

- `++` is `eco.string.append` (the compiler emits it when `spanIntrinsics` is off) and calls
  `Rt.stringAppend`, that is `EStrs.append`. `eco.string.eq`, `cmp3`, `cmp_order`, the String
  `eco.span.length`, `from_int` and `from_float` call `Rt.stringEq`, `stringCmp3`, `stringCmpOrder`,
  `stringLength`, `stringFromInt` and `stringFromFloat` (JVM_STR_009).
- `String.foldl`, `foldr`, `any`, `all`, `map` and `filter` and elm/parser's `isSubChar` are template
  operations under the profile switch `stringTemplates` (JVM_STR_008). With a callee the lowering can call
  directly, each becomes a loop at the call site over the code points of the flat String, calling the
  callee with `invokestatic`; `foldr` walks backwards, `any` and `all` stop early, and `map` and `filter`
  build through an `EStrBuilder`. Without one, each is the kernel call (or its typed twin). The callback
  order is native's.
- Generic code (structural equality and ordering, the value hash, the printer) reaches Strings through
  the same `EStrs` operations, so every path gives the same answer.

## 9. The check mode

`-Deco.strings.check=true` (or `throw`) makes the program fail with `StrCheck.Violation` at the first
`java.lang.String` used as an Elm value: in `Rt.stringAppend`, `stringEq`, `stringCompare`,
`stringLength` and `estr`, the heap-store helpers of `Shapes`, `Structural`, `ValueHash` and the Json
kernel. `-Deco.strings.check=log` records each distinct text and site once and lets the program go on.
Records go to the file named by `-Deco.strings.check.file`, else to standard error, one line each: the
text as a JSON string, a tab, and the first ten `eco.*` stack frames.

The mode is read once into a `static final`, so the checks cost nothing when it is off. Outside the check
mode a stray `java.lang.String` still fails, later, through `Rt.isStr` or a `ClassCastException`.

`node test/scripts/run-jvm-e2e.js --strings-check` runs every program in log mode with its own record file
and fails a test that leaves a record.

## 10. Differences from native

None of these changes program output: the E2E tier is byte-identical to native, Debug output of Strings
and hash-ordered folds included. They are differences of form, cost or policy.

- **No views onto Bytes.** Both targets keep ASCII text one byte per unit (native's UTF-8 leaf and UTF-8
  view hold only ASCII too), but native's UTF-8 view can share the bytes of a `Bytes` value, while the
  JVM's byte form always has an array of its own. `Bytes.Decode.string` of all-ASCII input therefore
  copies the bytes where native may view them.
- **Ropes start at 1,025 units**, not native's 16 Ki units, because copying is quadratic on the JVM
  (RB §B5). The hash a result gets at build follows native's rule regardless (section 4).
- **No large-string objects and no hash-slot flag.** The cache is an ordinary field of every `EStr` and
  `ERope`.
- **Rope readers flatten.** Equality, ordering, `uncons` and the template loops flatten a rope once and
  cache the copy, instead of walking the segments of two Strings side by side.
- **Uncons fusion also matches a test against 0xFFFD** (section 7), which only occurs under the JVM
  profile.
- **Lengths are `int`**: a String of more than 2^31 - 1 units cannot be built.

## 11. Measurements

`phase5-report.md` has the numbers: the lexer step (`charFrom`, 0.29 ns, nothing allocated), the String
micro-benchmarks, the share of Strings in the self-compile and the compute benchmarks. Two open costs are
recorded there: the append hash rule makes the `string-search-affix-*` benchmarks 2 to 4 times slower,
because each round hashes a fresh 1,023-unit slice (§9.1), and the short-key path of `EStrs.compare`
(§9.2).

## 12. Code and tests

- `jvm/runtime/src/eco/runtime/{EStr,ERope,EStrs,EStrView,EStrBuilder,StringLoops,StrCheck,Rt}.java`.
- `jvm/kernel/src/eco/kernel/elm/String.java` (the String kernels and the four fusion entries),
  `jvm/kernel/src/eco/kernel/io/stream/Utf8Text.java`, `jvm/kernel/src/eco/kernel/elm/bytes/Utf8.java`.
- `runtime/src/codegen/jvm/EcoToJvmHeap.cpp` (literals and the String ops), `EcoToJvmUncons.cpp`,
  `EcoToJvmString.cpp`.
- Self-tests: `jvm/test/runtime/EStrsTest.java` (operations, thresholds, a rope of 1,000,000 leaves, the
  hash against the JDK's `java.util.zip.CRC32C`), `jvm/test/eco/runtime/EStrOracleTest.java` (every
  operation against `java.lang.String` over all forms), `StrCheckTest`, `StringDualTest`,
  `StringKernelEStrTest`, `StringSearchTest` (the search paths, section 13), `PlatformTextTest`, `jvm/test/eco/kernel/io/stream/TextCodecEStrTest.java`.
- Fixtures: `test/jvm/lowering/{string-literals,string-literals-split,strings,strings-direct,uncons-fusion}.mlir`,
  `test/jvm/dialect/{estr-literals,string-direct,uncons-fusion}.mlir`.
- E2E: the whole tier under `--strings-check`; `elm-conformance` `UnconsFusionTest`, `UnconsFormsTest`,
  `StringKernelEdgeTest`; the bootstrap smoke set.

## 13. Search

`String.contains`, `String.indexes`, `String.split` and elm/parser's `findSubString` all go to
`EStrs.indexOf`, which works on the flat form (a rope is flattened once and cached, section 3). It
has three filters and picks between them per search (JVM phase 6, plan 02, decisions K3 and K4;
research in `research6/R1-string-search.md`). The rules are invariant JVM_STR_010.

**The block filter** (`searchBytes`, `searchChars`). The first 32 positions are walked one by one.
After that, a block of 128 to 1,024 positions is tested for the needle's first unit by a branch-free
minimum that C2 vectorises, and only a block where the unit occurs is walked, by sub-blocks of 64.
After 4 blocks where the first unit occurred without a match, the filter moves to the needle's last
unit. After 4 consecutive such blocks on the last unit, the rest of the search goes to the pair
filter. A needle whose first and last units are the same goes to the pair filter at the first switch.

**The pair filter** (`pairBytes`, `pairChars`). A block of positions is walked only when some
position in it has the needle's first unit and, `m - 1` units on, its last, which is native's
first+last filter (`StringOps.hpp:906-990`) without the SIMD. Blocks start at 256 positions and
double up to 2,048 while no pair occurs; a block with a pair is walked by 256-position sub-blocks
filtered again. It scans at about half the single-unit rate on clean text, so it is the fallback,
not the default. It exists for needles whose first and last units are both dense: `|zzz|` in text
with `|` every 32 units cost 780 µs/MiB (bytes) and 880 µs/Mi units (chars) with the single-unit
filters, 17-19 times their normal rate (42 and 52 µs), and costs 79-84 and 95 µs with it, 1.9 and
1.8 times. Fixed 256-position blocks gave 116-132 µs.

**The view search** (`EStrView`). Plain Java has no SIMD compare that matches native's AVX2 filter:
C2 widens bytes to int lanes, so the block filter scans bytes at 24 bytes/ns against native's 56.
The one memchr a Java program can reach without a launch flag is HotSpot's `indexOfChar` intrinsic,
behind `java.lang.String.indexOf(int, int)` (59 bytes/ns on Latin-1 text). It needs a
`java.lang.String`, so:

- A haystack of `VIEW_MIN` = 4,096 to `VIEW_MAX` = 8 Mi units gets a **view**, a
  `java.lang.String` copy of its units: Latin-1 from the byte form, from the `char[]` otherwise
  (the JDK narrows it to Latin-1 when it can).
- The view is made at a search from position 0 of an `EStr` already searched once. The first search
  only marks the `EStr` (`EStrView.SEEN`). So one `String.indexes` or `split` walk, which calls
  `indexOf` once per match, never pays for a copy, and the second whole search does, as native's M1
  caches a rope's flat copy on its second search (`StringOps.cpp:952-1004`). A copy costs about one
  block-filter scan (70 µs/MiB from bytes; 290 µs/Mi units from a `char[]` that narrows).
- The search picks the needle's rarest unit by a fixed rank (controls, DEL and non-ASCII first, then
  other ASCII, then digits, then space and lower-case letters; ties go to the earliest unit), finds
  each candidate with `view.indexOf(unit, at)` and verifies it with `regionEq`.
- After 64 false candidates beyond one per 64 units scanned, the rest of the search goes to the block
  filter (and from there, if need be, to the pair filter): the rarest unit is frequent in this text.

The view is a cache, never an Elm value (JVM_STR_001), and positions stay UTF-16 units (JVM_STR_002).
It lives in the field `EStr.view`, so it lives exactly as long as its String; a rope's view is on the
rope's cached flat copy. Nothing global holds a view, and a kernel searching on another thread is
safe: the field is written racily and benignly, as the hash is, and a `java.lang.String` is safely
published. The view at most doubles the memory of a viewed haystack (one byte per unit for ASCII and
Latin-1 text).

Why a field and not a cache keyed by haystack (the R1 prototype kept four views in a static
array): with compact object headers, the JDK 27 default, an `EStr` is 32 bytes with or without the
extra reference (measured: 32.0 bytes per instance both ways; 32 to 40 without compact headers), so
the field costs nothing. It also needs no thread confinement, no eviction policy and no budget, and
it never pins a haystack the program has dropped. Measured on the benchmarks (below), the field also
gave a lower peak RSS than the prototype's four-entry cache.

**Measurements** (`plans/jvm-phase6-02-string-search.md`, "As built", has the tables):
Under the phase-6 protocol (3 processes, steady 20/15, load below 2), against the phase-6
baseline (`benchmarks-native-vs-jvm/phase6-baseline/`):

| row | JVM/native before | after |
|---|---:|---:|
| string-search-contains-flat / -utf8 / -rope | 2.43 / 4.08 / 2.16 | 0.63 / 1.00 / 0.52 |
| string-search-indexes-flat / -utf8 / -rope | 1.84 / 2.64 / 2.54 | 0.57 / 0.93 / 0.95 |
| string-search-split-flat / -utf8 / -rope | 1.87 / 2.45 / 2.53 | 0.71 / 1.09 / 1.12 |
| string-search-affix-flat / -utf8 / -rope (no search) | 0.99 / 1.75 / 0.37 | 1.01 / 1.78 / 0.37 |
| string-search-rope-tiny-leaves | 4.02 | 1.37 |
| string-search geomean (13 rows) | 1.99 | 0.86 |
| string-html-scan (JVM min ms) | 95 | 84 |

Peak RSS rises on the rows that got faster (contains-flat 96 to 147 MiB, indexes 94-155 to 163-254
MiB, split and rope-tiny-leaves 194-370 to 454-964 MiB). The live heap does not: after a young
collection it is 2-10 MiB on split-utf8 before and after. G1 grows the heap because the program
allocates the same bytes in a third of the time, so collections come more often (the views are not
humongous: with 4 MiB regions a 1 MiB view is an ordinary object). The R1 prototype's four-entry
static cache gave the same times and a higher or equal peak RSS (contains-flat 322 MiB against 150,
contains-rope 152 against 92, indexes-utf8 177 against 168; indexes-flat 219 against 245).

The self-compile makes no view: `EStrs.indexOf` is 0.09% of its JFR samples (phase 5: 0.12%), with
no sample in `EStrView`, and its output is byte-identical.

**Not done** (measured and rejected in R1 §5): the Vector API (needs `--add-modules`, which a jar
manifest cannot carry, and prints an incubator warning), JDK `String.indexOf(String)`, SWAR, a mask
plus `Arrays.mismatch`, a one-pass `indexes`, two-way or Horspool for these needle lengths, and
searching rope leaves in place.

**Tests.** `jvm/test/eco/runtime/StringSearchTest.java` checks `contains`, `indexes`, `split` and
`indexOf` against a naive search on random haystacks in every form (byte, char, offset, shared slice,
rope), below and above `VIEW_MIN` and at `VIEW_MAX` and one unit over, with needles of 1 to 40 units,
the rank's edge cases, dense first and last units with matches at every alignment to the filters'
blocks, the view's states and two threads searching one haystack.
