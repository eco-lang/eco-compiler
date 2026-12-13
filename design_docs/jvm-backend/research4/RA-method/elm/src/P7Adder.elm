module P7Adder exposing (main)

{-| RA pattern P7: a curried function in a loop, `(adder i) j`. Calls: ITER x 100.
-}

import Html exposing (text)


adder : Int -> Int -> Int
adder i =
    \j -> i * 3 + j


inner : (Int -> Int -> Int) -> Int -> Int -> Int -> Int
inner f i j acc =
    if j >= 100 then
        acc

    else
        inner f i (j + 1) (acc + (f i) j)


loop : Int -> Int -> Int
loop i acc =
    if i >= ITER then
        acc

    else
        loop (i + 1) (modBy 1000000007 (inner adder i 0 acc))


main =
    let
        _ =
            Debug.log "result" (loop 0 0)
    in
    text "done"
