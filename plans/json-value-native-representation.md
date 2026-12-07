---
status: partial
updated: 2026-12-07
remaining: "Steps 0-6 implemented and tested (targeted suites, elm-tests, eco-system E2E; final bench 20261207-180629-json-final); owed: the full gate (corpus, self-compile, bootstrap) and the ECO_HEAP_VALIDATE run, both on the user's go. Step 7 (7.1, 7.2, 7.3) implemented and tested, measured as suite json-step7; the full gate is owed for it too (7.2 changes what the compiler optimises). Port encoders as views deferred to a later ports plan."
---

# Native JSON: one Value representation, our own parser and writer, and Json.Auto

This is the plan for JSON in native eco; it absorbed plans/json-auto-codecs.md. Steps 0-4 stand alone; Json.Auto
(steps 5-6) is built on plans/dynamic.md. It was reviewed adversarially against the code twice on 2026-12-07, the
second time together with the Dynamic plan; the errors found are corrected here and listed in the review log at the
end. The steps are written so an engineer can follow them in order. Each step names its files, the functions it
replaces, its tests and its exit check.

Read before starting: design_docs/invariants.csv (HEAP_010 constants, HEAP_026 large strings, HEAP_030 old-gen
compaction, HEAP_046 decoded kinds, HEAP_086 tagged words, FORBID_HEAP_005 word comparison, MONO_032 kernel
visibility, CGEN_036 type ids, CGEN_072 gc-leaf calls, VDOM_004 non-allocating readers), and
`elm-kernel-cpp/src/json/JsonExports.cpp` lines 88-140 (the ctor ids).

## What it achieves

- Parsing, encoding and decoding in native builds reach or pass eco JS on the seven JSON workloads that lose today.
- One `Json.Value` representation, used by Json.Encode, by the parser and by every reader, so a Value built with
  Json.Encode is decoded with no conversion.
- No third-party JSON code in the repository: nlohmann is deleted.
- `==` on Values is JSON equality (today natively it compares heap forms, so equal JSON from the two origins is
  unequal); see Equality.
- `Json.Auto` (eco/system, native only, built on `Dynamic`): `encode : a -> Value` and `decoder : Decoder a`
  derived from the type, with an O(1) in-memory round trip.

## Why: the investigation of 2026-12-06

Seven of the nine workloads where native loses to eco JS are JSON (suite on `r2-combined`): dc-json-list-map5
0.25x, json-decoders 0.35x, json 0.37x, json-shapes 0.55x, json-encode 0.68x, json-dict 0.71x, dc-json-array-dict
0.71x.

Phase workloads (each adds one phase; one process per workload, 5 runs, milliseconds; source kept in
`local-dev/json-phase/JsonPhases.elm` with its runner `run.mjs`):

| Phase | eco JS | native | native / JS |
|---|---:|---:|---:|
| json's coordinates, n = 90,000 (10.3 MB of text) | | | |
| build the Values with Json.Encode | 109 | 60 | 0.55x |
| encode them to text | 22 | 277 | 12.6x |
| parse the text to a Value | 57 | 259 | 4.5x |
| decode the parsed Value (`field`, `list`, `map3`) | 25 | 61 | 2.4x |
| `decodeValue` straight on the Json.Encode-built Value | ~0 | 338 | - |
| dc-json-list-map5's rows (1.31 MB of text), 18 times | | | |
| parse the text to a Value | 91 | 530 | 5.8x |
| decode `list (map5 Row ...)` from the parsed Value | 80 | 205 | 2.6x |
| decode `list (field "id" int)` from the parsed Value | 9 | 28 | 3.1x |

Parsing runs at 40-44 MB/s (V8: 180-260), encoding at 37 MB/s (V8: 470). perf: nlohmann 13-31 %, malloc/free
21-30 %, collector 6-27 %, String to and from `std::string` 2-10 %, rooting 1.5-7 %.

Causes: a whole nlohmann DOM at every text crossing; two Value families (`ENC_*` from Json.Encode, `CTOR_JSON_*`
from parsing; `Json_run` converts the first to the second through nlohmann, JsonExports.cpp:2416); an object is a
List of (key, value) Tuple2s with a fresh key String per member; `DEC_FIELD` transcodes every key it compares
(JsonExports.cpp:1441-1473); interpreter rooting and `std::vector` temporaries; builders that allocate a new
`ENC_ARRAY`/`ENC_OBJECT` per element.

## Decisions

Taken with the user:

1. Our own parser and writer, in C++. Not Elm (elm/parser JSON runs under 10 MB/s natively, and Elm code can't
   build or read the heap forms); not a third-party library (yyjson/RapidJSON build their own tree; simdjson needs
   padded valid UTF-8, and our Strings can be UTF-16 or ropes and may hold lone surrogates).
2. nlohmann goes entirely: the Json kernel, `eco_json_check_payload`, `HeapConfigJson.cpp`.
3. Json.Auto lives in eco/system and is native only. Under JS: `decoder` always fails, `encode` returns a sentinel
   Value, `isSupported` is `False`.
4. **Equality (2026-12-07):** `Value` follows JSON's equality, `Dynamic` follows eco's (the type-directed
   structural `==` every Elm value has). For Value that means JSON Schema's instance equality, the only standard
   definition (RFC 8259 defines none): the same kind, numbers equal when mathematically equal (an Int and a Float
   compared exactly), arrays in order, objects by member names in any order; reflexive, symmetric and transitive,
   since NaN is never a Value. Not elm/core's JS
   result, which is a by-product of a generic object walk written for typed Elm values and is one-sided and
   inconsistent on untyped data (`[] == 5` and `["\u{D83D}"] == "😀"` are True, confirmed in the Elm 0.19.1 repl).
   See Equality.

Changed by the first review (the user should confirm these three):

5. **The Json.Auto fallback decoder is C++, not Elm synthesized in the monomorphizer.** Synthesizing TOpt during
   monomorphization has no precedent (port decoders are built before mono, from concrete port types) and would
   have to mint MVar and Arrow ids, feed LSS facts, and be done identically in both mono engines. In C++ the
   fallback is a decoder node that builds a T over the type table, with the Dynamic plan's builder.
   Construction stays simple because `Dynamic.Type.witness` (inside `Json.Auto.decoder`) is deliberately unlisted
   in `Visibility.kernelUse`, so MONO_032 pins every type it reaches to its plain heap form: no wrapper erasure,
   no nullable Maybe, no tagged unions.
6. **No JS-backend warning.** The compiler has no warning channel, and the warning would fire on the very idiom
   `isSupported` exists for (`if isSupported then decoder else handwritten`). The JS stubs, `isSupported` and the
   documentation carry the native-only fact.
7. **Parse error text stays eco's own** ("This is not valid JSON! " + our message with a position), not V8's: the
   conformance test already normalises the text (`test/elm-conformance/src/JsonDecodeErrorTest.elm:18`) and V8's
   text varies across node versions.

## The representation (target of step 3)

