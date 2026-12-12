module BenchListInt exposing (main)

{-| RA-shapes micro-benchmark 2: a List Int of 1,000,000 elements mapped, filtered and
summed repeatedly. Every cons cell holds an Int head (kind 1 natively, a Long on the JVM today).
-}

import Html exposing (text)


size : Int
size =
    1000000


rounds : Int
rounds =
    120


oneRound : Int -> List Int -> Int
oneRound r xs =
    xs
        |> List.map (\x -> x * 3 + r)
        |> List.filter (\x -> modBy 2 x == 0)
        |> List.foldl (+) 0


loop : Int -> List Int -> Int -> Int
loop r xs acc =
    if r >= rounds then
        acc

    else
        loop (r + 1) xs (modBy 1000000007 (acc + oneRound r xs))


main =
    let
        xs =
            List.range 1 size

        _ =
            Debug.log "result" (loop 0 xs 0)
    in
    text "done"
