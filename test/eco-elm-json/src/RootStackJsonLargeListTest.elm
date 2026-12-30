module RootStackJsonLargeListTest exposing (main)

{-| `Json.Decode.list` and `Json.Decode.array` decode a JSON array of 4,300,000 strings and return
every element.

The array holds the zero-padded strings "0000000" to "4299999", encoded with
`Json.Encode.list`, and the test logs the length of the decoded list and of the decoded array.

## eco

Guards the use of the GC's shadow root stack by the list and array decoders in
elm-kernel/src/json/JsonExports.cpp. That stack holds 65,536 records, so neither a decoder nor the
function that builds the list from the decoded values may push a number of records that grows with
the number of elements. One record per 64 elements would already overflow above 64 x 65,536 =
4,194,304 elements, which 4,300,000 exceeds. The decoded list is also too long to be built as one
chunk chain, the compact list form, which `chunkChainFits` in runtime/src/allocator/HeapHelpers.hpp
limits to a quarter of the nursery. test/eco-elm-json/src/RootStackJsonListTest.elm is the
70,000-element variant.

-}

-- CHECK: list: Ok 4300000
-- CHECK: array: Ok 4300000

import Array
import Html exposing (text)
import Json.Decode as D
import Json.Encode as E


{-| Returns `n` in decimal, padded with zeros on the left to seven digits.
-}
pad : Int -> String
pad n =
    String.padLeft 7 '0' (String.fromInt n)


{-| The 4,300,000 strings "0000000" to "4299999".
-}
strs : List String
strs =
    List.map pad (List.range 0 4299999)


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