| JSON | Heap form | Notes |
|---|---|---|
| null | the null-cons word of `CTOR_JSON_NULL` (100) | as today; compares by identity |
| true, false | the True and False constants | |
| number, integral, in i64 and not −0 | `CTOR_JSON_INT` Custom, one unboxed Int slot | kept wrapped: a bare boxed Int would be read as an unboxed kind by `decodedSlot` (JsonExports.cpp:1027, HEAP_046) |
| other number, including −0 and ±Infinity | `CTOR_JSON_FLOAT` Custom, one unboxed Float slot | kept wrapped, same reason; −0 keeps its sign for `Decode.float`; ±Infinity is what parsing an overflowing number gives, as in `JSON.parse`, and the writer prints it as `null`. Which form a number takes doesn't matter to `==`: the parser and `Encode.int` give INT for integers, `Encode.float 3.0` gives FLOAT |
| NaN | not a Value: every Float-to-Value path makes it null (one helper, `jsonFloat(double)`, used by `wrap_Float`, the generic `wrap`'s `Tag_Float` branch at JsonExports.cpp:2539-2549, `fromDynamic` and the JSON view cursor) | JSON has no NaN and the parser can't produce one; so no Value holds NaN and `==` needs no NaN case. ±Infinity is the one non-JSON number a Value can hold |
| string | the Elm String itself, any form | the Empty constant means `""`: null, Unit, Nil and Nothing never appear as Values, so Empty is unambiguous (HEAP_010). Today `JsonRead::view` reads every non-Bool constant, Empty included, as null (JsonRead.cpp:92-98) |
| array | `CTOR_JSON_ARRAY` over an `ElmArray`, chunked above the large-object threshold as `CTOR_JSON_ARRAY_CHUNKED` is today | |
| object | `CTOR_JSON_OBJECT` Custom with two fields: a key array and a value array, each a JSON array form (chunked when large) | members in JS order (array-index keys ascending, then insertion order), duplicates resolved (first position, last value); a single Custom would hit the 2,040-field cap (Heap.hpp:299) |
| a typed value whose JSON is an array or object (Json.Auto, step 5) | a "JSON view": `CTOR_JSON_VIEW` Custom, type id unboxed, value boxed (the layout of a Dynamic, a different ctor) | a Dynamic and a JSON view of it must be told apart without types, because `==` at type `Dynamic` compares types and at type `Value` compares JSON. Invariant: a JSON view exists only when the JSON its value maps to is an array or object; a typed value that maps to null, a boolean, a number or a string is always made as that plain form (step 5.6), because native `==` decides constants and Strings before it reaches any Custom code. ("View" alone in this plan means a JSON view, not a HEAP_091 Hashed view.) |

Ctor ids. Every JSON Custom gets a reserved id at the top of the u16 range, so `==`, hashing and `wrap` recognise
a Value without its type, below the Dynamic plan's `CTOR_DYNAMIC` (0xFFFA) and `CTOR_SEQDICT` (0xFFFB). Today's
100-107 collide with a user type of more than 100 constructors. Fixed assignment:

| Id | From step 0 | From step 3 |
|---|---|---|
| 0xFFF0 | `CTOR_JSON_INT` | same |
| 0xFFF1 | `CTOR_JSON_FLOAT` | same |
| 0xFFF2 | `CTOR_JSON_ARRAY` | same |
| 0xFFF3 | `CTOR_JSON_ARRAY_CHUNKED` | same |
| 0xFFF4 | `CTOR_JSON_OBJECT` | same |
| 0xFFF5 | reserved for `CTOR_JSON_VIEW` (used from step 5) | same |
| 0xFFF6 | `CTOR_JSON_BOOL` (today's form) | `ENC_ARRAY_CELL` |
| 0xFFF7 | `CTOR_JSON_STRING` (today's form) | `ENC_OBJECT_CELL` |
| 0xFFF8 | unused | `ENC_ARRAY_END` |
| 0xFFF9 | unused | `ENC_OBJECT_END` |

Only null stays a null-cons word, `CTOR_JSON_NULL` 100 (at most `NULL_CONS_MAX`, Heap.hpp:400); a user nullary
constructor with index 100 passed through `wrap` (the Debugger does this) reads as JSON null, as it does today:
accepted and documented. Nothing limits the number of constructors with fields today (`canonicalizeCtor`,
LocalEnvironment.elm:671-680, caps fields and nullary indices; `CustomMakeOp::verify`, EcoOps.cpp:1390, checks
only `<= 0xFFFF`), so a type with 65,520 constructors would alias the reserved ids, as it would 0xFFFB-0xFFFF now:
step 0.1 adds a `maxCtorIndex = 0xFFEF` check.

### Equality (step 3)

Native `==` on a `Value` is `ValueEq` → `eco.value.eq` → `Elm_Kernel_Utils_equal` (the compiler specialises `==` only
for Int, Float, Char, Bool and String, Intrinsics.elm:521-599). It reaches `eqHelp`'s Custom case
(elm-kernel-cpp/src/core/Utils.cpp:694-714) only after faster checks: the compiled inline test, which gives false
for a constant against any heap word other than Empty (EcoBackend.cpp:2726-2747); `equalRespectingConstants`
(UtilsExports.cpp:107-117); `resolveAndCompare` (Utils.cpp:116-131), which also compares every boxed slot of an
ordinary Elm record, tuple, list or Custom; and `eqHelp`'s own constant test (:582) and heap-tag test (:598-604).
Those checks stay as they are (changing them would tax every `==`). They are already right for null, booleans and
strings against anything; they are right for every JSON Value because a Value whose JSON is null, a boolean or a
string is always that plain form (the JSON view invariant above). What is new is the `jsonEq` branch, for two
Customs with JSON ids: numbers (Int against Float, −0), arrays, objects and JSON views.

Rules (decision 4; JSON Schema Core's instance equality, with eco's handling of what JSON can't express):

- Two Values are equal only if they are the same kind: null, boolean, number, string, array, object.
- Numbers are equal when mathematically equal: `Encode.int 1 == Encode.float 1.0`, `0 == -0`. An Int and a Float
  compare exactly (the Float integral, within i64, and equal to the Int), never by converting the Int to a double,
  so `2^53` and `2^53 + 1` differ. ±Infinity equals itself. There is no NaN (it is null), so equality depends only
  on content, never on sharing.
- Strings by content (UTF-16 units, as Elm Strings compare); null and booleans by identity.
- Arrays: the same length and equal elements in order.
- Objects: the same set of member names and equal values per name, in any member order (duplicates are resolved
  when the object is built, so each name appears once).
- A JSON view compares as the JSON its value maps to (from step 6; before that, see step 5.6).
- "Within i64" means `-2^63 <= f < 2^63` (2^63 itself must not be converted: undefined behaviour).
- Hash, consistent with these rules (`a == b` implies `h(a) == h(b)`, design_docs/theory/runtime/value-hash.md):
  numbers under one marker, an Int by its value and a Float that is integral and within i64 as that Int (so −0 as
  0), any other Float by its bits; strings by content (UTF-16 units, as `stringHash`); null and booleans by
  identity; arrays an ordered combination; objects an order-independent combination of (name, value) hashes.
  ValueHash walks with a shared item budget and depth cap (`kMaxItems` 256, `kMaxDepth` 16, ValueHash.cpp:59-60),
  so the JSON branch, in `boxed()`'s `Tag_Custom` case, counts depth and items per JSON level (not per heap
  object: a parsed object is three heap levels, a JSON view's record one), hashes each object member with its own
  sub-hasher and a fixed budget, sums the members' results, and charges the parent a count independent of member
  order. Otherwise which members fit the budget would depend on their order, and equal objects would hash
  differently. Hash users (`SeqDict`, `SeqSet`, `Kv`, `Hashed`) settle matches with `==`, so a consistent hash is
  all they need.

This is an equivalence relation, so Values work as keys of `SeqDict`, `SeqSet`, `Kv` and `Interned`, which take
keys of any type.

Where native differs from Elm on JS. When two Values have the same shape (the same kinds, member names and lengths
at every level), elm/core and native agree, except for integers beyond 2^53 (JS has only doubles), NaN (a NaN
Value under JS, null natively: `D.decodeValue D.float (E.float (0/0))` is `Ok NaN` under JS and an `Err`
natively, as a text round trip is on both), and objects with a `"$"` member (below). Otherwise elm/core's
`_Utils_eqHelp` (1.0.5, run under node and the Elm 0.19.1 repl on 2026-12-07) is `x === y`, then `for (key in x)`
comparing `x[key]` with `y[key]`, with no test on `y`'s type; so under JS:

- objects and arrays compare one-sided: `{a:1} == {a:1,b:2}` and `[1] == [1,2]` are True, their reverses False;
- an empty container equals any non-null Value: `[] == 5`, `{} == "x"`, `[] == true`;
- a container indexes a string by UTF-16 unit: `["a","b"] == "ab"`, `{"0":"a"} == "abc"`,
  `["\u{D83D}"] == "😀"`;
- `"length"` and inherited keys match: `{"length":1} == [7]`, `{"length":2} == "ab"`, `{"toString":{}} == {}`;
- `{"0":1} == [1]` and `[1] == {"0":1}` are True;
- a key missing on the right over a non-empty nested container throws a TypeError (`{a:{b:1}} == {}`), over an
  empty one is True (`{a:{}} == {}`);
- an object with a `"$"` key holding a negative number takes the Dict path under `--optimize`; under debug, `"$"`
  values naming the Set and Dict constructors do.

Native follows none of these. They are documented divergences, tested in `test/eco-divergence/` with native's
answers. (Following them would also have needed every `==` fast path changed, and an asymmetric, non-transitive
`==` admits no hash but a constant one.)

### Json.Encode builders (step 3)

- `emptyArray ()` returns a one-field Custom `ENC_ARRAY_END { unit }`, `emptyObject ()` a one-field Custom
  `ENC_OBJECT_END { unit }`: reserved ids, so `wrap` can't mistake a user constant for a builder (elm/browser's
  Debugger passes arbitrary values through `wrap`, `Debugger/History.elm:130`); one field because HEAP_044 forbids
  zero-field heap Customs (`alloc::custom` turns an empty field list into a null-cons word, whose 10 bits can't
  hold 0xFFF8).
- `addEntry func entry b` (JsonExports.cpp:2643; elm/json calls `addEntry func` from `List.foldl`,
  `Json/Encode.elm:162`) applies `func` to `entry` (a GC point; root `b` across it), then allocates
  `ENC_ARRAY_CELL { result, b }`. `addField k v b` allocates `ENC_OBJECT_CELL { k, v, b }`.
- `wrap x`: a String or Bool returns as is; `_Int` builds `CTOR_JSON_INT`; `_Float` and the generic `wrap`'s
  boxed-Float branch build through `jsonFloat` (NaN → null); `_Char` builds a one-character String (today it builds
  an Int code point, JsonExports.cpp:2599-2610; JS gives the string); a builder (any
  of the four forms above) is finished in one pass into an array or object (reversing, deduplicating, JS
  ordering); any other value passes through unchanged, as today (JsonExports.cpp:2489-2570). elm/json applies
  `wrap` to the result of every builder (`list`, `array`, `set`, `object`, `dict`; `Encode.elm:161-225`), so
  builder forms never escape it.

## Components

### Lexer core (`elm-kernel-cpp/src/json/JsonLex.hpp`, header only)

- Templated on the input unit (`uint8_t` for ASCII-only Strings and host UTF-8, `uint16_t` for UTF-16 Strings)
  and on a sink. Three input modes: ASCII bytes (a `Utf8Leaf` or `Utf8View`, whose bytes are all below 0x80,
  Heap.hpp:1102-1121), UTF-16 units, and host UTF-8 (`const char*`, real multibyte, invalid sequences rejected).
- Iterative, with an explicit container stack: no C++ recursion, no depth limit beyond memory (JSONTestSuite has
  100,000-deep nesting).
- String scan: 8 units at a time for `"`, `\` and control characters (portable 64-bit word tricks).
- Numbers: integers of up to 18 digits accumulate exactly into i64; 19-digit integers are checked against the i64
  range and stay Ints when they fit; decimals with at most 15 significant digits and a power-of-ten exponent within
  ±22 are exact by one multiply or divide; everything else goes through the repo's `strtod` path
  (StringOps.hpp:1763). Overflow gives ±Infinity and underflow 0 or a subnormal, as `JSON.parse` does. An integer
  outside i64 becomes a Float, as today; `-0` becomes a Float.
- Errors: a message and a position, reported as "This is not valid JSON! " + message.

### Heap sink (in JsonExports.cpp, or a new `json/JsonParse.cpp`)

- Input: a rope is flattened with `eco_string_flat` (RuntimeExports.cpp:4819); a slice is already contiguous
  (`singleSegmentView`, StringOps.hpp:735). If the units live in the nursery (`Allocator::isInNursery`,
  Allocator.hpp:319), copy them to a thread-local buffer first, because allocation can move them. A large
  String's body is pinned (HEAP_026), so read it in place and keep its header rooted; old-gen bodies don't move
  (compaction is test-only, HEAP_030).
- Values go on one `alloc::RootedSlots` stack (RootedSlots.hpp:45; add `truncate(n)`). Each container is allocated
  once, at its closing bracket, at its exact size, from the top of the stack.
- Strings: ASCII without escapes is copied into a UTF-8 leaf (`makeUtf8LeafFromBytes`, StringOps.hpp:207, which
  falls back to UTF-16 when large); anything else is built as UTF-16 (`allocStringBlank`, HeapHelpers.hpp:449),
  keeping lone surrogates. `""` is the Empty constant.
- Keys: a per-parse intern table (rooted; it holds heap Strings) maps key text to an index and one String.
  Duplicate detection compares intern indices, never pointer words (FORBID_HEAP_005).
- Objects: at the closing brace, check for a repeated index or an array-index key (`isArrayIndexKey`,
  JsonExports.cpp:238); only then run the JS dedupe and order. A `__proto__` key is an ordinary own key, as in
  `JSON.parse`.
- Until step 3 the sink builds today's `CTOR_JSON_*` forms (the object a List of Tuple2s); in step 3, the forms
  in the table above.

### Tape sink (`json/JsonTape.hpp`, off-heap)

For `eco_json_check_payload` and `HeapConfigJson.cpp`, which run without the heap: a flat vector of tokens with
text spans, plus lookup of an object member by name and a printer with 4-space indentation (the payload
checker's messages print the failing value, JsonExports.cpp:2179).

### Writer (`json/JsonWrite.cpp`)

- Iterative walk with an explicit stack over the Value forms (both families until step 3), reading Strings in any
  form without allocating (`unitRun`, `singleSegmentView`, `forEachSegmentEx`, StringOps.hpp:766/735/292).
- Until step 3, an `ENC_OBJECT` list is deduplicated and put in JS order as it is written, as `elmToJson` does
  today (JsonExports.cpp:1789-1790). `Encode.object` with a `__proto__` key: JS assignment drops it from the
  output; record and match.
- Output into one thread-local byte buffer. Escaping is new code over ASCII bytes and UTF-16 units, following
  `writeJsString`'s rules (JsonExports.cpp:1882), lone surrogates as `\udxxx`. Floats through
  `formatFloatShortest` (StringOps.hpp:1794), Ints exactly, NaN and ±Infinity as `null`. Indentation follows
  `JSON.stringify`, clamped to 0..10 as today (JsonExports.cpp:2477), with the same abort-on-exception wrapper.
- Result: if all ASCII and `utf8_strings_enabled`, `allocAsciiOut`/`finishAsciiOut` (StringOps.hpp:227-231);
  otherwise UTF-16 through `allocStringBlank`.
- A second entry writes to a `std::string` for ports and flags (PortRuntime.cpp:189-191, 688-692;
  PlatformRuntime.cpp:743), which today convert through an Elm String.

### Encode-to-decode converter (step 1 only)

`Json_run` on a Value built by Json.Encode (JsonExports.cpp:2416-2425) goes through nlohmann today. Step 1
replaces it with a direct heap walk from `ENC_*` to `CTOR_JSON_*` (with the same dedupe and ordering). Step 3
deletes it, because there is then one family.

## Order

Each step builds on the previous one; measure once against the recorded baseline; targeted tests and GC-pressure
tests every step; the full gate at the end on the user's go.

Licence audit: a change to a file pinned in `compiler/src/Compiler/Monomorphize/Solver/kernel-license-files.csv`
(JsonExports.cpp is; JsonRead is not) needs its new sha256 there and a note row in `kernel-license-audit.csv`, or
`kernel-license-check` fails. New files need pins only where a licensed kernel's body moves into them.

### Step 0. Tests and workloads

1. Move the ctor ids (JsonExports.cpp:88-140, copied by hand in JsonRead.hpp:42-49) into one header,
   `json/JsonCtors.hpp`, used by both, and give the `CTOR_JSON_*` Customs their reserved ids from the "Ctor ids"
   table (0xFFF0-0xFFF7 now; the step 3 forms take their rows then). No ctor-indexed table exists: the only range test is
   `ctor <= ENC_OBJECT` (JsonExports.cpp:2421), and `JsonRead` and the VirtualDom test use the ids by name.
   Update together: the reserved-range comments in `Heap.hpp:455-460` and `Utils.cpp:43-45`; a distinctness
   `static_assert` next to `HeapHelpers.hpp:2049-2053`; HEAP_046's text ("CTOR_JSON_* 100-106", "ENC_* 0-6");
   `design_docs/theory/kernels/elm-kernel.md:39` ("a new JSON case takes the next free number"). Not `CtorTag.elm`
   or `check-ctor-tags.sh`: they hold only tags the compiler emits. The distinctness `static_assert` and the
   comments cover the whole reserved range 0xFFF0-0xFFFF, including the Dynamic plan's 0xFFFA. The
   `maxCtorIndex = 0xFFEF` check is done (plans/dynamic.md step 0.1, `HeapLimits.maxCtorIndex`), as are the
   reserved-range comment in `Heap.hpp` and the distinctness `static_assert` (in `SeqDictLayout.hpp`, which
   already covers 0xFFF0-0xFFF9); `Utils.cpp`'s comment is licence-pinned, so leave it until that file changes
   for another reason.
2. New kernel unit tests, `test/kernel/JsonKernelTest.cpp`, registered in `test/main.cpp` (as K20 is, :1389-1390,
   `KernelExportsTest.cpp:900`). Property tests use `Testing::rcCheck` (TestSuite.hpp:38).
3. Elm conformance tests, expected output recorded from node
   (`run-js-e2e.js --project elm-conformance --record <Test>`). Extend the existing `JsonObjectOrderTest`,
   `JsonDecodeLoneSurrogateTest`, `JsonEncodeLoneSurrogateTest`, `JsonDecodeIntIntegralFloatTest` and
   `JsonLargeUnsignedTest` rather than duplicating them; add tests for the rest:
   - key order with array-index keys; duplicate keys; a `__proto__` key, parsed and in `Encode.object`;
   - lone surrogates in strings and keys; `-0` through `Decode.float` and `1/x`; NaN and Infinity encoding as
     `null`; integers beyond i64 and 19-digit integers inside it; `Decode.int` on `5.0` and `1e3`;
   - `Decode.value` round trips of parsed and Json.Encode-built Values;
   - `==` on Values, recorded in both debug and `--optimize` builds (`Encode.int` is the identity only in the
     latter): `Encode.int 1 == Encode.float 1.0`, `0` against `-0`, a number against a string of its digits,
     equal objects with members in different orders, nesting, Values inside records and lists, and every pair
     across the two origins (natively false today for equal JSON: pin with `XFAIL-NATIVE`);
   - in `test/eco-divergence/src/`, with native's answers: the JS one-sided cases listed under Equality,
     `E.float (0/0) == E.null` and `D.decodeValue D.float (E.float (0/0))`, and `Encode.int (2^53 + 1)` against
     `Encode.float (2^53)`;
   - `""` as a string Value, an object property and a virtual-dom property.

   `Debug.toString` on a Value prints `<internals>` under JS and natively; keep a test that it stays so.
4. A JSONTestSuite corpus (MIT; add a licence audit entry) and a node script that records, for each file,
   accept/reject and `JSON.stringify(JSON.parse(text))`. Kernel tests replay it.
5. Add the phase workloads `jp-*` and `jr-*` (from `local-dev/json-phase/JsonPhases.elm`) to
   `examples/benchmarks/src/Bench.elm`. Record the baseline: the seven JSON workloads, the phase workloads, the
   suite, the self-build.

Exit: all new tests pass natively and under JS, except the pinned `XFAIL-NATIVE` ones.

### Step 1. Parser and writer on today's forms

1. `JsonLex.hpp`, the heap sink (ASCII and UTF-16 modes) and the writer, over today's forms.
2. `Elm_Kernel_Json_runOnString` (:2435) uses the heap sink; `Elm_Kernel_Json_encode` (:2472) uses the writer.
3. `Elm_Kernel_Json_run` (:2402) uses the direct encode-to-decode converter.
4. Delete `elmStringToStd` uses in these paths, `jsonToHeap` (:879), `heapJsonToNlohmann` (:950), `elmToJson`
   (:1730), `writeJsString` (:1882) and `writeJsJson` (:1943) once nothing calls them. `hideLoneSurrogates`
   (:374), `OrderedDomBuilder` (:423), `parseJson` (:505) and `dedupeObject`/`putInJsKeyOrder` (:264/:303) stay
   until step 2: `eco_json_check_payload` (:2737) still uses them.
5. Tests: JSONTestSuite replay; rcCheck round trips (generate a value, write, parse, compare; write against the
   node-recorded output); GC pressure with `NurserySpace::requestMinor` (NurserySpace.hpp:205) mid-parse, including
   nursery and large inputs; the existing suites `test/elm-json`, `test/eco-elm-json`, `test/stress-elm`
   (`JsonRoundtrip*`, `JsonLargeArray`), `test/elm-conformance/src/Json*`.

Exit: nlohmann is out of parsing, encoding and `Json_run`. Measure: parsing 200+ MB/s, writing 300+ MB/s.

### Step 2. nlohmann out entirely

1. The tape sink, with the host UTF-8 mode.
2. `PayloadChecker` (:2043) and `eco_json_check_payload` (:2732) on the tape; its callers are
   `runtime/src/embed/eco_embed.cpp:269` and `runtime/src/platform/PortRuntime.cpp:767` (declared at :48).
3. `applyHeapConfigJsonFile` (HeapConfigJson.cpp:170) on the tape, keeping the unknown-key check (:294) and the
   integer-versus-number distinction (:43, :141).
4. Ports and flags use the parser's host UTF-8 entry and the writer's `std::string` entry.
5. Delete the step 1 leftovers (`hideLoneSurrogates`, `OrderedDomBuilder`, `parseJson`,
   `dedupeObject`/`putInJsKeyOrder`), `elm-kernel-cpp/vendor/nlohmann` and the include at HeapConfigJson.cpp:24.
   `test/gc-heap-tsan/CMakeLists.txt` (29, 39, 56, 79) adds the whole `elm-kernel-cpp/vendor` directory, not
   nlohmann by name: keep those lines if the TSan build needs SRELL. Keep `VENDOR_INCLUDE_DIR`
   (elm-kernel-cpp/CMakeLists.txt:10, still used by SRELL). Update `elm-kernel-cpp/LIBRARY_DEPENDENCIES.md`,
   `design_docs/theory/kernels/elm-kernel.md` and, if one names nlohmann, the third-party licence list.
6. Tests: K20's payload tests (KernelExportsTest.cpp:837-895) unchanged; heap-config tests; invalid UTF-8 from a
   host.

Exit: no source, build file or include names nlohmann. History and notes may (`design_docs/` investigations,
`eco-lib-bugs-triage.md`, `test/eco-divergence/src/DecodeIntRangeTest.elm:6`, `kernel-license-audit.csv`).

### Step 3. One representation

1. The forms in the table above: the heap sink builds them; the writer, `JsonRead` (`view`, which must classify
   Empty as `""`, not null, JsonRead.cpp:92-98; `arrayElements`; `jsToString`), `HtmlWriter` and the decoder
   interpreter read them.
2. The builders and `wrap` as described, with `jsonFloat` for every Float; delete the `ENC_*` value forms and the
   step 1 converter.
3. `==` and hashing as in Equality:
   - `eqHelp` gets a `jsonEq` branch next to the Dict and SeqDict cases (Utils.cpp:694-703), before the ctor test
     (`if (ac->ctor != bc->ctor) return false;`, :705, which would separate INT from FLOAT), taken when both ctors
     are in 0xFFF0-0xFFF9.
   - `jsonEq` keeps its own explicit stack of pairs to compare, in off-heap C++ memory as `EqDeferred` is. It never
     pushes onto `EqDeferred` (whose raw address pairs are replayed through `eqHelp`, Utils.cpp:143-147, 517-520)
     and never hands a child to `eqUnboxableSlot`/`resolveAndCompare`. A word inside a Value that isn't a JSON form
     (a user value passed through `wrap`) is compared by `eqHelp`.
   - It allocates nothing on the GC heap (`Elm_Kernel_Utils_equal` may be a gc-leaf call, EcoBackend.cpp:2690-2692,
     CGEN_072). Matching object keys: sort the key positions of both objects in a malloc'd buffer (objects can be
     large and chunked) so large objects aren't O(n·m).
   - ValueHash (`runtime/src/allocator/ValueHash.cpp`) gets the matching branch, with the per-JSON-level budget
     described under Equality.
   - Remove the step 0 `XFAIL-NATIVE` pins this fixes.
4. Compiler facts: the `Json.wrap` row (`IR/Kernel/Facts.elm:731-745`, today `GcFixed 1`) becomes unbounded
   (finishing a builder allocates in proportion to its size), `cppAlloc` True if finishing uses std containers to
   dedupe, and its evidence text is rewritten; the `noJavaScriptOrHtmlJson` row (:1190) loses its `ENC_STRING`
   note.
5. invariants.csv: a HEAP row describing the Value forms and ids above.
6. Tests: GC pressure inside `wrap` finishing a large builder and inside `addEntry`'s callback; `Encode.object` with
   duplicate and array-index keys; `Encode.string ""` as a Value, a field and a virtual-dom property; a user
   nullary constructor and a user Custom passed through `wrap` unchanged; NaN through `Encode.float`, through
   `Encode.list Encode.float` and through the generic `wrap` (a type variable) all giving null; hash equality of
   equal objects with many members (over the item budget) in different orders.

Exit: `decodeValue` on a Json.Encode Value does no conversion. Measure.

### Step 4. A leaner decoder interpreter

1. `DEC_FIELD` (:1441-1473) compares heap Strings with `StringOps::equal`; no `std::string`. A decoder's field name
   is converted once per decoder node, not per lookup. (Pointer equality only helps if the parse's intern table is
   seeded with decoder field names; that is step 7's shape work, not this step.)
2. Rooting: one `RootedSlots` for the interpreter's live values instead of a `StackRootGuard` per step.
3. `mapN` arguments in a fixed stack buffer; no `std::vector` temporaries.
4. Tests: the existing suites, `test/eco-mlir/src/JsonDecodeScalarResult.elm` (the HEAP_046 pin), GC pressure.

Exit: measure.

### Step 5. Json.Auto on Dynamic

Requires plans/dynamic.md steps 0-6: the `Dynamic` form and its runtime C++ API (`Elm::dyn`, `Elm::tg`), the
`DynamicTypes` pass and the `_typed` kernels, the type table's metadata (names, builtin kinds, the opaque and
function-bearing lists), the walker and the builder. The Dynamic plan's step 5.3 also tests that a polymorphic
arity-0 CAF over `witness` (this step's `decoder`) is specialized per type.

1. Module `system-kernel-cpp/src/Json/Auto.elm`, exposed in `system-kernel-cpp/elm.json`, written in Elm over
   Dynamic, with a small kernel called as `Eco.Kernel.JsonAuto` (eco/system's own kernels use the `Eco.Kernel`
   prefix, as `Hash.elm` does; an `Elm.Kernel.<Home>` reference is taken as an elm/core kernel):
   ```elm
   module Json.Auto exposing (encode, decoder, isSupported)

   import Dynamic
   import Dynamic.Internal as Internal
   import Dynamic.Type exposing (Witness)
   import Eco.Kernel.JsonAuto
   import Json.Decode exposing (Decoder)
   import Json.Encode exposing (Value)

   encode : a -> Value
   encode v = Eco.Kernel.JsonAuto.fromDynamic (Dynamic.from v)

   decoder : Decoder a
   decoder = decoderFor Dynamic.Type.witness

   decoderFor : Witness a -> Decoder a
   decoderFor w = autoDecoder (Internal.witnessId w)

   autoDecoder : Int -> Decoder a       -- annotated, eta-expanded wrappers, as in Dynamic.Internal
   autoDecoder id = Eco.Kernel.JsonAuto.decoder id

   isSupported : Bool
   isSupported = Dynamic.isSupported
   ```
   Monomorphization specializes `encode` and `decoder` per use type (specs are keyed by the full type,
   `IR/Mono.elm:869-945`), so the `Dynamic.from` and `witness` inside them get concrete types; Json.Auto needs no
   compiler work of its own beyond 5.4.
2. Doc comments say "native only" and describe the JS behaviour (docs come from the Elm comments,
   `system-kernel-cpp/scripts/make-docs-package.js`).
3. JS kernel `src/Eco/Kernel/JsonAuto.js`, importing `Elm.Kernel.Json exposing (fail, wrap)` as `Dom.js` imports
   elm/json's kernel: `decoder` is `function(type) { return __Json_fail("Json.Auto is supported only in native
   builds"); }`; `fromDynamic` is `function(d) { return __Json_wrap({ $eco: "Json.Auto.encode is supported only in
   native builds" }); }`. `decoder` is a top-level CAF, so a JS build evaluates `witness` and `typeOf` at load: the
   Dynamic plan's stubs cover them.
4. Unencodable parts (decision O4): a type on the Dynamic plan's opaque list (`Cmd`, `Task`, `Decoder`, `Html`, ...),
   or a `Dynamic`, `Witness` or `Type`, has no JSON. Such a program compiles, and at run time `encode` writes a
   sentinel error object in place of each unencodable part, `{"$eco": "Json.Auto cannot encode <type name>"}`
   (the key the JS stub's sentinel uses; the type name from the Dynamic plan's type table; functions too, since
   `Dynamic.from` accepts every type), and encodes the rest
   normally: `encode { a = 1, c = Cmd.none }` is `{"a":1,"c":{"$eco":"Json.Auto cannot encode Cmd msg"}}`. The
   per-type plan marks which parts are unencodable, so this costs nothing at encodable types. `decoder` at a type
   with an unencodable part always fails, with "Json.Auto cannot decode <type name>: it contains <part>". A
   sentinel is an ordinary JSON object: it is written, compared and hashed as one (two sentinels with the same
   text are equal). The exception is `decoder` at a type containing a function or a function-bearing opaque type
   (`Cmd`, `Task`, `Decoder`, ...): that is a compile error from the Dynamic plan's `witness` check, because a
   decoded value must not hand the program closures the lambda-set solver never saw. A `Json.Value` field is
   allowed and written as is.
5. Representation: `witness` pins every decoded type, nested types included, to its plain heap form (Dynamic plan,
   Visibility), program-wide; so a type that is both encoded and decoded is plain everywhere, its `from` values and
   the decoder's results share one representation and one id, and the step 6 fallback builds only plain forms.
   Types only encoded keep their optimised representations (`from` is `Transparent`). (Superseded by step 7.2:
   decoded types keep their optimised forms too.)
6. Native kernel `elm-kernel-cpp/src/json/JsonAutoExports.cpp`, exporting `Eco_Kernel_JsonAuto_*`. It lives in
   elm-kernel-cpp, not as an `eco_system_module`, because it needs the Json kernel's forms, `jsonFloat`, the
   decoder interpreter and `JsonMapping.hpp`, and eco/system libraries can't link elm-kernel-cpp
   (`system-kernel-cpp/CMakeLists.txt:27-30`); the Dynamic API it uses is in the runtime library, which
   elm-kernel-cpp already uses. Check that `check-kernel-homes.sh` and `check-kernel-c-symbols.sh` accept an
   `Eco_Kernel_` symbol defined in elm-kernel-cpp (the JS side stays `system-kernel-cpp/src/Eco/Kernel/JsonAuto.js`),
   and adjust them if not, keeping their intent:
   - `fromDynamic` decides by the value's JSON, not only its type, and returns a JSON view only for an array or
     object (the invariant in the representation table):
     - a `Json.Value` payload is returned as itself;
     - a value whose JSON is null, a boolean, a number or a string is returned as that plain form: String, Bool,
       Int, Float through `jsonFloat` (so NaN gives null), Char as a one-character String, unit and `Nothing` as
       null; Maybe layers are unwrapped by the mapping's Maybe rule (O2), so `Just 5` is the Int 5 and, where O2
       brackets, `Just Nothing` is an array. Custom types are always objects (O1), so they are never scalars;
     - a value of an unencodable type (5.4) is the sentinel object, built as a plain `CTOR_JSON_OBJECT`;
     - anything else is re-tagged as a `CTOR_JSON_VIEW` (a new 32 B object with the same id and value pointer).
     All O(1). Before step 6 the Maybe rule is the only part of the mapping `fromDynamic` needs; step 6's tests
     check that no JSON view maps to a scalar.
   - `decoder`: a decoder node `DEC_AUTO { type id }`. At a type with an unencodable part it fails (5.4). At String,
     Bool, Int, Float, Char or unit it decodes as the
     matching primitive decoder would; at `Json.Value` it is `Decode.value`; at any other type the interpreter
     returns `Ok value` for a JSON view with that id, unboxing primitives in the result as every decoder does
     (HEAP_046), and otherwise, until step 6, fails with "not implemented".
   - Until step 6, `==` and ValueHash treat a JSON view like a Dynamic: the same id, then the values by eco's
     generic `==`, hashed the same way (ctor, id, value). That is an equivalence with a consistent hash (an identity
     comparison would break FORBID_HEAP_005 and has no stable hash, since the GC moves objects). The writer and
     `JsonRead` reject a view with an abort naming step 6, and are tested so.
7. Facts rows for the JsonAuto kernels (`IR/Kernel/Facts.elm`, `Monomorphize/Solver/KernelSetFacts.elm`); licence
   rows for the new kernel.
8. Tests: native E2E in `test/eco-system/src/` for in-memory round trips at each type kind (scalars through the
   primitive path, `Json.Value` as `Decode.value`, everything else through JSON views), branching on
   `Json.Auto.isSupported` so one expected output serves both backends (the JS branch prints only the
   `isSupported` line: under JS every `encode` is the same sentinel); `encode (0/0)` is null; unencodable types:
   `encode Cmd.none` and `encode { a = 1, c = Cmd.none }` give the sentinel (whole and in place), `decoder` at
   those types fails with the message, and two sentinels compare equal.

Exit: in-memory round trips are O(1) natively; the JS stubs behave as specified.

### Step 6. Json.Auto: the JSON side of a Dynamic (`elm-kernel-cpp/src/json/JsonTyped.cpp`)

All type-driven reading and building goes through the Dynamic plan's shared walker and builder; this step adds the
JSON mapping and teaches every Value reader the view.

A JSON view is the JSON its mapping gives, and nothing else: it equals a Value exactly when the Value the mapping
describes (the cursor's forms) equals it; for finite data that is the JSON the writer prints, ignoring whitespace
and member order (±Infinity is a number in both, printed as `null`). So the mapping decides equality and hashing as well as
encoding, and views of different Elm types are equal when they map to the same JSON (`encode ( 1, 2 ) ==
encode [ 1, 2 ]`); a caller who wants the type compared compares Dynamics. The writer, `jsonEq`, the hash,
`JsonRead` and the `DEC_AUTO` fallback must therefore implement one mapping, not five interpretations of it.

1. The JSON mapping (decisions O1-O4 below):
   - records: objects keyed by field name, in name order; a `Nothing` field is written as `null`, never omitted;
   - Maybe: `null` or the value, except `[]`/`[x]` when the payload can itself encode as null (a Maybe, unit or a
     `Json.Value`), so `Maybe (Maybe Int)` gives `[]`, `[null]`, `[5]`; a Float payload stays plain, so
     `Just (0/0)` (null) and, through text, `Just (1/0)` (written `null`) decode as `Nothing` (documented);
   - custom types: `{"tag": "<Constructor>"}` without arguments, `{"tag": ..., "contents": <value>}` with one
     argument, `{"tag": ..., "contents": [<values>]}` with several (aeson's default encoding), for every custom
     type including `Result` and `Order`; so a custom-type value is always an object;
   - Dict: an object for `String` keys, otherwise an array of `[key, value]` pairs, in key order;
   - List, Array, tuples and Set: arrays (Set in its sorted order); unit: `null`; Char: a one-character string;
     Bool, Int, Float, String as themselves, a NaN `Float` as `null`;
   - a `Json.Value` field as itself (a nested JSON view included);
   - an unencodable part as the sentinel object (5.4).

   It is one component, `json/JsonMapping.hpp`, driven by the type table:
   - a per-type-id plan, computed once per type and cached off the GC heap: the JSON kind each value of the type
     can map to (per constructor for a custom type), its member names in output order (sorted field names,
     constructor names) as raw UTF-16 units, how each Maybe level and Dict is written, which fields are Floats
     (NaN reads as null);
   - a non-allocating cursor over a JSON view: the JSON kind of the current node, its scalar without allocating
     (an Int or double; a String as either a heap String or raw units for a constructor name or a Char; a Bool;
     null), and its children as (name or index, child cursor) in output order. A child that is a Value (a
     `Json.Value` field) hands over to the ordinary Value forms, and a Value that is itself a JSON view comes back
     through the cursor; `jsonEq` compares raw units against heap Strings unit by unit;
   - `fromDynamic` (5.6) uses the same plan to decide a value's top-level JSON kind;
   - the writer (6.2), `JsonRead` (6.3), the decoder interpreter's one-level reads (6.4), `jsonEq` and the hash
     (6.5) all read views only through this cursor; the fallback (6.6) uses the plan's inverse (which JSON each type
     accepts). No other code knows the mapping.
2. The writer prints a view by walking it through the cursor (iteratively, like the rest of the writer).
3. Non-allocating readers classify a view in place over the type table: `JsonRead` (`view`, `arrayElements`,
   `jsToString`; JsonRead.hpp:1-20 forbids allocation, VDOM_004), which serves `HtmlWriter.cpp:186-207`
   (`Html.Attributes.property`), `VirtualDom_noJavaScriptOrHtmlJson` (VirtualDomExports.cpp:234-237), `Dom.toString`
   and `HttpServer.respondHtml` (the `inspectingKernels` in Visibility.elm); ports through the writer's
   `std::string` entry.
4. The decoder interpreter (which allocates anyway) reads a view one level at a time for `field`, `index`, `list`,
   `keyValuePairs` and the rest: a child whose JSON is an array or object comes back as a JSON view of its own
   type, any other child as its plain form (the same decision as `fromDynamic`, NaN as null), so nested parts of
   an expected Json.Auto type hit the fast path.
5. `==` and ValueHash: `jsonEq` and the hash walk a JSON view through the cursor, allocating nothing on the GC
   heap, with `jsonEq`'s own stack of (cursor, cursor) pairs carrying type ids (step 3.3), so a view equals, and
   hashes like, the Value its mapping describes. Objects compare by member names in any order, so a
   view's output order and a parsed object's JS order (array-index keys first) need not agree.
   `Debug.toString` prints `<internals>` for a view, as for any Value.
6. The fallback in `DEC_AUTO`: build a T from any Value (R form or another type's view) with the Dynamic plan's
   builder, reading the JSON through the mapping. A child view with the expected id returns its value. Errors are
   ordinary `Json.Decode` errors with the field and index path (`wrapField`/`wrapIndex`, JsonExports.cpp:223/230).
   Root the input and partial results throughout.
7. Tests: text round trips per type kind; a view decoded at a different type (a record subset; List decoded as
   Array); parsed text through `decoder`; handwritten decoders and `Decode.value` on views; a view as a virtual-dom
   property, a port argument and an element of `Encode.list`/`Encode.object`; the inner-Maybe cases; recursive
   types; GC pressure. Equality, in `test/eco-system/src/` (native E2E, branching on `Json.Auto.isSupported`),
   with `parse s = D.decodeString D.value s |> Result.withDefault E.null`; each case checked in both orders, and
   for every True case the two hashes are checked equal through a `SeqSet` holding both (a hashed set: a hash
   mismatch would keep two entries):

   | Comparison | Expected |
   |---|---|
   | `encode { a = 1, b = "x" }` against `parse "{\"b\":\"x\",\"a\":1}"` | True (member order ignored) |
   | `encode { x = 1 }` (Int) against `parse "{\"x\":1.0}"` | True (numbers mathematically) |
   | `encode { a = 1, b = Nothing }` against `parse "{\"a\":1}"` | False (`null` is a value, not absence) |
   | `encode { a = 1, b = Nothing }` against `parse "{\"a\":1,\"b\":null}"` | True |
   | `encode 'a'` against `E.string "a"` | True |
   | `encode { f = 0/0 }` against `parse "{\"f\":null}"` | True (a NaN field reads as null) |
   | `encode ( 1, 2 )` against `E.list E.int [ 1, 2 ]` | True (tuple → array) |
   | `encode ( 1, 2 ) == encode [ 1, 2 ]` | True (views of different types, same JSON) |
   | `Dynamic.from ( 1, 2 ) == Dynamic.from [ 1, 2 ]` | False (Dynamics compare types) |
   | `encode (Set.fromList [ 2, 1 ])` against `parse "[1,2]"` | True (Set in sorted order) |
   | `encode { a = 1 }` against `parse "{\"a\":1,\"b\":2}"` | False (different member names) |
   | `encode Red` against `parse "{\"tag\":\"Red\"}"`; against `E.string "Red"` | True; False |
   | `encode (Circle 1.5)` against `parse "{\"tag\":\"Circle\",\"contents\":1.5}"` | True |
   | `encode (Rect 1 2)` against `parse "{\"contents\":[1,2],\"tag\":\"Rect\"}"` | True (member order ignored) |
   | `encode (Just (Just 5))`, `encode (Just Nothing)`, `encode (Nothing : Maybe (Maybe Int))` against `parse "[5]"`, `parse "[null]"`, `parse "[]"` | True each |
   | `encode { a = 1, b = Nothing }` against `parse "{\"a\":1}"` | False (a `Nothing` field is written as `null`) |
   | `encode Nothing` against `E.null`; `encode (Just True)` against `E.bool True` | True (plain forms, not JSON views) |
   | `{ v = encode Nothing }` against `{ v = E.null }` (Elm records holding Values) | True (compared through `resolveAndCompare`, which is why scalars are never JSON views) |
   | `encode (Dict.fromList [ ( "a", 1 ) ])` against `parse "{\"a\":1}"`; `encode (Dict.fromList [ ( 1, "x" ) ])` against `parse "[[1,\"x\"]]"` | True each |
   | `encode { a = 1, c = Cmd.none }` against `parse "{\"a\":1,\"c\":{\"$eco\":\"Json.Auto cannot encode Cmd msg\"}}"` | True (the sentinel is an ordinary object) |
   | a nested record holding a `Json.Value` field (itself a JSON view) against its parsed text | True |
   | `encode { r = 1/0 }` against `parse "{\"r\":1e400}"` | True (±Infinity is a number in both) |

   And a property test, in Elm in the same E2E suite (views need the compiled type table, so not a C++ unit
   test): values of a few record, custom, Maybe, List and Dict types generated with `Random` from fixed seeds,
   without ±Infinity (printed as `null`, so not round-trippable through text);
   for each, `v == parse (Encode.encode 0 v)`, equal hashes (one `SeqSet` entry for both), and `Encode.encode`
   of the view equal to `Encode.encode` of the parsed Value up to member order (a Dict with String keys such as
   `"10"` and `"2"` comes back from the parser in JS order). This checks that the writer, `jsonEq`, the hash and
   the readers implement one mapping. The generator also checks every generated value's `encode` against the
   invariant: a JSON view only when the JSON is an array or object.
8. invariants.csv: a row for `CTOR_JSON_VIEW`, including its invariant (arrays and objects only).

Exit: measure a round trip of a 20,000-row list (flat in the size) and `Encode.encode` of a view against a
handwritten encoder, as an `ecoOnly` workload in Bench.elm.

### Step 7. Faster decoding: shapes, optimised decoded types, views read in place

Decided with the user on 2026-12-07: items 7.1, 7.2 and 7.3 below. The fourth item of the earlier outline,
outgoing port encoders as views, is **deferred to a later ports plan**: ports should stop passing data as JSON text
first (today a JSON port's value becomes a Value through the generated encoder, then text through
`eco_json_encode_utf8`, and the reverse on the way in), and that change owns the question.

Baseline: suite `20261207-180629-json-final` (local-dev/bench-history; scratchpad `jsonm/final`). The decoder
workloads it targets, native ms at native sizes: jr-rows-decode 259, jp-coord-decode 290, json-decoders 91,
dc-json-list-map5 60, json-dict 152, jr-rows-field 25, jp-coord-decode-value 185; ja-decode-text 485 (the Json.Auto
text decoder) against jr-rows-decode's 259 for the same rows.

Two rules bound every item:
- **No mutable kernel stores** (the user's immutability rule): a cache never lives in a heap object (not in a
  decoder node, not in a Value). Caches are C++ memory owned by one call of the interpreter and dropped when it
  returns.
- **FORBID_HEAP_005**: equal words mean the same object, so a cache *hit* on equal words is sound; unequal words
  prove nothing, so a miss always falls back to the full search, never to "absent".

#### 7.1 Shapes: shared key arrays, seeded keys, field caches, a leaner Json.Auto tape decoder

All in `elm-kernel-cpp/src/json/JsonExports.cpp` unless named; line numbers are of 2026-12-07.

1. **Shared key arrays** (`HeapSink`, its `endObject`).
   - Add to `HeapSink`: `RootedSlots shapeKeys_` (keys array forms), `std::vector<std::vector<uint32_t>> shapeIds_`
     (the intern-id sequence of each, C++ memory) and `std::unordered_map<uint64_t, std::vector<uint32_t>>
     shapeByHash_` (hash of an id sequence to indices into both). Declare `shapeKeys_` after `vals` and `keyStrs`,
     so the three `RootedSlots` are constructed and destroyed last-in first-out.
   - In `endObject`, after the member order is final (`idBuf[0, m)`): hash `idBuf[0, m)` (FNV-1a over the ids and
     `m`), look the hash up, and accept a candidate only when its stored id sequence is equal element by element.
     On a hit, build only the values form (`json::buildArrayForm(vals, o.vals, m)`), push it, and make the object
     with a new `json::buildObjectFormWithKeys(HPointer keys, HPointer values)` (JsonMapping.cpp: `custom2(kObject,
     keys, values)`, both rooted by the call). On a miss, build both forms as today, then push the keys form
     (`json::objectKeys` of the result, read before any allocation) on `shapeKeys_` and record its ids. Objects of
     0 members share too (one empty keys form per parse).
   - Bound: at most 4,096 shapes per parse (then stop recording; later objects build their own keys), so a
     document of all-distinct shapes costs no more than today.
   - Nothing reads key arrays by identity except the field cache (3), so sharing changes no result.
2. **Keys seeded with the decoder's field names** (`Elm_Kernel_Json_runOnString` :2289, `eco_json_run_on_utf8`).
   - New `static void collectFieldNames(HPointer decoder, std::vector<uint64_t>& names)`: an explicit-stack walk
     of the decoder tree that allocates nothing. It visits `DEC_FIELD` (name `values[0]`, decoder `values[1]`),
     `DEC_INDEX` (`values[1]`), `DEC_LIST`, `DEC_ARRAY`, `DEC_KEYVALUE` (`values[0]`), `DEC_ONEOF` (the decoders of
     the Elm List in `values[0]`, through `alloc::ListCursor`), `DEC_MAP1`-`DEC_MAP8` (`values[1..n]`) and
     `DEC_ANDTHEN` (its inner decoder `values[1]` only: the callback's decoders are not known). Constants and
     every other ctor (`DEC_NULL`'s fallback is a value, not a decoder; `kDecAuto` has none) stop the walk. A node
     is visited once (a `std::vector<uint64_t>` of visited words, compared within this walk, which allocates
     nothing, so words are stable); at most 4,096 nodes and 1,024 names.
   - New `HeapSink::seed(HPointer name)`: reads the name's units (any form, `StringOps::forEachSegmentEx`, the
     Empty constant as no units), interns them exactly as `internUnits` does, but pushes `name` itself on
     `keyStrs` instead of making a String. A name already interned is skipped. Call it for every collected name
     after the sink is constructed and before the lexer runs; `names` holds words read with no allocation since
     the walk, and `seed` allocates nothing on the Elm heap.
   - A parsed key equal to a field name is then that name's String object, and `json::stringsEqual` returns on its
     `a == b` test. The Value keeps the name String alive, which is harmless (Strings are immutable).
3. **A field cache per interpreter call.**
   - New `struct DecodeCtx { RootedSlots words; struct Entry { uint32_t node, keys, index; }; Entry entries[32];
     uint32_t count = 0, next = 0; };` where `node` and `keys` index `words` (one rooted record for the context).
     `Json_run`, `Json_runOnString`, `eco_json_run_on_utf8` and `decodeAuto`'s callers create one on their stack
     before the first decode and pass it down; `runDecoder`, `firstFailingElement` and `firstFailingField` take
     `DecodeCtx&`. A callback that runs `Json.run` again gets its own context.
   - In the `DEC_FIELD` arm, for a plain object: read the current decoder word and the object's keys word; scan
     the entries for one whose `words[node]` equals the decoder word and whose `words[keys]` equals the keys
     word. A hit gives the member index; a miss (FORBID_HEAP_005: unequal words prove nothing) searches as today
     and then stores (decoder, keys, index) in `entries[next]`, `next = (next + 1) % 32`, writing the two words
     into the entry's existing `words` slots (or pushing them, the first 32 times).
   - The cache is C++ memory owned by the call (no heap object is ever written: the immutability rule) and is
     dropped when the call returns.
4. **The Json.Auto tape decoder** (`AutoDecode`), which 1-3 do not reach (it reads a `JsonTape::Document`):
   - **Member probe**: in the `Record` arm, keep the previously matched member node; for each field (name order)
     try the member after it first (`d_.at(prev).next`, comparing `text == name`), then `Document::member`. Text
     written by `Json.Auto.encode` (fields in name order) matches each field in one compare.
   - **Slots, not names**: add `bool dyn::Builder::selectSlot(uint32_t slot)` (DynamicBuilder.hpp/.cpp: the body
     of `selectField` :122-135 after its name search); the decoder already has the slot from
     `tg::recordSlotInNameOrder`, so `OpKind::Select` carries the slot and calls `selectSlot`.
   - **No string per op**: `Op::text` (a `std::string`) becomes `const std::string* text` pointing into the tape
     (member keys, `Node::text`, stable while the document lives) or into a `std::deque<std::string>` owned by
     the `AutoDecode` for the two literal keys (`"contents"`, `"tag"`).
5. Tests (`test/kernel/JsonKernelTest.cpp`):
   - **J10 shapes**: parse the J9 rows text (3,000 objects): every object's keys word is the same (read with
     `json::objectKeys`); `{"b":1,"0":2}` and `{"0":3,"b":4}` share a keys array (same final order), `{"a":1}` and
     `{"a":1,"a":2}` share, `{"a":1,"b":2}` and `{"b":1,"a":2}` do not; 5,000 objects of distinct key sets parse
     and write back exactly (the 4,096 bound).
   - **J10 seeding**: `runOnString (list (field "name" string))` over the rows gives the same result as
     `decodeValue` of the same decoder on the parsed Value; a decoder with `oneOf`, `andThen`, `at` and `map8`
     nodes and a cyclic-free 10,000-node decoder tree (the bounds) decode correctly.
   - **J10 cache**: rows of two alternating shapes (every lookup misses) and of one shape decode identically to
     `decodeValue` on Encode-built objects (no shared keys); under `pressureHeapConfig` with a `map2` callback that
     runs `allocateGarbageInts` (a collection between hits); 40 distinct field decoders over one shape (more than
     32 entries: evictions).
   - **J9** gains a Json.Auto text decode of the rows written by `encode` (the probe path) and of the same rows
     with members shuffled (the fallback path), both equal to the original list.
   - Existing suites: `test/elm-json`, `test/eco-elm-json`, `test/elm-conformance/src/Json*`,
     `test/eco-system/src/JsonAuto*`, `JsonKernel`.
6. Exit: measure once against the baseline. Expected direction (not measured): jr-rows-decode, jp-coord-decode,
   dc-json-list-map5, json-decoders and jr-rows-field down (fewer key compares); json and jp-coord-parse down a
   little (one keys array per shape); ja-decode-text down towards jr-rows-decode.

#### 7.2 Decoded types keep their optimised representations (the Dynamic plan's v2 of `witness`)

Today `Dynamic.Internal.witnessFor` is deliberately unlisted in `Compiler.IR.Kernel.Visibility` (comment at
Visibility.elm:415), so MONO_032 closes deny-all over its result type `Witness a`, the witnessed `a` included:
every type a `Json.Auto.decoder` or `Dynamic.to` is used at, and every type nested in it, keeps its plain heap form
program-wide. Wrapper erasure (`EraseWrappers`, MONO_031), nullable Maybes (`NullableMaybe`, HEAP_085) and tagged
unions (`TaggedUnions`, HEAP_086) then never apply to those types anywhere in the program. A kernel call is not a
representation meet (`Monomorphize/RepresentationMeets.elm`, header), so the visibility listing is the only pin.

1. **Builder** (`runtime/src/allocator/DynamicBuilder.cpp`; `customKindOk` :45-53 refuses these kinds today).
   It must write exactly what `tg::view` (TypeGraph.cpp, its `Wrapper`, `Nullable` and `Tagged` cases) reads:
   - **Kinds after erasure**: `staticKind(typeId)` (:33) follows a `Wrapper` type to its one constructor's field
     type, repeatedly (a wrapper over a wrapper), so a Wrapper over Int is kind 1, over Float 2, over Char 3, else 0.
     Every record field, tuple slot, list head and constructor field already takes its kind from `staticKind`.
   - **Wrapper** (kind `Wrapper`, not Set): `beginCtor` opens a frame `FrameKind::Wrap` expecting one value;
     its `end()` pops that value and pushes it unchanged, with its kind (no allocation). Set as a Wrapper keeps its
     current path.
   - **Nullable** (`data.nullable`): the constructor named by `string(null_name & 0xFFFFF)` is complete at once
     and pushes `hpFromBits(nullableNullWord(null_name))` (Heap.hpp:444: the Empty constant or a spare word); the
     value constructor (`value_name`) opens a `Wrap` frame whose one value must be boxed (kind 0; the builder fails
     otherwise, since a null word must stay distinguishable from it), pushed unchanged.
   - **Tagged** (`findCtor` by id, `ctorIsBare`): a nullary constructor pushes its plain null-cons word
     (`nullConsWordFor(ctor_id)`), untagged (HEAP_086: "a Nullary one keeps its null-cons word"); a bare
     constructor opens a `Wrap` frame whose value (boxed) is pushed as `word | (ctor_id << 43)`; any other
     constructor builds its Custom as today (`ctor` = its id, fields by `staticKind`) and, when its id is not 0,
     pushes the Custom's word with `ctor_id << 43` set (index 0 stays untagged).
   - **Maybe**: `beginMaybe` dispatches on the type's kind: `Custom` as today (`Nothing` the Empty constant,
     HEAP_010; `Just` a `justKind` Custom); `Nullable` and `Tagged` through the paths above with the constructor
     names `Nothing` and `Just`.
   - `customKindOk` accepts the three kinds; the assertion text in the Dynamic plan's builder table (dynamic.md,
     "Any other Wrapper, Nullable or Tagged kind is an assertion failure") changes with it.
2. **Compiler** (`compiler/src/Compiler/IR/Kernel/Visibility.elm`): add to `kernelUse`
   `List.map (\n -> ( ( "Dynamic", n ), Inspects [ ( "eco/system:Dynamic.Internal", "Witness" ) ] )) [ "witnessFor" ]`,
   and replace the "`witnessFor` is deliberately unlisted" comment (:413-416) and the step 5.5 comment of the
   JsonAuto rows (:418-421) with one saying witnessed types keep their representations and the builder builds
   them. `Witness` stays `kernelOwned` (C++ builds it); its declared closure has only its `Int` field, so `a`
   is not entered. Update the `design_docs/elm_kernel_functions.csv` row `Eco.Kernel.Dynamic.witnessFor`
   (Visibility column `Inspects`, the type). Nothing else changes: `DynamicTypes` passes the id of the
   pre-erasure use type to both `from` and `witnessFor`, so a value encoded with `from` and a decoder's witness
   name the same table entry, which describes the representation the program uses (MONO_031: the table gives
   erased types kind Wrapper); the Dynamic plan's step 0.5 check keeps record layouts in the table equal to the
   erased heap.
3. **Readers**: none change; `tg::view` peels all three forms, and `fromTyped`, the writer, `==`, the hash and the
   Dynamic kernels read through it.
4. **Docs**: plans/dynamic.md (its Visibility step 7 and builder table), this plan's step 5.5 and HEAP_094's last
   sentence ("a type the Json.Auto decoder builds is pinned plain by Dynamic.witnessFor"), which this item makes
   false.
5. Tests:
   - `test/allocator/TypeGraphTest.cpp` (where the builder's tests are): build with the builder every form of the
     fixture's `tQ` (Wrapper over Float, kind 2 in `tRecQ`), `tNullable` (both constructors), `tTagged` (bare `A`,
     nullary `B`), and a new tagged type with a boxed constructor at index 0 and at index 1, each alone and nested in
     a record, a list and a `Just`; for each, `tg::view` gives the constructor and fields back, and `==` holds
     against the same value made with `alloc::` helpers; one run under `pressureHeapConfig`.
   - `test/kernel/JsonKernelTest.cpp` J9: Json.Auto decode (tape path) at those fixture types.
   - `compiler/tests/Compiler/MonoOpt/KernelVisibleTest.elm`: a program using `type UserId = UserId Int` only under
     `Dynamic.Type.witness` (and a `Maybe String` field) no longer has it in the kernel-visibility set.
   - `test/eco-system/src/JsonAutoRoundTripTest.elm`: a record with a `UserId` field, a `Maybe String` field and a
     tagged union (`type Msg = Click | Named String | Moved Int Int`), each type also used outside Json.Auto,
     round-trips in memory and through text (native; JS prints True as the other lines do);
     `DynamicRoundTripTest.elm`'s "optimised forms" line covers `Dynamic.to` at them.
   - The full gate on the user's go (corpus and self-compile: the compiler pins fewer types).
6. Exit: the JSON workloads decode records of primitives, so expect them flat; check that the whole suite is flat.

#### 7.3 Views read in place by the decoder interpreter

Today a decoder that takes a JSON view apart (`DEC_LIST`, `DEC_ARRAY`, `DEC_FIELD`, `DEC_INDEX`, `DEC_KEYVALUE`)
first expands it one level with `json::expandView` (runDecoder's prologue), allocating a Value per child of every
level it reads. This item decodes a view's children where they are.

1. **Mapping API** (`runtime/src/allocator/JsonMapping.hpp/.cpp`):
   - make `materialize(const Node&)` public (it is in the anonymous namespace today): the Value of any node, a
     scalar's plain form, a typed container's view, a synthetic container's one plain level;
   - add `bool strEqualWord(const Str& s, uint64_t word)`: compares a mapping string with a String word unit by
     unit without building `std::u16string`s (today's `strEqual` builds two for mixed forms).
2. **Input of `runDecoder`**: `static uint64_t runDecoder(HPointer decoderHP, const DecodeInput& in, DecodeCtx&)`,
   where `struct DecodeInput { bool typed; uint64_t word; json::Node node; }` (a plain Value word, or a typed node
   of src `Typed`, `CtorContents`, `MaybeBox`, `DictPair` or `Scalar`). At entry `runDecoder` roots the input's
   boxed words in its own `StackRootGuard`s: `word`, and for a typed node `node.word` (a scalar String) and
   `node.slot.bits` / `node.slot2.bits` when their kind is 0; it re-reads them after every GC point (a lambda
   `currentNode()` that copies the node with the rooted words written back). Unboxed slot bits (kind 1-3) are
   kept as they are and never rooted (an unboxed Int must not be traced). A plain input that is a `json::kView`
   is turned into its typed node at entry (`json::nodeOfWord`), so the arms see views only as typed nodes.
3. **Scalars**: `DEC_INT`, `DEC_FLOAT`, `DEC_BOOL`, `DEC_STRING` and `DEC_NULL` read a typed `Scalar` node
   directly: an Int gives `Ok` of kind 1 with no Value; a String node of form `Word` gives that String; of form
   `Utf8` or `CodePoint` (a constructor name, a Char) a new String (`json::materialize`). Their failures, and
   `DEC_VALUE`, materialise the input (`json::materialize`), so error texts and `decodeValue` results are
   unchanged.
4. **Containers on a typed node**:
   - `DEC_FIELD` on a record: find the field by name among `tg::childName(v, k)` (ASCII compare against the
     decoder's name units, `strEqualWord`), then decode `tg::child(v, k)` as a typed input; on other objects
     (a constructor's `tag`/`contents`, a Dict with String keys, a sentinel) walk a `json::Cursor` and compare
     keys with `strEqualWord`. The search allocates nothing; the one child is decoded.
   - `DEC_INDEX`: a cursor stepped `i` times (tuples and constructor contents by `tg::child` directly).
   - `DEC_LIST`, `DEC_ARRAY`, `DEC_KEYVALUE`: copy the children's (key, node) pairs into a buffer first, since a
     `tg::ListCursor`/`DictCursor` holds raw addresses that a collection would leave stale: a
     `std::vector<json::Node>` (and keys) whose boxed words are mirrored in one `RootedSlots`, written back into
     each node before it is decoded. Filling the buffer allocates nothing on the Elm heap. Then decode each
     element as today (same order, same `firstFailing*` rescans, now over the buffer).
   - Plain (Word) objects and arrays keep today's code, including 7.1's cache.
5. `json::expandView` stays (JsonMapping) but the interpreter no longer calls it.
6. Tests:
   - J9: handwritten decoders over every typed form, each compared with the same decoder on the view's parsed
     text: record field (`field`, `at`), tuple and constructor contents (`index`), `list` and `array` over a List,
     an Array and a Set, `keyValuePairs`/`dict` over a Dict with String keys and `list (index 0 ...)` over one with
     Int keys, a bracketed and a plain `Maybe`, a sentinel; failures give the same error text as on the parsed text;
     under `pressureHeapConfig` with a `map2` callback that collects; a 100,000-element List view decoded with
     `list int` (no Value per element: count `Objects allocated` against the length, as a sanity check only).
   - `JsonAutoRoundTripTest.elm` "handwritten decoders": add `index`, `keyValuePairs` and `list` over a Set and a
     Dict view; both backends.
7. Exit: a new eco-only workload `ja-decode-handwritten` in `examples/benchmarks/src/JsonAutoBench.elm` (the
   20,000 rows' view decoded with `Decode.list DirectCallKernels.rowDecoder`, checking the id sum once and the
   first row after), measured against jr-rows-decode-value (155 ms, the same decoder on a parsed Value).

Order: 7.1, then 7.3, then 7.2 (it changes what the compiler optimises and needs the full gate). Build, run the
targeted tests, and measure once against the baseline after each; the licence pins of `JsonExports.cpp` need a
re-audit row after each (`kernel-license-audit.csv`, then `check-kernel-license-manifest.sh --update`).

## Json.Auto mapping decisions (taken with the user, 2026-12-07)

O1. **Custom types:** aeson's tagged encoding: `{"tag":"Red"}`, `{"tag":"Circle","contents":1.5}`,
   `{"tag":"Rect","contents":[1,2]}`; one JSON kind (object) per type, no index-like keys. **Dict:** an object for
   `String` keys, otherwise an array of `[k, v]` pairs. **Char:** a one-character string.
O2. **Maybe:** `null` or the value, with `[]`/`[x]` when the payload can itself encode as null (a Maybe, unit or a
   `Value`); a Float payload stays plain, so `Just NaN`, and `Just ±Infinity` through text, decode as `Nothing`
   (documented). A `Nothing` record field is written as `null`, not omitted.
O3. **Opaque types:** no restriction in v1, documented (Json.Auto can decode into a type whose module hides its
   constructors, bypassing its smart constructors). Restricting needs exposure data monomorphization doesn't have
   (a `.ecot` format change): a later step if needed.
O4. **Unencodable types:** compile, and encode a sentinel error object in place of each unencodable part (functions
   included); `decoder` at such a type fails at run time (step 5.4), except at a type containing a function or a
   function-bearing opaque type, which is a compile error (the Dynamic plan's `witness` rule).

## Expected effect (estimated, not measured)

Parsing from 4.5-5.8x slower than V8 to about 1-1.5x; encoding from 12.6x to 1-2x; `decodeValue` on Json.Encode
Values loses its 338 ms; the interpreter from 2.5x to 1.2-1.5x; a third of today's heap objects per parsed member
(a String key shared, no Tuple2 or Cons). Most of the seven JSON workloads should reach or pass eco JS.

## Not verified

- Whether other kernels besides the Json ones derive slot kinds from tags (HEAP_046 lists them); check at step 3
  that no Value reaches one as a bare String in a way that matters.
- (The MLIR partition split and the type table moved to the Dynamic plan's step 1.)

## Review log (2026-12-07)

First review, corrected:

- Bare boxed Int/Float as Values would break the interpreter's tag-derived kinds (HEAP_046): numbers stay wrapped.
- The empty builder, `""`, Nil and Nothing are one word (HEAP_010): builders get their own forms; Empty means `""`.
- An object as one Custom hits the 2,040-field cap: key array plus value array.
- `Json_run` was a third nlohmann user in the hot path: the step 1 converter.
- The input rule was about headers, not where the units live; large String bodies are pinned.
- No large UTF-8 leaf exists: ASCII output goes through `allocAsciiOut`.
- `writeJsJson`'s escaping works on `std::string` and can't be reused as is.
- The payload checker looks up fields by name and prints subvalues: a tape, not a stream.
- `std::from_chars` replaced with the repo's `strtod` convention plus exact fast paths.
- PortRuntime also calls `eco_json_check_payload`; the Facts rows change in step 3.
- Intern-table rooting and FORBID_HEAP_005.
- Port decoders are built before mono, not by `specializePortNode`, and use `andThen`: fallback moved to C++.
- Type-id specialization and wrapper erasure: now owned by plans/dynamic.md (typed pass, recorded use types).
- Docs come from the Elm doc comments, not the JS stubs; eco/system has no native-only precedent.
- The JS warning had no channel and fired on the intended idiom: dropped.
- The inner-Maybe rule was too narrow.
- Type ids skip names: new type-table kinds, now in the Dynamic plan.
- `==` and ValueHash had no JSON case.

Second review (with plans/dynamic.md), corrected:

- Equality: the "one-sided subset" summary misstated elm/core; the real JS behaviour (run under node) includes
  container-against-scalar matches, inherited keys, TypeErrors and the `"$"` Dict path. Native `==` decides most
  cross-kind cases before `eqHelp`, and a one-sided `==` has no usable hash while hashed containers take Value keys:
  symmetric container rule proposed, divergences listed and tested. Then decided by the
  user (decision 4): Value follows JSON equality (JSON Schema's instance equality, numbers mathematically, so an
  Int and a Float compare exactly), Dynamic follows eco's. NaN can't be a Value (`Encode.float` makes it null),
  so Value equality is a full equivalence relation on content; ±Infinity stays (parse overflow, as `JSON.parse`).
- "All containers hash alike" was not consistent with the equality; replaced. "Costs nothing extra" removed.
- `addEntry` takes the callback; `emptyArray`/`emptyObject` take unit; the empty builders are now zero-field
  Customs so `wrap`'s pass-through of arbitrary values (elm/browser Debugger) stays safe.
- −0 is a Float; 19-digit integers in i64 stay Ints.
- A Dynamic used as a Value needs its own reserved ctor (`CTOR_JSON_VIEW`), distinct from `CTOR_DYNAMIC`.
- Step 6 converted views by allocating where `==`, hashing and `JsonRead` must not; readers now walk views in place,
  and the missed readers (HtmlWriter, VirtualDom, Dom, HttpServer) are listed. `Debug.toString` of a Value is
  `<internals>` under JS too: not a bug.
- `Elm.Kernel.JsonAuto` is the wrong prefix for eco/system (`Eco.Kernel.JsonAuto`); the JS `decoder` stub must be a
  function.
- Pinning comes from `witness`, not from the `JsonAuto.decoder` kernel; the spec-sharing check moved to the Dynamic
  plan's tests; the review log's stale TypedJsonAuto line replaced.
- Step 0.1's update list named files that hold only compiler-emitted tags; replaced.
- Step 1 deleted helpers that the payload checker uses until step 2; the step 1 writer must dedupe `ENC_OBJECT`.
- Step 2's exit grep would hit notes and history; `gc-heap-tsan` adds the vendor directory, not nlohmann.
- Licence rules restated (pins and audit rows; JsonRead is unpinned).
- Step 4's intern-pointer fast path never fires without seeding: moved to step 7.
- "step 5.9" was 5.4; citation drift fixed (NULL_CONS_MAX, makeUtf8LeafFromBytes, eco_string_flat,
  wrapField/wrapIndex, PortRuntime, test/main.cpp).
- The phase-workload source was in a session scratchpad: copied to `local-dev/json-phase/`.
- Existing conformance tests extended rather than duplicated; `__proto__` cases added.

Third review (equality and the Dynamic/Value split, against both plans and the code), corrected:

- Blocking: native `==` decides constants and Strings before any Custom code, at every depth inside ordinary Elm
  structures, so a JSON view mapping to null, a boolean or a string could never equal its plain Value. Invariant:
  JSON views exist only for arrays and objects; `fromDynamic` and the cursor's child reads decide by the value's
  JSON and give plain forms for scalars.
- `jsonEq` keeps its own stack (cursor pairs can't be replayed through `EqDeferred`) and sits before `eqHelp`'s ctor
  test (INT and FLOAT are different ctors); "native already does most rules" corrected.
- ValueHash's shared item budget would make an order-independent object hash order-dependent: per-JSON-level
  counting with per-member sub-hashers.
- NaN had producers besides `wrap_Float` (the generic `wrap`, `fromDynamic`, the cursor): one `jsonFloat` helper.
  ±Infinity stays a number (printed as `null`): excluded from the text round-trip property test.
- The step 5 interim compared views by identity (FORBID_HEAP_005, no stable hash): now as a Dynamic. `DEC_AUTO` at
  scalar types and at `Json.Value` was undefined.
- Zero-field Customs are forbidden (HEAP_044): the empty builders have one unit field. `_Char` gives a String.
- A fixed id table (BOOL/STRING ids reused at step 3); null 100 still aliases a user nullary constructor through
  `wrap` (accepted); a `maxCtorIndex = 0xFFEF` check.
- NaN and 2^53 cases moved from the node-recorded tests to `test/eco-divergence`. Open decisions renamed O1-O4,
  distinct from the decided list; "within i64" defined; "view" means a JSON view, not a HEAP_091 Hashed view.

Then the user decided O1-O4 (O1 C: aeson tagged custom types; O2 A; O3 A; O4 B: a sentinel, not a compile error):
the mapping in 6.1, `fromDynamic` (custom types are never scalars now), step 5.4 and the tests follow.

After the Dynamic plan was lowered against the code (2026-12-07): step 5 needs Dynamic's steps 0-6; `decoderFor`
passes the witness's Int id through `Dynamic.Internal`; the Json.Auto C++ kernel moves into elm-kernel-cpp
(eco/system libraries can't link it); `encode` writes the sentinel for functions too (`Dynamic.from` accepts every
type), while `decoder` at a function-bearing type stays a compile error.

## Implementation notes (2026-12-07)

Steps 0-6 are in the tree. Where the code differs from the text above, and why:

- **Order.** Step 1's intermediate converter was skipped: the parser, writer and builders went straight to the
  step 3 forms, so `JsonCtors.hpp` became `runtime/src/allocator/JsonValue.hpp` (the forms, readers, the id table
  `json::kInt` 0xFFF0 ... `json::kEncObjectEnd` 0xFFF9, and `json::kDecAuto` 23). It is in the runtime, not
  elm-kernel-cpp, because `ValueHash.cpp` reads it.
- **The Json.Auto kernel lives in eco/system** (`system-kernel-cpp/src/eco-system/JsonAuto/`, an ordinary
  `eco_system_module`), not in elm-kernel-cpp as step 5.6 said: an `Eco_Kernel_JsonAuto_` symbol defined under
  elm-kernel-cpp/src makes `check-kernel-homes.sh` see the `JsonAuto` home twice. Instead the mapping and the Value
  constructors moved to the runtime (`allocator/JsonMapping.hpp/.cpp`: `makeInt`, `makeFloat` (NaN null),
  `buildArrayForm`, `buildObjectForm`, `makeView`, `fromTyped`, `expandView`, the `Node`/`Cursor` readers and
  `json::equal`), which the eco/system kernel, elm/json's kernel, `Utils.cpp` and `ValueHash.cpp` all reach. The
  kernel exports are then two lines each. `tg::appendTypeName` moved from DynamicExports.cpp into TypeGraph.cpp
  for the sentinel's type text.
- **JsonMapping.hpp replaces JsonTyped.cpp** (step 6): one file holds the whole mapping; `jsonEq` is
  `json::equal` there, used by `Utils.cpp`'s eqHelp for Customs with ctors 0xFFF0-0xFFF5 (builder cells never
  reach it).
- **Hash v6** (design_docs/theory/runtime/value-hash.md): an object mixes its member count up to 33 and, up to
  32 members, the sum of per-member sub-hashes (budget 8); the count is capped so a huge Dict view costs O(1),
  which the "charge min(n, 256)" of the Equality section did not give. Views and plain Values hash through the
  same `Hasher::jsonNode`, so they agree by construction.
- **The Json.Auto decoder's fallback** reads its input into an off-heap `JsonTape` (through the mapping's nodes
  for a Value, or straight from the text when `decodeString` runs a Json.Auto decoder) and builds the type from
  the tape with `dyn::Builder`; the tape holds no heap words, so the builder's allocations move nothing it reads.
  A missing record field of a `Maybe` type decodes as `Nothing` (aeson's rule); any other missing field fails.
  Decoding null at `Float` gives NaN (the inverse of the NaN rule).
- **`Encode.object` drops a `__proto__` field**, as JavaScript's `object[key] = value` assigns it to the prototype
  (recorded from node, `JsonValueFormsTest`); the parser keeps one, as `JSON.parse` does.
- **nlohmann is removed**: `vendor/nlohmann` deleted, the payload check and heap config files read a `JsonTape`
  (HeapConfigJson.cpp keeps its API through a small adapter), ports and flags use `eco_json_run_on_utf8` and
  `eco_json_encode_utf8`.

Tests: `test/kernel/JsonKernelTest.cpp` J1-J9 (round trips and error cases against node, equality and hash, builders
and `wrap`, decoding, the tape, GC pressure, the JSONTestSuite corpus (`test/json-test-suite/`, all 318 files as
node answers), JSON views on the fixture graph under GC pressure); `test/elm-conformance/src/JsonValue{Equality,Forms}Test.elm`
(recorded from node); `test/eco-divergence/src/JsonValueEqualityDivergenceTest.elm`;
`test/eco-system/src/JsonAuto{RoundTrip,Equality}Test.elm` (native and JS, the step 6.7 table and a 200-value
property check). `DynamicJsonEqualityTest`'s XFAIL-NATIVE pin is removed (it passes).

Invariants: HEAP_093 (the Value forms), HEAP_094 (JSON views); HEAP_046's text updated.

### Step 7 review (2026-12-07)

An adversarial pass over the first write-up of step 7, against the code, corrected:
- Tagged unions: a nullary constructor keeps its plain null-cons word and a boxed constructor at index 0 is not
  tagged (HEAP_086); the write-up tagged both.
- The builder's tests live in `test/allocator/TypeGraphTest.cpp`; there is no `DynamicBuilderTest.cpp`.
- `DEC_NULL` holds a fallback value, not a decoder: the seeding walk must not enter it.
- `json::strEqual` builds two `std::u16string`s for mixed forms: in-place reads need `strEqualWord`.
- `materialize` was private to JsonMapping.cpp; 7.3 needs it public.
- The shared-keys test compared source order; sharing is by the final (deduplicated, JavaScript-ordered) keys.
- `ja-decode-text` runs the Json.Auto tape decoder, which the outlined 7.1 never reached: 7.1.4 is that item.
- `beginMaybe` must dispatch on the Maybe type's kind (Custom, Nullable, Tagged); a Nullable's value field must be
  boxed; `staticKind` must follow erased wrappers to their field's kind.
- The decoder interpreter's input becomes either a Value word or a typed node, with explicit rooting rules for
  boxed and unboxed slot words.
- Checked and kept: MONO_031's "meets a type variable" condition does not count kernel calls
  (`RepresentationMeets.elm`), so listing `witnessFor` is the only compiler change 7.2 needs; caches are C++ memory
  of one call (the immutability rule) and trust only equal words (FORBID_HEAP_005).

### Step 7 implementation notes (2026-12-07)

All three items are in the tree, as specified above, with these differences:
- 7.1.3: the context is reached through a per-thread pointer (`DecodeCtx::current`, saved and restored by each
  context) rather than a new `runDecoder` parameter; `Json.run`, `Json.runOnString` and `eco_json_run_on_utf8`
  each install one.
- 7.3: views are decoded by a separate `runDecoderNode` (a typed node as input) for `field`, `index`, `list`,
  `array`, `keyValuePairs`, `mapN` and the scalar decoders; every other decoder gets the node's Value (a view in
  O(1)). Two additions the profile asked for: the per-call cache also maps (`field` node, record type id) to the
  field's slot, and a scalar decoder on a scalar child is answered inline (`decodeScalarNode`).
  `json::nodeOfSlot` answers a primitive slot before viewing it. Measured once on the way (ja-decode-handwritten,
  18 decodes of the 20,000 rows' view): the one-level expansion took 1,348 ms, reading in place 179 ms.
- `makeOkKinded` and `makeDecoder1Kinded` build with `custom1`, without a `std::vector` per `Ok` (every decoder).
- 7.2: as specified; the builder's tests are `TypeGraph: the builder builds erased, nullable and tagged forms
  as the walker reads them`, J9's optimised-forms block, `KernelVisibleTest`'s witnessFor case and
  `JsonAutoRoundTripTest`'s "optimised forms" line, whose compiled type table shows `Msg` Tagged, `UserId`
  Wrapper and the `Maybe String` field Nullable.
- Measured once (suite `20261207-185714-json-step7` against `20261207-180629-json-final`): the eight JSON workloads
  -9.6 % (geomean), the rest of the suite -0.3 %; jr-rows-decode 259 -> 205 ms, jp-coord-decode 290 -> 216,
  dc-json-list-map5 60 -> 45, jr-rows-decode-value 155 -> 116, ja-decode-text 485 -> 360, ja-decode-handwritten 174
  (expansion: 1,348). That run showed ja-roundtrip 98 -> 136 ms: every `Json.run` set up a field cache. Fixed
  after it (no cache for a Json.Auto decoder, none reserved until used, `makeView` without a `std::vector`):
  80 ms, a quick run.
