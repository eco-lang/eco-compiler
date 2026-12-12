# F7 review A: elm/json, Json.Auto, Dynamic, SeqDictTrie, platform builders

Scope: every construction site in
`jvm/kernel/src/eco/kernel/{elm/json/Decoders,JsonValue,ElmArrays,JsonBuild}.java`, `elm/Json.java`,
`eco/dynamic/{AutoDecode,JsonMapping,Walker}.java`, `eco/{Dynamic,JsonAuto,SeqDictTrie,ValueHash}.java`,
`platform/{Flags,PortJson,Effects,TaskManager}.java`. I grepped every other file under `platform/` and
`eco/dynamic/` (Binding, ElmProcess, EventLoop, KeyedSubs, Manager(s), NativeHashOrder, PortHost, Ports, Resume,
Router, Task, Tasks, TypeGraph): none of them calls `Shapes.*` or `Rt.{record,custom,tuple2,tuple3,cons}`, and none
does `new Record/Custom/Cons/Tuple*`. `JsonBuild` and `JsonMapping`, apart from `:494`, build only through
`JsonValue.makeInt/makeFloat/arrayForm/objectForm`, which are counted once, at their definitions in JsonValue.

Elm package paths below are relative to `~/.eco/0.2.0/packages/`.

## Premises used (checked)

- **Layouts are per monomorphized type.** `CtorLayout` comes from `Types.computeCtorLayout`
  (compiler/src/Compiler/GenerateMlir/Types.elm:490-507). It gives one slot per constructor field, in
  declaration order, and a field is unboxed iff its *monomorphized* type is Int, Float or Char. So
  `Ok` of `Result Error Int` has an Int slot, `Just` of `Maybe Int` an Int slot, and `RBNode_elm_builtin`
  of `Dict Int v` an Int key slot. A kernel that puts a `Long` there is correct.
- **Record slot order.** Unboxed fields first, then boxed, each group sorted by name
  (Types.elm:410-441). The type table lists record fields in this heap-layout order
  (compiler/src/Compiler/GenerateMlir/TypeTable.elm:40-43, 415-440). `recordSlotInNameOrder` maps
  name order to that slot.
- **No representation passes under the JVM profile.** The JVM profile turns off every repr pass:
  `repr.eraseWrappers`, `eraseUnboxed`, `nullableMaybe`, `nullableUser` and `taggedUnions` are all False
  (compiler/src/Compiler/Config.elm:812-817). So the KIND_WRAPPER, KIND_NULLABLE and KIND_TAGGED
  table kinds never occur on the JVM.
- **Copying fields is safe.** Copying a field through `get(i)` keeps its kind: `get` boxes an Int, Float
  or Char slot to Long, Double or ElmChar, and a boxed slot holds no Long, Double or ElmChar (F7 rule 1
  applied to the source value).

## 1. Construction sites

