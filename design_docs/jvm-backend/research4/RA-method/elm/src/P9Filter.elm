module P9Filter exposing (main)

{-| RA pattern P9: a user-written `filter` applying a predicate with a Bool result, 1000 Ints. Calls:
ITER x 1000.
-}

import Html exposing (text)


keep : (Int -> Bool) -> List Int -> List Int
keep p xs =
    case xs of
        [] ->
            []

        x :: rest ->
            if p x then
                x :: keep p rest

            else
                keep p rest


loop : List Int -> Int -> Int -> Int
loop xs r acc =
    if r >= ITER then
        acc

    else
        loop xs (r + 1) (modBy 1000000007 (acc + List.length (keep (\x -> modBy 3 (x + r) == 0) xs)))


main =
    let
        _ =
            Debug.log "result" (loop (List.range 1 1000) 0 0)
    in
    text "done"
