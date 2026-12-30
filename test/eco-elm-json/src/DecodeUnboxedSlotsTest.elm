module DecodeUnboxedSlotsTest exposing (main)

{-| Collection decoders whose element decoder is not a bare primitive decoder still yield `Int`,
`Float` and `Char` elements that arithmetic and string functions use correctly.

Each line decodes a collection and folds it to one value, so a wrong element shows up as a
wrong sum or string:

  - `list_field_int`, `list_map_int`, `list_oneof_int`: `list` over `field "v" int`, over
    `map (\x -> x * 2) int`, and over a `oneOf` mixing `field "v" int` with `int`.
  - `dict_field_int`: `dict` over `field "v" int`.
  - `pairs_field_float`: `keyValuePairs` over `field "v" float`, summing 1, 2.5 and 40.
  - `pairs_char`: `keyValuePairs` over a decoder that maps every value to the `Char` `'z'`.
  - `list_field_string`: `list` over `field "s" string`, joined with commas.
  - `array_field_int`: `array` over `field "v" int`.

## eco

Compiled code reads a list head or a `keyValuePairs` tuple value of type `Int`, `Float` or `Char` as
a raw number, whichever decoder produced it. A JSON kernel (elm-kernel/src/json/JsonExports.cpp)
that stored a boxed value there would have the reader take the bits of a pointer as the number. A
kernel that went by the outermost constructor of the element decoder would be right for a bare `int`
or `float` and wrong for `field "v" int`, `map f int` or a `Char` made by `map`, so the lines wrap
the primitive decoder in different combinators.

-}

-- CHECK: list_field_int: 43
-- CHECK: list_map_int: 86
-- CHECK: list_oneof_int: 43
-- CHECK: dict_field_int: 43
-- CHECK: pairs_field_float: 43.5
-- CHECK: pairs_char: "zzz"
-- CHECK: list_field_string: "a,b"
-- CHECK: array_field_int: 43

import Array
import Dict
import Html exposing (text)
import Json.Decode as D


{-| An array of three objects whose `v` is 1, 2 and 40.
-}
objects : String
objects =
    """[{"v":1},{"v":2},{"v":40}]"""


{-| An object of three members, each an object whose `v` is 1, 2.5 or 40.
-}
keyed : String
keyed =
    """{"a":{"v":1},"b":{"v":2.5},"c":{"v":40}}"""


main =
    let
        _ =
            Debug.log "list_field_int" (D.decodeString (D.list (D.field "v" D.int)) objects |> Result.map List.sum |> Result.withDefault -1)

        _ =
            Debug.log "list_map_int" (D.decodeString (D.list (D.map (\x -> x * 2) D.int)) "[1,2,40]" |> Result.map List.sum |> Result.withDefault -1)

        _ =
            Debug.log "list_oneof_int" (D.decodeString (D.list (D.oneOf [ D.field "v" D.int, D.int ])) "[{\"v\":1},2,40]" |> Result.map List.sum |> Result.withDefault -1)

        _ =
            Debug.log "dict_field_int" (D.decodeString (D.dict (D.field "v" D.int)) """{"a":{"v":1},"b":{"v":2},"c":{"v":40}}""" |> Result.map (Dict.foldl (\_ v s -> s + v) 0) |> Result.withDefault -1)

        _ =
            Debug.log "pairs_field_float" (D.decodeString (D.keyValuePairs (D.field "v" D.float)) keyed |> Result.map (List.map Tuple.second >> List.sum) |> Result.withDefault -1)

        _ =
            Debug.log "pairs_char" (D.decodeString (D.keyValuePairs (D.map (\_ -> 'z') D.value)) keyed |> Result.map (List.map Tuple.second >> String.fromList) |> Result.withDefault "failed")

        _ =
            Debug.log "list_field_string" (D.decodeString (D.list (D.field "s" D.string)) """[{"s":"a"},{"s":"b"}]""" |> Result.map (String.join ",") |> Result.withDefault "failed")

        _ =
            Debug.log "array_field_int" (D.decodeString (D.array (D.field "v" D.int)) objects |> Result.map (Array.foldl (+) 0) |> Result.withDefault -1)
    in
    text "done"
