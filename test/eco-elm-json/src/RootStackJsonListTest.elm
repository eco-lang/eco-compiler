module RootStackJsonListTest exposing (main)

{-| `Json.Decode.list` and `Json.Decode.array` decode a JSON array of 70,000 strings and return
every element.

The array holds the zero-padded strings "00000" to "69999", encoded with `Json.Encode.list`,
and the test logs the length of the decoded list and of the decoded array.

## eco

Guards the use of the GC's shadow root stack by the list and array decoders in
elm-kernel/src/json/JsonExports.cpp. That stack holds 65,536 records, so neither a decoder nor the
function that builds the list from the decoded values may push a number of records that grows with
the number of elements. 70,000 elements overflow it at one record each.
test/eco-elm-json/src/RootStackJsonLargeListTest.elm covers a size at which one record per 64
elements overflows too.

-}

-- CHECK: list: Ok 70000
-- CHECK: array: Ok 70000

import Array
import Html exposing (text)
import Json.Decode as D
import Json.Encode as E


{-| Returns `n` in decimal, padded with zeros on the left to five digits.
-}
pad : Int -> String
pad n =
    String.padLeft 5 '0' (String.fromInt n)


{-| The 70,000 strings "00000" to "69999".
-}
strs : List String
strs =
    List.map pad (List.range 0 69999)


{-| The JSON text of an array of the strings in `strs`.
-}
json : String
json =
    E.encode 0 (E.list E.string strs)


main =
    let
        _ =
            Debug.log "list" (Result.map List.length (D.decodeString (D.list D.string) json))

        _ =
            Debug.log "array" (Result.map Array.length (D.decodeString (D.array D.string) json))

    in
    text "done"
