module BenchDictInt exposing (main)

{-| RA-shapes micro-benchmark 3: a Dict Int Int built by insertion and then read back by
lookups, repeatedly. Every RBNode_elm_builtin is a constructor with an Int key and an Int value
next to boxed fields (color, children).
-}

import Dict exposing (Dict)
import Html exposing (text)


size : Int
size =
    200000


rounds : Int
rounds =
    36


key : Int -> Int
key i =
    modBy 1000003 (i * 7919)


build : Int -> Int -> Dict Int Int -> Dict Int Int
build i n d =
    if i >= n then
        d

    else
        build (i + 1) n (Dict.insert (key i) i d)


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
