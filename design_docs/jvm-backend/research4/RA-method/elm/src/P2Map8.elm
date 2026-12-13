module P2Map8 exposing (main)

{-| RA pattern P1: a user-written HOF over a `List Int` applying `f : Int -> Int` (a lambda capturing an
Int), eight closure classes reaching the site (POLL 8, P2). Calls: ITER rounds x 1000 elements.
-}

import Html exposing (text)


mapI : (Int -> Int) -> List Int -> List Int
mapI f xs =
    case xs of
        [] ->
            []

        x :: rest ->
            f x :: mapI f rest


sumI : List Int -> Int -> Int
sumI xs acc =
    case xs of
        [] ->
            acc

        x :: rest ->
            sumI rest (acc + x)


loop : Int -> List Int -> Int -> Int
loop r xs acc =
    if r >= ITER then
        acc

    else
        loop (r + 1) xs (modBy 1000000007 (acc + sumI (mapI (pick r) xs) 0))


main =
    let
        _ =
            Debug.log "result" (loop 0 (List.range 1 1000) 0)
    in
    text "done"


pick : Int -> (Int -> Int)
pick r =
    case modBy 8 r of
        0 ->
            \x -> x + r

        1 ->
            \x -> x - r

        2 ->
            \x -> x * 2 + r

        3 ->
            \x -> x * 3 - r

        4 ->
            \x -> x + 2 * r

        5 ->
            \x -> x - 2 * r

        6 ->
            \x -> x * 5 + r

        _ ->
            \x -> x * 7 - r