| file:line | builder call | value (Elm type) | slots: Java classes -> expected kinds | class | note |
|---|---|---|---|---|---|
| elm/json/Decoders.java:66 (`decoder(tag, args)`; callers elm/Json.java:56-154) | `Shapes.custom(tag, args)` | Json.Decode `Decoder` node (kernel type, opaque) | DEC_INDEX: Long index (Json.java:84), decoder. DEC_NULL/DEC_SUCCEED: the user value (`_Int/_Float/_Char` variants: Long, Double, ElmChar, Json.java:60-68, 97-106). The rest: closures, decoders, Strings, lists | OK-internal | Read only through `get`/`getLong(0)` (Decoders.java:149, 239, 299) |
| Decoders.java:72 `ok(v)` (12 calls: :172 :175 :196 :200 :203 :208 :211 :252 :291 :339 :368 :396) | `Shapes.custom(0, new Object[]{v})` | `Ok a` of `Result Error a` (elm/core/1.0.5/src/Result.elm:32-34) | :172 String/Empty -> boxed (String); :175 Boolean -> boxed (Bool); :196 `Long.valueOf(n)` -> Int; :200/:203 `Double.valueOf` -> Float; :208/:252 the user's `null`/`succeed` value, its class set by the compiled caller (Decode.elm:603, 699); :211 a Json.Value form (Custom/NullCons/Boolean/String, never a bare Long/Double) -> boxed; :291 the mapN callback's result (compiled code); :339 Cons/Empty -> boxed; :368 Array Custom -> boxed; :396 Cons/Empty -> boxed | OK-proven | `a` is the decoder's monomorphized type: `int : Decoder Int`, `float : Decoder Float`, ... |
| Decoders.java:76 `err(e)` (via failure/wrapField/wrapIndex/:255/:278) | `Shapes.custom(1, new Object[]{e})` | `Err Error` | Custom (Error) -> boxed | OK-proven | |
| Decoders.java:89 | `Shapes.custom(3, String, value)` | `Failure String Value` (elm/json/1.1.4/src/Json/Decode.elm:493) | String/Empty, Json.Value form -> boxed, boxed | OK-proven | |
| Decoders.java:99 | `Shapes.custom(0, key, Error)` | `Field String Error` (Decode.elm:490) | key: an Elm String from the object form / decoder arg -> boxed; Error Custom -> boxed | OK-proven | |
| Decoders.java:104 | `Shapes.custom(1, Long.valueOf(index), Error)` | `Index Int Error` (Decode.elm:491) | Long -> Int; Custom -> boxed | OK-proven | Callers :347 and :364 pass an `int i`, widened to the `long` parameter |
| Decoders.java:255 | `Shapes.custom(3, arg0, value)` | `Failure String Value` | the `fail` message String; Value form -> boxed | OK-proven | |
| Decoders.java:276 | `Shapes.cons(Error, list)` | `List Error` | Custom -> boxed head | OK-proven | |
| Decoders.java:278 | `Shapes.custom(2, new Object[]{list})` | `OneOf (List Error)` (Decode.elm:492) | Cons/Empty -> boxed | OK-proven | |
| Decoders.java:337 | `Shapes.cons(payload(r), result)` | `List a` (`list : Decoder a -> Decoder (List a)`, Decode.elm:141) | payload of an `Ok a` (see the :72 row) -> kind of `a` | OK-proven | |
| Decoders.java:394 | `Shapes.cons(Shapes.tuple2(keys[i], payload(r)), result)` | `List (String, a)` (Decode.elm:209) | tuple: String key -> boxed; payload -> kind of `a`. Cons head Tuple2 -> boxed | OK-proven | |
| elm/json/JsonValue.java:175 | `Shapes.custom(K_INT, Long.valueOf(v))` | Json.Value number (reserved tag 0xFFF0) | Long | OK-internal | Read by `c.getLong(0)` (:200) |
| JsonValue.java:183 | `Shapes.custom(K_FLOAT, Double.valueOf(v))` | Json.Value (0xFFF1) | Double | OK-internal | `c.getDouble(0)` (:205) |
| JsonValue.java:188 | `Shapes.custom(K_ARRAY, new Object[]{elements})` | Json.Value (0xFFF2) | Object[] | OK-internal | Correctly wrapped |
| JsonValue.java:193 | `Shapes.custom(K_OBJECT, arrayForm, arrayForm)` | Json.Value (0xFFF4) | Custom, Custom | OK-internal | Used by JsonBuild.objectOf/finishArray and JsonMapping.materializeLevel/sentinelObject; their keys and values are Strings and Value forms |
| elm/json/ElmArrays.java:179 | `Shapes.custom(1, new Object[]{leaf})` | `Leaf (JsArray a)` (elm/core Array.elm:127-129) | Object[] -> boxed (JsArray) | OK-proven | |
| ElmArrays.java:189 | `Shapes.custom(0, new Object[]{sub})` | `SubTree (Tree a)`, `Tree a = JsArray (Node a)` (Array.elm:128, 132-133) | Object[] -> boxed | OK-proven | |
| ElmArrays.java:204 | `Shapes.custom(0, Long.valueOf(len), Long.valueOf(startShift), level, tail)` | `Array_elm_builtin Int Int (Tree a) (JsArray a)` (Array.elm:109, 124) | Long -> Int, Long -> Int, Object[] -> boxed, Object[] -> boxed | OK-proven | Constructor fields are in declaration order (Types.elm:490-507) |
| elm/Json.java:216 | `Shapes.custom(K_ENC_ARRAY_END, Empty)` | Json.Encode builder (0xFFF8) | Empty | OK-internal | Never escapes `wrap` |
| Json.java:221 | `Shapes.custom(K_ENC_OBJECT_END, Empty)` | builder (0xFFF9) | Empty | OK-internal | |
| Json.java:226 | `Shapes.custom(K_ENC_ARRAY_CELL, func(entry), array)` | builder (0xFFF6) | Value, builder | OK-internal | |
| Json.java:243 | `Shapes.custom(K_ENC_OBJECT_CELL, key, value, object)` | builder (0xFFF7) | String, Value, builder | OK-internal | |
| eco/dynamic/AutoDecode.java:187 `ok(v)` (calls :243 :251 :261) | `Shapes.custom(0, v)` | `Ok a` of `Result Error a`, `a` = the Json.Auto type id's type | :243 a view's payload: a value of that same type id built by compiled code; :251 a Value form; :261 a value the type-table builder made (rows below) | OK-proven | `v` has static type Object, so varargs wraps it |
| AutoDecode.java:191 `err(e)` | `Shapes.custom(1, e)` | `Err Error` | Custom -> boxed | OK-proven | |
| AutoDecode.java:195 | `Shapes.custom(3, String, Value)` | `Failure String Value` | String, Value form (valueOfTape: makeInt/makeFloat/Boolean/String/NULL/forms) -> boxed, boxed | OK-proven | |
| AutoDecode.java:268 | `Shapes.custom(0, String, e)` | `Field String Error` | boxed, boxed | OK-proven | |
| AutoDecode.java:270 | `Shapes.custom(1, Long.valueOf(st.index()), e)` | `Index Int Error` | Long -> Int; boxed | OK-proven | |
| AutoDecode.java:363 | `Shapes.cons(xs[i], l)` | `List e`, e = `t.listElem(type)` | each element built by `decode(..., elem)`, kind = elem's kind (see point (d)) | OK-proven | |
| AutoDecode.java:368 | `Shapes.tuple2(xs0, xs1)` / `tuple3(...)` | tuple of the table's `fieldType(tupleFirstField+i)` | each by its element type | OK-proven | |
| AutoDecode.java:369 | `Shapes.record(f.fields)` | record type `type` | `fields[slot]` is written at `slots[k] = recordSlotInNameOrder(type,k)` with type `fieldType(recordFirstField+slot)` (:582-587, 340) = heap-layout order | OK-proven | Order correct. A missing Maybe field gets Empty (Nothing) |
| AutoDecode.java:370 | `Shapes.custom(f.tag, xs)` | CTOR: a user constructor, field i of type `ctorFieldType(ctor,i)`. JUST: `Just p`, p = `maybePayloadType` | each by its field type; `Just` payload Long for `Maybe Int` -> Int slot (monomorphized layout) | OK-proven | xs is the field array (Object[] static), as intended |
| AutoDecode.java:406 | `Shapes.custom(setTag, dict)` | `Set_elm_builtin (Dict t ())` (elm/core Set.elm:45-46) | Custom/NullCons -> boxed | OK-proven | Values are `Empty.INSTANCE` = `()` |
| AutoDecode.java:442 | `Shapes.custom(0xFFFF, color, k, v, left, right)` | `RBNode_elm_builtin NColor k v (Dict k v) (Dict k v)` (elm/core Dict.elm:72-74) | NullCons -> boxed; k by keyType (Long for Int keys -> Int); v by valueType; Custom/NullCons x2 -> boxed | OK-proven | Field order = declaration order |
| eco/dynamic/JsonMapping.java:494 | `Shapes.custom(K_VIEW, Long.valueOf(typeId), payload)` | Json.Value view (0xFFF5) | Long, payload | OK-internal | Read via `getLong(0)`/`get(1)` (AutoDecode.java:242-243) |
| eco/JsonAuto.java:67 | `Shapes.custom(DEC_AUTO, Long.valueOf(id))` | Decoder node | Long | OK-internal | Read by `getLong(0)` (Decoders.java:299) |
| eco/Dynamic.java:64 `make` | `Shapes.custom(0xFFFA, Long.valueOf(typeId), payload)` | `Dynamic` (Elm declares it nullary and "never matches on it", eco/experimental/1.0.0/src/Dynamic/Internal.elm:34-38) | Long, payload (Long/Double/ElmChar through `from_typed_Int/Float/Char` :282-290, else the compiled value) | OK-internal | Read via `getLong(0)`, `get(1)`, `getLong/getDouble/getChar(1)` (:81-87, 312-331) |
| Dynamic.java:246 `list` (used by intList :252, stringList :260, children :334) | `Shapes.cons(x, l)` | `List Int` (typeArgs/fieldTypes/ctorArgs/functionArgs, Internal.elm:154-191), `List String` (fieldNames/ctorNames), `List Dynamic` (children, Internal.elm:104) | intList: `Long.valueOf(x<0?-1:x)` (:255) -> Int; stringList: String/Empty -> boxed; children: Dynamic Custom -> boxed | OK-proven | The `List<Integer>` that typeArgsOf/fieldTypes/ctorsOf/functionArgs build are converted to Long at :255 before any cons (bytecode leads cleared) |
| Dynamic.java:301 | `Shapes.custom(0, Long.valueOf(typeId))` | `Witness Int` (Internal.elm:43-44; projected by `witnessId`, :74-76) | Long -> Int | OK-proven | |
| eco/SeqDictTrie.java:39 | `Shapes.cons(entry, list)` | `List (Entry k v)` (eco/system/1.0.0/src/SeqDict.elm:83-84, 101) | Entry Custom from `flat` (a `Just`'s field via `get(0)`) -> boxed | OK-proven | |
| SeqDictTrie.java:41 | `Shapes.custom(1, n.get(0), list)` | `Collision Int (List (Entry k v))` (SeqDict.elm:101) | `get(0)` of an Int slot = Long -> Int; Cons/Empty -> boxed | OK-proven | Copies through `get` |
| SeqDictTrie.java:57 | `Shapes.custom(1, node)` | `Sub (Node k v)` (SeqDict.elm:108) | Custom -> boxed | OK-proven | |
| SeqDictTrie.java:58 | `Shapes.custom(0, entry)` | `Data (Entry k v)` (SeqDict.elm:107) | Custom -> boxed | OK-proven | |
| SeqDictTrie.java:60 | `Shapes.custom(0, n.get(0), out)` | `Branch Int (JsArray (Slot k v))` (SeqDict.elm:100) | Long -> Int; Object[] -> boxed | OK-proven | |
| platform/Flags.java:210 | `Shapes.cons(decode(...), list)` | `List e` by the table | element by its type | OK-proven | |
| Flags.java:228 | `Shapes.tuple2/3(xs...)` | tuple by the table | each by its type | OK-proven | |
| Flags.java:247 | `Shapes.record(fields)` | record by the table | `fields[i]` from `fieldType(ff+i)` / `fieldName(ff+i)`, i.e. table = layout order | OK-proven | Order correct |
| Flags.java:323 | `Shapes.custom(justTag, decode(v, payload))` | `Just a` with a = `fieldType(ctorFirstField(Just))` | kind of a | OK-proven | |
| Flags.java:340 | `Shapes.custom(setTag, dict)` | `Set_elm_builtin (Dict t ())` | boxed | OK-proven | |
| Flags.java:364 | `Shapes.custom(ctorTag, fields)` | user constructor by the table | field i by `fieldType(ff+i)` | OK-proven | |
| Flags.java:425 | `Shapes.custom(nodeTag, color, key, value, left, right)` | `RBNode_elm_builtin` | NullCons; key by keyType; value by valueType (Empty for a Set); Custom/NullCons x2 | OK-proven | |
| platform/PortJson.java:1012 | `Shapes.custom(justTag, inner)` | `Just a` | kind of a | OK-proven | |
| PortJson.java:1029 | `Shapes.cons(items[i], list)` | `List e` | by elem type | OK-proven | |
| PortJson.java:1054-1055 | `Shapes.tuple2/3(items...)` | tuple | by element types | OK-proven | Arity other than 2 or 3 gives Empty (not F7) |
| PortJson.java:1080 | `Shapes.record(fields)` | record | `fields[slot]` with `slot = recordSlotInNameOrder(t,type,k)` and type `fieldType(ff+slot)` = layout order | OK-proven | Order correct |
| PortJson.java:1118 | `Shapes.custom(ctorTag, fields)` | user constructor | field i by `fieldType(ctorFirstField(ci)+i)` | OK-proven | |
| platform/Effects.java:157 | `Shapes.custom(FX_NODE, bags)` | Cmd/Sub bag (kernel-internal) | list | OK-internal | |
| Effects.java:162 | `Shapes.custom(FX_MAP, tagger, bag)` | bag | closure, bag | OK-internal | |
| Effects.java:167 | `Shapes.custom(FX_LEAF, home, value)` | bag | String, manager cmd (Long/Double/ElmChar from `Platform.leaf_Int/_Float/_Char`, elm/Platform.java:37-49) | OK-internal | Bags are taken apart only by Effects (`node.get(i)`); the leaf values go to Java managers as a `java.util.List` |
| Effects.java:350 | `Shapes.cons(tagger, taggers)` | kernel-private tagger list | closure | OK-internal | |
| platform/TaskManager.java:63 | `Shapes.custom(0, Task.andThen(...))` | `Perform (Task Never msg)` (elm/core/1.0.5/src/Task.elm:256-257) | Task -> boxed | OK-proven | |

### Point (d): type-table-driven builders, Int/Float/Char against the rest

The checks that matter for (d) are of what each builder produces for each table type: exactly
Long, Double or ElmChar for an Int, Float or Char field type, and never one of those three for any
other type. All four builders below agree with the program's layout.

| builder | Int | Float | Char | every other type (never L/D/EC) |
|---|---|---|---|---|
| PortJson.FromJson.go (:974-1124) | `asInt`: the parsed `Long`, `0L`, or `d.longValue()` autoboxed -> **Long** (the `i == null ? fail : i` conditional is a reference conditional, so nothing is unboxed) | `(double) l` autoboxed, or the parsed `Double` -> **Double** | `ElmChar.of(cp)` -> **ElmChar** | Bool -> Boolean; String -> String/Empty; Unit -> Empty; Maybe -> Empty / Custom; List -> Cons/Empty; Tuple -> Tuple2/3; Record -> Record/Empty; Json -> the bridge's Value form; Custom -> NullCons/Custom; Array/Set/Dict/Bytes/opaque/function/**type variable (K_OPAQUE)** refused |
| Flags.Decoder (:200-427) | `d.longValueExact()` (a `long`, autoboxed by `return` to Object) -> **Long** | `Double.parseDouble` autoboxed -> **Double** | `ElmChar.of` -> **ElmChar** | Bool -> Boolean; String -> String/Empty; Unit -> Empty; Maybe/Set/Dict/custom/List/Tuple/Record shapes; **KIND_POLYMORPHIC/FUNCTION/others refused** (`default -> bad`) |
| AutoDecode.decodePrim/decode (:458-646) | `Long.valueOf(...)` (:503, :507) -> **Long** | `Double.valueOf(...)` incl. NaN for null (:514-522) -> **Double** | `ElmChar.of(...)` (:531, :536) -> **ElmChar** | Bool -> Boolean; String -> String; Unit -> Empty; Json.Value -> valueOfTape forms (never a bare Long/Double); Maybe -> Empty/Custom; containers -> shapes; **POLYMORPHIC/FUNCTION refused** (`default -> fail`, :476-478); unencodable types refused first (:245-249) |
| Dynamic | `from_typed_Int` -> Long (:282) | `from_typed_Float` -> Double (:286) | `from_typed_Char` -> ElmChar (:290) | other payloads are the compiled value itself. Children's payloads come from Walker through `get(i)` (Walker.java:312-327, 350-412), so their kinds stay faithful. The Elm-visible `List Int` results use Long (:255) |

A field whose type is still a type variable (MONO_021 residual, boxed) can never receive a Long,
Double or ElmChar from these builders, because all three refuse KIND_POLYMORPHIC.

## 2. BUG findings

**None.** I found no site that puts a Long, Double or ElmChar where the static type is not Int,
Float or Char, and no Int, Float or Char slot that receives another Java type. No record is built
out of layout order. None of the bytecode leads in these files reaches a shape:
- `JsonBuild.objectOf`: an `ArrayList<Integer>` of positions.
- `JsonMapping.materializeLevel`, `order` and `unencodablePart`: Integer index lists, a sort permutation, and the `Map<Integer,String>` key.
- `AutoDecode.dictOrSet`: an `Integer[]` sort order.
- `JsonValue.objectMembers`: an `Integer[]` sort order.
- `PortJson.quote`: the `String.format` varargs.
- `Dynamic.functionArgs`, `fieldTypes`, `typeArgsOf` and `ctorsOf`: `List<Integer>`, converted to Long at Dynamic.java:255 before the cons.

### Residual notes (not bugs)

- **R1.** The `Ok`/`Just`/cons payload kinds rest on the monomorphized layout of the instantiation, for
  example `Result Error Int` with an Int `Ok` slot. That holds unless a program's view of such a value
  is an erased type variable (MONO_021/029) while the kernel's payload is a Long. For the decoders
  that would need a `Decoder a` whose `a` stays a residual variable yet carries Int values, and Int
  sources (`Decode.int`, literals) fix `a` to Int. I know of no way to reach it; the E2E suite and the
  bootstrap are the net (F7).
- **R2.** AutoDecode (:491, `decodeCustom`) and Dynamic (:139, :206) treat KIND_WRAPPER, KIND_NULLABLE
  and KIND_TAGGED as ordinary customs. That is correct only because the JVM profile turns these repr
  passes off (Config.elm:812-817). If any of them is enabled for the JVM, AutoDecode would box an
  erased wrapper into a Custom, for example a Custom in an Int slot: a layout bug. Flags refuses
  these kinds; PortJson routes them by `builtinOf`.

## 3. INFO: reads of compiled-built values (all go through accessors; keep working when fields are unboxed)

- **Casts and pattern matches on the shape base classes.** These work only if 07's specialised classes
  are subclasses of `Custom`, `Record`, `Tuple2`, `Tuple3` and `Cons`, which today are `final`:
  - `(Record) impl` and `(Tuple2) Closure.apply…`: Effects.java:182, 188, 194.
  - `(Custom) cmd`: TaskManager.java:38, 61.
  - `(Custom) root`, `slots[i]` and `c.head()`: SeqDictTrie.java:27, 35, 46.
  - `(Tuple3)`, `(Record)` and `(Custom) v.obj`: Walker.java:314-326.
  - `((Custom) v).get(0)`: PortJson.java:476.
  - `case Tuple2/Tuple3/Cons/Custom/Record` and `instanceof Record`: ValueHash.java:290-325, 392.
- **Kind decided by `instanceof Long/Double/ElmChar` on a `get(i)` result** (correct, since `get`
  boxes):
  - `Walker.kindOf`: Walker.java:63-74, 140.
  - `ValueHash.boxed`: `case Long/Double/ElmChar`, ValueHash.java:266-279.
  - `PortJson.toJson`: `(Long) v`, `(Double) v`, `(ElmChar) v` at :342-344.
  - `JsonMapping.primNode`: `(Long) v`, `(Double) v`, `(ElmChar) v` at :125-138.
- **Raw `Long`/`Double` accepted as a Json.Value.** `JsonValue.classify` (:162-167), `intOf` and
  `floatOf` (:200, :205) treat a raw `Long`/`Double` as a Value (defensive). No producer in scope
  builds such a Value: `Json.wrap` turns Long/Double into K_INT/K_FLOAT customs (Json.java:185-186).
- **No reads of the public array.** No file in scope reads `Custom.fields`, `Record.fields` or
  `Cons.head`/`.tail` directly: `AutoDecode.f.fields` is its own `Frame` field.

## 4. Counts

| class | count |
|---|---|
| OK-proven | 44 (Decoders 10, ElmArrays 3, AutoDecode 11, Dynamic 2, SeqDictTrie 5, Flags 7, PortJson 5, TaskManager 1) |
| OK-internal | 16 (Decoders 1, JsonValue 4, Json 4, JsonMapping 1, JsonAuto 1, Dynamic 1, Effects 4) |
| OK-likely | 0 |
| BUG-a | 0 |
| BUG-b | 0 |
| UNSURE | 0 |
| total rows | 60 (Decoders `ok` groups 12 call sites in one row) |
