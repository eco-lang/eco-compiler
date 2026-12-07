module Json.Auto exposing (encode, decoder, isSupported)

{-| JSON for any type, without writing an encoder or a decoder: `encode` turns any value into a
`Json.Encode.Value`, and `decoder` decodes one back at the type it is used at.

    type alias Person =
        { name : String, age : Int, email : Maybe String }

    Json.Encode.encode 0 (Json.Auto.encode { name = "Ada", age = 36, email = Nothing })
    --> "{\"age\":36,\"email\":null,\"name\":\"Ada\"}"

    personDecoder : Json.Decode.Decoder Person
    personDecoder =
        Json.Auto.decoder

**Native only.** Under the JavaScript backend everything compiles, `isSupported` is `False`, `encode` gives
the object `{"$eco":"Json.Auto.encode is supported only in native builds"}` for every value, and `decoder`
always fails.

The JSON of a value:

  - `Bool`, `Int`, `Float` and `String` are themselves (a NaN `Float` is `null`; an infinity is written
    `null` by `Json.Encode.encode`); a `Char` is a one-character string; `()` is `null`.
  - A record is an object keyed by field name, in field-name order. A `Nothing` field is written as `null`,
    never left out; a missing field decodes as `Nothing` when its type is a `Maybe`.
  - `Maybe a` is `null` or the value, except that when `a` can itself be `null` (a `Maybe`, `()` or a
    `Json.Encode.Value`) it is `[]` or `[x]`: `Maybe (Maybe Int)` gives `[]`, `[null]` and `[5]`. So
    `Just (0/0)`, and `Just (1/0)` after a trip through text, decode as `Nothing`.
  - Any other custom type, `Result` and `Order` included, is an object: `{"tag":"Red"}` for a constructor
    without arguments, `{"tag":"Circle","contents":1.5}` with one, `{"tag":"Rect","contents":[1,2]}` with
    several (the encoding of Haskell's aeson).
  - `List`, `Array`, tuples and `Set` (in its order) are arrays. A `Dict` with `String` keys is an object;
    any other `Dict` is an array of `[key, value]` pairs, in key order.
  - A `Json.Encode.Value` is itself.
  - A part that has no JSON, such as a function, a `Cmd`, a `Task`, `Bytes`, a `Dynamic`, is written as the
    object `{"$eco":"Json.Auto cannot encode <type>"}`, and `decoder` at a type with such a part always
    fails. `decoder` at a type containing a function, or a `Cmd`, `Task`, `Decoder` or another type whose
    values hold functions, is a compile error.

`decoder` decodes any `Value` and any JSON text with this mapping (the field and index path of a failure is
in the error, as for any decoder). A `Value` made by `encode` and decoded at the same type comes back at once,
without being converted.

The type a decoder is used at must be concrete; it comes from an annotation or from inference, as for
`Dynamic.Type.witness`. Json.Auto can build values of a type whose module hides its constructors, bypassing
the functions that module offers to build them.

`==` on `Value`s compares JSON (numbers by value, objects' members in any order), so `encode ( 1, 2 ) ==
encode [ 1, 2 ]`; compare `Dynamic`s to compare types.

@docs encode, decoder, isSupported

-}

import Dynamic
import Dynamic.Internal as Internal
import Dynamic.Type exposing (Witness)
import Eco.Kernel.JsonAuto
import Json.Decode exposing (Decoder)
import Json.Encode exposing (Value)


{-| The JSON of any value. Native only: under JavaScript, the same `{"$eco": ...}` object for every value.
-}
encode : a -> Value
encode v =
    fromDynamic (Dynamic.from v)


{-| A decoder for the type it is used at. Native only: under JavaScript it always fails.
-}
decoder : Decoder a
decoder =
    decoderFor Dynamic.Type.witness


{-| Whether Json.Auto works in this build: True natively, False under JavaScript.
-}
isSupported : Bool
isSupported =
    Dynamic.isSupported


decoderFor : Witness a -> Decoder a
decoderFor w =
    autoDecoder (Internal.witnessId w)


autoDecoder : Int -> Decoder a
autoDecoder id =
    Eco.Kernel.JsonAuto.decoder id


fromDynamic : Dynamic.Dynamic -> Value
fromDynamic d =
    Eco.Kernel.JsonAuto.fromDynamic d
