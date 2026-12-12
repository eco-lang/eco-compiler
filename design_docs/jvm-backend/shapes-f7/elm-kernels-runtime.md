# F7 construction-site review — reviewer B

Scope: `/work/jvm/kernel/src/eco/kernel/elm/` (every file outside `elm/json/` that builds a shape; the
top-level `elm/Json.java` is included for completeness, in case "elm/json" meant only the directory) plus
`/work/jvm/runtime/src/eco/runtime/{Rt,ListOps,Cons,Printer,Structural}.java`.

Files under `elm/` that build no shape (checked by grep for `Shapes.`/`Rt.record|custom|tuple*|cons`, and
for `new Object[]`, `Task(s).succeed/fail`, `Integer/Character/Short/Byte/Float.valueOf`): Basics, Bitwise,
Char, Debug, Debugger, File, Platform, Process, Scheduler (its `succeed_Char`/`fail_Char` box with
`ElmChar.of`), Utils, CaseTables, html/*, regex/* (engine internals), time/{LocalZone,PosixTz,Tzif},
bytes/{ElmBytes,Utf8,DecodeFailure,Encoder (reads only)}. `Cons`, `Printer` and `Structural` build nothing.

Convention: "Long←long" means a Java `long` expression passed to an `Object` parameter / array element
(autoboxes to `Long`). Tuple and constructor fields are typed at the program's instantiation (e.g. `Just`
of a `Maybe Int` is an Int slot, as natively under monomorphization; MONO_013). Constructor fields are in
declaration order; record fields unboxed-first then boxed, each sorted by name.

## 1. Sites

| file:line | builder call | value (Elm type) | slots: Java classes -> expected kinds | class | note |
|---|---|---|---|---|---|
| String.java:82 | `custom(0,[tuple2(...)])` + `tuple2(ElmChar.of(cp), rest)` (2 calls) | `String.uncons : String -> Maybe (Char, String)` (core String.elm:553) | Just: Tuple2 -> boxed; tuple: ElmChar -> Char, String/Empty -> boxed | OK-proven | |
| String.java:127 | `cons(Empty, Empty)` | `split : … -> List String` (String.elm:189) `[""]` | Empty -> boxed | OK-proven | |
| String.java:376 | `custom(0,[Long.valueOf(v)])` | `toInt : String -> Maybe Int` (String.elm:445) | Long -> Int | OK-proven | |
| String.java:446 | `custom(0,[Double.valueOf(d)])` (`justFloat`) | `toFloat : String -> Maybe Float` (String.elm:480) | Double -> Float | OK-proven | |
| Str.java:85 | `cons(items.get(i), …)` (`Str.list`) | split/lines/words `List String` (String.elm:189/209/218); `indexes : … -> List Int` (String.elm:330) | split/lines/words: String/Empty -> boxed (String.java:135,143,146,163,170,182,192 all add `String`/`Str.out`); indexes: `Long.valueOf(at)` (String.java:339) -> Int | OK-proven | |
| Url.java:128 | `custom(0,[Str.out(units)])` | `percentDecode : String -> Maybe String` (url Url.elm:288) | String -> boxed | OK-proven | |
| Http.java:48 | `custom(1, a, b)` (`pair`) | `Body`/`Part` (opaque `type Body = Body`, http Http.elm:218; `type Part = Part`, :341) | String, String/Bytes/form Custom -> boxed | OK-internal | read only by HttpKernel via `get` |
| Http.java:58 | `custom(0, type, toBody, toValue)` | `Expect msg` (opaque, Http.elm:396) | String, closure, closure -> boxed | OK-internal | |
| Http.java:68 | `custom(3, bytes, mimeType)` | blob (opaque Body part) | Bytes, String -> boxed | OK-internal | |
| Http.java:78 | `custom(2,[parts])` | form body (opaque) | List Part -> boxed | OK-internal | |
| http/HttpManager.java:105 | `custom(1, record(fields))` (2 calls) | `MyCmd.Request {allowCookiesFromOtherDomains : Bool, body, expect, headers, method, timeout : Maybe Float, tracker : Maybe String, url}` (Http.elm:907-918) | all 8 fields boxed; array is a copy of the compiled-built record via `req.get(i)` (classes preserved), only `expect` replaced by a Custom | OK-proven | order preserved by copy; REQ_* indices (HttpKernel.java:66-73) match the sorted order |
| http/HttpManager.java:125 | `custom(0, c.get(0), closure)` | `MySub String (Progress -> msg)` (Http.elm:940-941) | String (copied), closure -> boxed | OK-proven | |
| http/HttpKernel.java:249 | `custom(0xFFFF, NullCons, k, v, left, right)` | `Dict String String` node (Metadata.headers, Http.elm:639) | NullCons color, String, String, Dict, Dict -> all boxed | OK-proven | RBEmpty is `NullCons.of(1)` (:243) |
| http/HttpKernel.java:257 | `record(r.status, headers, statusText, url)` | `Metadata { url : String, statusCode : Int, statusText : String, headers : Dict String String }` (Http.elm:635-639) | Long←long (`HttpService.Result.status` is `long`, HttpService.java:68) -> Int; Dict, String, String -> boxed | OK-proven | order = statusCode \| headers, statusText, url: correct |
| http/HttpKernel.java:268 | `custom(0,[elmText(url)])` | `Response.BadUrl_ String` (Http.elm:616) | String -> boxed | OK-proven | Timeout_/NetworkError_ are NullCons |
| http/HttpKernel.java:274 | `custom(3\|4, md, body)` | `BadStatus_/GoodStatus_ Metadata body` (Http.elm:619-620) | Record, body (String or Bytes from `toBody`) -> boxed | OK-proven | `body` is String/Bytes, never a primitive box |
| http/HttpKernel.java:280 | `custom(0, record(now, total))` (2 calls) | `Sending { sent : Int, size : Int }` (Http.elm:694) | Long←long, Long←long (`Progress` record fields `long`, HttpService.java:76) -> Int, Int | OK-proven | order sent, size: correct |
| http/HttpKernel.java:282 | `custom(0,[total])` | `Just` of `size : Maybe Int` (Http.elm:695) | Long←long -> Int | OK-proven | |
| http/HttpKernel.java:283 | `custom(1, record(now, size))` (2 calls) | `Receiving { received : Int, size : Maybe Int }` (Http.elm:695) | Long←long -> Int; Custom/Empty -> boxed | OK-proven | order received \| size: correct |
| http/HttpKernel.java:300 | `tuple2(tr.trackerValue, progress)` | `SelfMsg = (String, Progress)` (Http.elm:1011-1012) | String (copied from `Just` via `get(0)`, :406), Custom -> boxed | OK-proven | |
| http/HttpKernel.java:530 | `custom(0, e.get(0), e.get(1), composed)` | `Expect msg` (opaque) | copies + closure -> boxed | OK-internal | |
| http/HttpKernel.java:537 | `cons(xs.get(i), …)` (`HttpKernel.list`) | `List (MySub msg)` state | Customs -> boxed | OK-proven | |
| Json.java:216, :221 | `custom(0xFFF8/0xFFF9, Empty)` (2) | Json.Encode builder ends | Empty -> boxed | OK-internal | never escapes `wrap` |
| Json.java:226 | `custom(0xFFF6, apply1(func, entry), array)` | array builder cell | Json.Value (never a Long/Double: numbers are `Custom(0xFFF0/1)`, JsonValue.java:21-23), builder -> boxed | OK-internal | |
| Json.java:243 | `custom(0xFFF7, key, value, object)` | object builder cell | String, Json.Value, builder -> boxed | OK-internal | |
| Parser.java:107 | `tuple3(resultOffset, row, col)` | `isSubString : … -> (Int, Int, Int)` (parser Parser/Advanced.elm:1090) | Long←long ×3 -> Int ×3 | OK-proven | |
| Parser.java:162 | `tuple3(index, row, col)` | `findSubString : … -> (Int, Int, Int)` (Advanced.elm:1131; also :913) | Long←long ×3 -> Int ×3 | OK-proven | |
| Parser.java:200 | `tuple2(offset, total)` | `consumeBase : Int -> Int -> String -> (Int, Int)` (Advanced.elm:659) | Long←long ×2 -> Int ×2 | OK-proven | |
| Parser.java:226 | `tuple2(offset, total)` | `consumeBase16 : Int -> String -> (Int, Int)` (Advanced.elm:664) | Long←long ×2 -> Int ×2 | OK-proven | |
| Time.java:47 | `custom(0,[(long) offsetMinutes(), Empty])` | `Zone Int (List Era)` (time Time.elm:109-110) | Long (cast to `long` before boxing) -> Int; Empty -> boxed | OK-proven | |
| Time.java:59 | `custom(0,[name])` | `ZoneName.Name String` (Time.elm:596) | String -> boxed | OK-proven | |
| Time.java:61 | `custom(1,[(long) offsetMinutes()])` | `ZoneName.Offset Int` (Time.elm:597) | Long -> Int | OK-proven | |
| Time.java:71 | `custom(0,[intervalMs, task])` | returned where Elm says `setInterval : Float -> Task Never () -> Task x Never` (Time.elm:533) | Double←double, Task | OK-internal | never reached (Java manager replaces onEffects); if it were, a Custom where a Task is expected — not an F7 slot issue |
| time/TimeManager.java:100 | `custom(0,[System.currentTimeMillis()])` | `Posix Int` (Time.elm:68) | Long←long -> Int | OK-proven | |
| time/TimeManager.java:187 | `custom(0,[interval, composed])` | `MySub = Every Float (Posix -> msg)` (Time.elm:427-428) | Double (copied via `c.get(0)`) -> Float; closure -> boxed | OK-proven | |
| Regex.java:39 | `custom(0xFF00,[Long id, Long 0/1, Long 0/1])` | `Regex` (opaque `type Regex = Regex`, regex Regex.elm:47) | Long ×3 | OK-internal | read only by `getCompiledRegex` via `getLong(0)`; the two flags are Bools stored as Int-kind Longs, matching native's i64 layout — fine because no compiled code projects them |
| Regex.java:99 | `custom(0,[regexValue])` | `fromStringWith : Options -> String -> Maybe Regex` (Regex.elm:84) | Custom -> boxed | OK-proven | |
| Regex.java:129 | `custom(0,[String])` | `Just` in `submatches : List (Maybe String)` (Regex.elm:194) | String -> boxed | OK-proven | |
| Regex.java:131 | `cons(v, submatches)` | `List (Maybe String)` | Custom/Empty -> boxed | OK-proven | |
| Regex.java:135 | `record(Long at, Long number, match, submatches)` | `Match { match : String, index : Int, number : Int, submatches : List (Maybe String) }` (Regex.elm:190-194) | Long, Long -> Int, Int; String, List -> boxed | OK-proven | order index, number \| match, submatches: correct |
| Regex.java:142 | `cons(items.get(i), …)` | `List Match` / `List String` (split parts) | Record / String -> boxed | OK-proven | |
| Regex.java:224, :228, :246 | `cons(str, Empty)` (3) | `splitAtMost … -> List String` | String -> boxed | OK-proven | |
| VirtualDom.java:39 | `custom(0,[str])` | `Html.Dom.Node.Text String` (eco/system Html/Dom.elm:118) | String -> boxed | OK-proven | |
| VirtualDom.java:44, :49 | `custom(1, ns, tag, facts, kids)` (2) | `Element (Maybe String) String (List Fact) (List Node)` (Dom.elm:119) | Empty / `just(ns)`, String, List, List -> boxed | OK-proven | |
| VirtualDom.java:54, :59 | `custom(2, ns, tag, facts, keyedKids)` (2) | `KeyedElement (Maybe String) String (List Fact) (List (String, Node))` (Dom.elm:120) | all boxed | OK-proven | |
| VirtualDom.java:64 | `custom(3, closure, vnode)` | `Mapped Tagger Node` (Dom.elm:121) | closure, Custom -> boxed | OK-proven | |
| VirtualDom.java:69 | `custom(0,[x])` (`just`) | `Just` of `Maybe String` | String -> boxed | OK-proven | |
| VirtualDom.java:76, :81, :91 | `custom(0/1/3, …)` (3) | `Attribute String String`, `AttributeNS String String String`, `Style String String` (Dom.elm:145-148) | Strings -> boxed | OK-proven | |
| VirtualDom.java:86 | `custom(2, key, value)` | `Property String Json.Encode.Value` (Dom.elm:147) | String; Json.Value (a String/Bool/NullCons/Custom, never Long/Double, JsonValue.java:19-30) -> boxed | OK-proven | |
| VirtualDom.java:96 | `custom(4, event, decoder, Empty)` | `Event String Handler (List Tagger)` (Dom.elm:149) | String, Custom, Empty -> boxed | OK-proven | |
| VirtualDom.java:110 | `custom(4, name, handler, cons(closure, taggers))` (2 calls) | `Event …` / `List Tagger` | copies via `get`, closure -> boxed | OK-proven | |
| Browser.java:28 | `custom(0,[id])` | `Browser.Dom.Error = NotFound String` (browser Browser/Dom.elm:134-135) | String -> boxed | OK-proven | |
| Bytes.java:115 | `custom(0,[value])` | `Encoder.I8 Int` (bytes Bytes/Encode.elm:47) | Long←long -> Int | OK-proven | Encoder is a transparent type compiled code matches (Encode.elm:286-298, 328) |
| Bytes.java:120, :125, :135, :140 | `custom(1/2/4/5, endianness, value)` (4) | `I16/I32/U16/U32 Endianness Int` (Encode.elm:48-52) | NullCons (LE/BE, Bytes.elm:131) -> boxed; Long←long -> Int | OK-proven | |
| Bytes.java:130 | `custom(3,[value])` | `U8 Int` (Encode.elm:50) | Long←long -> Int | OK-proven | |
| Bytes.java:145, :150 | `custom(6/7, endianness, value)` (2) | `F32/F64 Endianness Float` (Encode.elm:53-54) | NullCons -> boxed; Double←double -> Float | OK-proven | |
| Bytes.java:155 | `custom(10,[bytes])` | `Bytes Bytes` (Encode.elm:57) | ElmBytes/Empty -> boxed | OK-proven | |
| Bytes.java:160 | `custom(9, Utf8.width(str), str)` | `Utf8 Int String` (Encode.elm:56) | Long←long (`Utf8.width` returns `long`, Utf8.java:25) -> Int; String -> boxed | OK-proven | |
| Bytes.java:179 | `custom(0,[t.get(1)])` | `decode : Decoder a -> Bytes -> Maybe a` (Bytes/Decode.elm:67) | whatever the decoder put in its tuple's slot 1 (class preserved by `get`) -> kind of `a` | OK-proven | given the decoders below are right |
| bytes/Reads.java:65 | `tuple2(newOffset, value)` (`result(long,long)`, used by i8/u8/i16/i32/u16/u32) | `Decoder (Bytes -> Int -> (Int, a))` with `a = Int` (Decode.elm:53, 78-119) | Long←long, Long←long (byte/short/int widened to the `long` parameter before boxing) -> Int, Int | OK-proven | |
| bytes/Reads.java:108, :115 | `tuple2(offset+4/8, v)` (2) | `float32/float64 : … -> Decoder Float` (Decode.elm:130,137) | Long←long; Double←double (f32 widened to `double v`) -> Int, Float | OK-proven | |
| bytes/Reads.java:129 | `tuple2(offset+length, slice)` | `bytes : Int -> Decoder Bytes` (Decode.elm:148) | Long; ElmBytes/Empty -> boxed | OK-proven | |
| bytes/Reads.java:139, :146 | `tuple2(offset[+length], Empty/s)` (2) | `string : Int -> Decoder String` (Decode.elm:177) | Long; String/Empty -> boxed | OK-proven | |
| List.java:50 | `cons(xs[i], l)` (`fromObjects`: fromArray, mapN, concat, take) | `List a` | elements copied from existing cells / closure results (D5 boxes) | OK-proven | pass-through |
| List.java:59 | `cons(head, tail)` | `(::) : a -> List a -> List a` | caller's box | OK-proven | pass-through |
| List.java:64 | `cons(long, tail)` overload | `cons_Int` | Long -> Int | OK-proven | resolves to `Shapes.cons(long,Object)` |
| List.java:69 | `cons(double, tail)` overload | `cons_Float` | Double -> Float | OK-proven | |
| List.java:74 | `consChar(int, tail)` | `cons_Char` | ElmChar -> Char | OK-proven | |
| List.java:207, :309 | `cons(c.head()/elems[...], …)` (reverse, sort) (2) | `List a` | copied heads | OK-proven | |
| JsArray.java:120 | `tuple2(Object[] or EMPTY, rest)` | `initializeFromList : Int -> List a -> (JsArray a, List a)` (core Elm/JsArray.elm:95) | Object[] (JsArray) -> boxed; Cons/Empty -> boxed | OK-proven | not varargs, so the array is not spread |
| ListOps.java:26, :134, :257 | `cons(...)` (fromList, reverse, sortWith) (3) | `List a` | copied heads / closure results; `indexedMap` passes `Long.valueOf(i)` as the Int argument (:45) | OK-proven | pass-through |
| Rt.java:44, :49, :54, :62, :71 | `Rt.cons/tuple2/tuple3/record/custom` -> `Shapes.*` (5) | anything generated code builds | pass-through; correctness is the generated code's (`Rt.boxInt/boxFloat/boxChar` give Long/Double/ElmChar, :101-111) | OK-likely | delegators only |
| Rt.java:366 | `cons(heads.get(i), …)` (`listAppend`) | `List a` | copied heads | OK-proven | |

Not builder calls but noted: `NullCons.of(...)` at Http.java:43, HttpKernel.java:243/264/266 (nullary constructors; no slots).

## 2. BUG findings

None. Every Int/Float/Char slot gets a `Long`/`Double`/`ElmChar` (all `long`/`double` locals or explicit
`(long)` casts before boxing; no `int`/`char` reaches an `Object` parameter), no `Long`/`Double`/`ElmChar`
lands in a slot whose static type is not Int/Float/Char, and all three kernel-built records
(Http `Metadata`, `Progress` payloads, Regex `Match`) are in unboxed-first, name-sorted order.

Bytecode lead in my files: `Printer.typedRecord` (Printer.java:639-648) boxes `Integer` only into a local
`Integer[] order` used to sort field indices for printing; it never reaches a shape. No other listed lead
is in my files.

## INFO: reads of compiled-built values by kind checks (keep working through `get(i)`)

- Printer.java:109-119 `kindOf` and :221-235 `printPrimitive`: `instanceof Long/Double/ElmChar` on field
  values obtained via `get(i)` to choose the printed kind.
- Structural.java:118 (`instanceof Double` on child pairs, "a Double inside a container stands for a raw
  Float slot") and :163-171 (`case Long/Double/ElmChar`) — children pushed via `get(i)`.
- Cons.java:36-53 `headKind`/`headLong`/`headDouble`/`headChar` cast `head` — accessors, will need the
  specialised-class versions but are the sanctioned path.
- HttpKernel.java:402 `just.getDouble(0)` (Request `timeout : Maybe Float`) and Encoder.java:44-49
  `getLong`/`getDouble` on Elm-built Encoder nodes — typed accessors, fine.
- String.java:451-455 `fromNumber` and Basics.java:107-128, Utils.java:51-75 `instanceof Long/Double` on
  function arguments (not field reads) — unaffected.
- HttpManager.java:98-105 copies a compiled-built `Request` record through `req.get(i)` into a new
  `Object[]` and rebuilds it with `Shapes.record`: correct only because `get` boxes and the factory then
  re-derives the same kinds (all eight fields are boxed anyway).

No direct field reads (`.head`, `.fields`, `.a`, …) on compiled-built values were found in these files.

## 3. Counts (98 builder calls)

| class | count |
|---|---|
| OK-proven | 82 |
| OK-internal | 11 (Http.java ×4, Json.java ×4, Regex.java:39, Time.java:71, HttpKernel.java:530) |
| OK-likely | 5 (Rt.java delegators) |
| BUG-a | 0 |
| BUG-b | 0 |
| UNSURE | 0 |
