module BenchListInt exposing (main)

{-| A small benchmark for `jvm-box-census-programs.sh`, which counts the boxed numbers a program
allocates on the JVM. A `List Int` of 1,000,000 elements is mapped, filtered and summed repeatedly.
Each list cell has an `Int` head, which both the native runtime and the JVM's
(`eco.runtime.shape.ConsJ`) can hold raw, so it shows what numbers in list cells cost.
-}

import Html exposing (text)


{-| The number of elements in the list that each round maps.
-}
size : Int
size =
    1000000


{-| The number of turns `loop` takes.
-}
rounds : Int
rounds =
    120


{-| Returns the sum of the even numbers among `3 * x + r`, for `x` in `xs`.
-}
oneRound : Int -> List Int -> Int
oneRound r xs =
    xs
        |> List.map (\x -> x * 3 + r)
        |> List.filter (\x -> modBy 2 x == 0)
        |> List.foldl (+) 0


{-| Runs the rounds from `r` on, adding each round's sum to `acc` modulo a prime.
-}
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
