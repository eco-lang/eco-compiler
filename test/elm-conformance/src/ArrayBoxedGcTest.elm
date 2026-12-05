module ArrayBoxedGcTest exposing (main)

{-| `Array.map` and `Array.indexedMap` over 100,000 Strings with callbacks that allocate a new String
for every element, and `Array.initialize` of 100,000 records, so collections fall between the writes
of the boxed results (plans/eco-span-03-jsarray.md, P0 and D2: the collector traces a boxed array
only up to its length). A lost or stale element changes a checksum.

Recorded from Elm on node.

-}

-- CHECK: bangs: (100000,434199147,Just "99999!")
-- CHECK: tagged: (100000,871512044,Just "1:54321")
-- CHECK: records: (100000,10000388890,Just "777")

import Array exposing (Array)


size : Int
size =
    100000


strings : Array String
strings =
    Array.initialize size String.fromInt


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
