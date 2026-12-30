module ArrayBoxedGcTest exposing (main)

{-| `Array.map`, `Array.indexedMap` and `Array.initialize` with boxed results, while the collector
runs.

The callbacks allocate for each of 100,000 elements, so that collections fall between the writes of
the results. The collector traces an array only up to its length, so a result written but not yet
counted would be lost or left pointing at the old place. Each row prints the length, a checksum over
all the elements and one element, and a lost or stale element changes the checksum.

The expected values are recorded from Elm on node.

-}

-- CHECK: bangs: (100000,434199147,Just "99999!")
-- CHECK: tagged: (100000,871512044,Just "1:54321")
-- CHECK: records: (100000,10000388890,Just "777")

import Array exposing (Array)


{-| The number of elements in each array.
-}
size : Int
size =
    100000


{-| The decimal text of each index, the source of both maps.
-}
strings : Array String
strings =
    Array.initialize size String.fromInt


{-| Returns a checksum of the length and the leading digits of each String, in order.

The digits are those of the first three characters, and count as 0 when these are not a number.

-}
checksum : Array String -> Int
checksum =
    Array.foldl (\s acc -> modBy 1000000007 (acc * 31 + String.length s + Maybe.withDefault 0 (String.toInt (String.left 3 s)))) 0


main : Program () () ()
main =
    let
        bangs =
            Array.map (\s -> s ++ "!") strings

        tagged =
            Array.indexedMap (\i s -> String.fromInt (modBy 97 i) ++ ":" ++ s) strings

        records =
            Array.initialize size (\i -> { a = String.fromInt i, b = i * 2 })

        recordSum =
            Array.foldl (\r acc -> acc + r.b + String.length r.a) 0 records

        _ =
            Debug.log "bangs" ( Array.length bangs, checksum bangs, Array.get 99999 bangs )

        _ =
            Debug.log "tagged" ( Array.length tagged, checksum tagged, Array.get 54321 tagged )

        _ =
            Debug.log "records" ( Array.length records, recordSum, Maybe.map .a (Array.get 777 records) )
    in
    Platform.worker { init = \_ -> ( (), Cmd.none ), update = \_ m -> ( m, Cmd.none ), subscriptions = \_ -> Sub.none }
