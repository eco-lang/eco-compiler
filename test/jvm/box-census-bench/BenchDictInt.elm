module BenchDictInt exposing (main)

{-| A small benchmark for `jvm-box-census-programs.sh`, which counts the boxed numbers a program
allocates on the JVM. A `Dict Int Int` is built by insertion and then read back by lookups,
repeatedly. Each of its nodes is a constructor with an `Int` key and an `Int` value next to boxed
fields (the color and the children), so it shows what numbers in constructor fields cost.
-}

import Dict exposing (Dict)
import Html exposing (text)


{-| The number of insertions in the first round. Each later round makes one more than the last.
-}
size : Int
size =
    200000


{-| The number of turns `loop` takes.
-}
rounds : Int
rounds =
    36


{-| Returns the key for index `i`: a multiple of `i` modulo a prime, so that keys are not inserted
in order.
-}
key : Int -> Int
key i =
    modBy 1000003 (i * 7919)


{-| Inserts the keys of the indices from `i` up to `n`, excluding `n`, each with its index as the
value.
-}
build : Int -> Int -> Dict Int Int -> Dict Int Int
build i n d =
    if i >= n then
        d

    else
        build (i + 1) n (Dict.insert (key i) i d)


{-| Adds to `acc` the values of the keys of the indices from `i` up to `n`, excluding `n`, and takes
1 off for a key that is missing.
-}
lookups : Int -> Int -> Dict Int Int -> Int -> Int
lookups i n d acc =
    if i >= n then
        acc

    else
        case Dict.get (key i) d of
            Just v ->
                lookups (i + 1) n d (acc + v)

            Nothing ->
                lookups (i + 1) n d (acc - 1)


{-| Runs the rounds from `r` on, each building a new `Dict` and reading it back.
-}
loop : Int -> Int -> Int
loop r acc =
    if r >= rounds then
        acc

    else
        let
            d =
                build 0 (size + r) Dict.empty
        in
        loop (r + 1) (modBy 1000000007 (acc + lookups 0 (size + r) d 0 + Dict.size d))


main =
    let
        _ =
            Debug.log "result" (loop 0 0)
    in
    text "done"
