module RootStackJsonKeyValueTest exposing (main)

{-| `Json.Decode.keyValuePairs` decodes a JSON object with 70,000 keys and returns every pair.

The object is built with `Json.Encode.object`, mapping the zero-padded keys "00000" to
"69999" to their index, and the test logs the length of the decoded list.

## eco

Guards the use of the GC's shadow root stack by the key-value decoder in
elm-kernel/src/json/JsonExports.cpp. That stack holds 65,536 records, so neither a decoder nor the
function that builds the list from the decoded values may push a number of records that grows with
the number of pairs. 70,000 pairs overflow it at one record each.
test/eco-elm-json/src/RootStackJsonLargeKeyValueTest.elm covers a size at which one record per 64
pairs overflows too.

-}

-- CHECK: pairs: Ok 70000

import Array
import Html exposing (text)
import Json.Decode as D
import Json.Encode as E


{-| Returns `n` in decimal, padded with zeros on the left to five digits.
-}
pad : Int -> String
pad n =
    String.padLeft 5 '0' (String.fromInt n)


{-| The 70,000 keys "00000" to "69999".
-}
strs : List String
strs =
    List.map pad (List.range 0 69999)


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
