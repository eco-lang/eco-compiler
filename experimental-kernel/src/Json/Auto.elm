module Json.Auto exposing (encode, decoder, isSupported)

{-| Writing a JSON encoder and decoder by hand for each type is repetitive, and the compiled program
already describes its types. This module uses that description: [`encode`](#encode) turns any value
into a `Json.Encode.Value`, and [`decoder`](#decoder) decodes one at the type it is used at.

    type alias Person =
        { name : String, age : Int, email : Maybe String }

    Json.Encode.encode 0 (Json.Auto.encode { name = "Ada", age = 36, email = Nothing })
    --> "{\"age\":36,\"email\":null,\"name\":\"Ada\"}"

    personDecoder : Json.Decode.Decoder Person
    personDecoder =
        Json.Auto.decoder

**Not for JavaScript.** Json.Auto works in native and JVM programs. In JavaScript
[`isSupported`](#isSupported) is `False`, `encode` gives the object
`{"$eco":"Json.Auto.encode is supported only in native builds"}` for every value, and `decoder`
always fails. The rest of this page is about native and JVM programs.

The JSON of a value, its _mapping_:

  - `Bool`, `Int`, `Float` and `String` are themselves (a NaN `Float` is `null`; an infinity is
    written `null` by `Json.Encode.encode`); a `Char` is a one-character string; `()` is `null`.
  - A record is an object keyed by field name, in field-name order. A `Nothing` field is written,
    not left out; a missing field decodes as `Nothing` when its type is a `Maybe`.
  - `Maybe a` is `null` or the value, except that when `a` can itself be `null` (a `Maybe`, `()` or
    a `Json.Encode.Value`) it is `[]` or `[x]`: `Maybe (Maybe Int)` gives `[]`, `[null]` and `[5]`.
    So `Just (0/0)`, and `Just (1/0)` after a trip through text, decode as `Nothing` by this
    mapping.
  - A custom type of your own is an object, and so are `Result` and `Order`: `{"tag":"Red"}` for a
    constructor without arguments, `{"tag":"Circle","contents":1.5}` with one,
    `{"tag":"Rect","contents":[1,2]}` with several.
  - `List`, `Array`, tuples and `Set` (in its order) are arrays. A `Dict` with `String` keys is an
    object; any other `Dict` is an array of `[key, value]` pairs, in key order.
  - A `Json.Encode.Value` is itself.
  - A part that has no JSON, such as a function, a `Cmd`, a `Task`, `Bytes`, a `Dynamic`, is written
    as the object `{"$eco":"Json.Auto cannot encode <type>"}`, and JSON text does not decode at a
    type with such a part. `decoder` at a type containing a function, or a `Cmd`, `Task`, `Decoder`
    or another type whose values hold functions, is a compile error.

`decoder` reads a `Value` or JSON text by this mapping, and the error of a failure holds its field
and index path, as for any decoder. When `encode` was given a list, a tuple or a record, for
example, decoding that same `Value` at the same type gives the original back without converting it,
so a NaN, or a part that has no JSON, is kept.

The type a decoder is used at must be concrete; it comes from an annotation or from inference, as
for [`Dynamic.witness`](Dynamic#witness). Json.Auto can build values of a type whose module hides
its constructors, bypassing the functions that module offers to build them.

`==` on `Value`s compares JSON (numbers by value, objects' members in any order), so
`encode ( 1, 2 ) == encode [ 1, 2 ]`; compare `Dynamic`s to compare types.

@docs encode, decoder, isSupported

-}

import Dynamic exposing (Witness)
import Dynamic.Internal as Internal
import Eco.Kernel.JsonAuto
import Json.Decode exposing (Decoder)
import Json.Encode exposing (Value)


{-| Returns the JSON of any value, by the mapping above. In JavaScript it returns the same
`{"$eco": ...}` object for every value.
-}
encode : a -> Value
encode v =
    fromDynamic (Dynamic.from v)


{-| A decoder for the type it is used at, by the mapping above. In JavaScript it always fails.
-}
decoder : Decoder a
decoder =
    decoderFor Dynamic.witness


{-| Whether Json.Auto works in this program: `True` in native and JVM programs, `False` in
JavaScript.
-}
isSupported : Bool
isSupported =
    Dynamic.isSupported


{-| Returns the decoder for the type `w` stands for.
-}
decoderFor : Witness a -> Decoder a
decoderFor w =
    autoDecoder (Internal.witnessId w)


{-| Returns the kernel's decoder for the type with the given type id. Nothing checks that `a` is
that type.
-}
autoDecoder : Int -> Decoder a
autoDecoder id =
    Eco.Kernel.JsonAuto.decoder id


{-| Returns the JSON of the value in `d`, by the mapping for the type `d` holds.
-}
fromDynamic : Dynamic.Dynamic -> Value
fromDynamic d =
    Eco.Kernel.JsonAuto.fromDynamic d
