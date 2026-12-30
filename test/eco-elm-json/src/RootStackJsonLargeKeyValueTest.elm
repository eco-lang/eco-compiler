module RootStackJsonLargeKeyValueTest exposing (main)

{-| `Json.Decode.keyValuePairs` decodes a JSON object with 4,300,000 keys and returns every pair.

The object is built with `Json.Encode.object`, mapping the zero-padded keys "0000000" to
"4299999" to their index, and the test logs the length of the decoded list.

## eco

Guards the use of the GC's shadow root stack by the key-value decoder in
elm-kernel/src/json/JsonExports.cpp. That stack holds 65,536 records, so neither a decoder nor the
function that builds the list from the decoded values may push a number of records that grows with
the number of pairs. One record per 64 pairs would already overflow above 64 x 65,536 = 4,194,304
pairs, which 4,300,000 exceeds. The list is also too long to be built as one chunk chain, the
compact list form, which `chunkChainFits` in runtime/src/allocator/HeapHelpers.hpp limits to a
quarter of the nursery. test/eco-elm-json/src/RootStackJsonKeyValueTest.elm is the 70,000-pair
variant.

-}

-- CHECK: pairs: Ok 4300000

import Html exposing (text)
import Json.Decode as D
import Json.Encode as E


{-| Returns `n` in decimal, padded with zeros on the left to seven digits.
-}
pad : Int -> String
pad n =
    String.padLeft 7 '0' (String.fromInt n)


{-| The 4,300,000 keys "0000000" to "4299999".
-}
strs : List String
strs =
    List.map pad (List.range 0 4299999)


{-| The JSON text of an object that maps each key in `strs` to its index.
-}
json : String
json =
    E.encode 0 (E.object (List.indexedMap (\i s -> ( s, E.int i )) strs))


main =
    let
        _ =
            Debug.log "pairs" (Result.map List.length (D.decodeString (D.keyValuePairs D.int) json))
    in
    text "done"
