module LongCalls exposing (main)

{-| Separates two ways for a runtime to find the function that is worth optimizing: sampling what is
running, and counting how often each function is entered.

The program makes few calls, and each one is long. `loop` calls itself only in tail position, so it
is compiled to a loop and entered once per call from `round`. `main` makes 8 such calls. A sampler
can find `loop` during the first of them, while an entry counter has seen only 8 entries by the end.

The program's one argument is the number that each call of `loop` counts up to. Without it, or if it
is not an integer, the number is 150000000.

-}

import Stream
import System
import Task


{-| Folds the numbers from `i` up to, but not including, `n` into `acc`, modulo 1000003. Returns
`acc` unchanged when `i` is not below `n`.
-}
loop : Int -> Int -> Int -> Int
loop n i acc =
    if i >= n then
        acc

    else
        loop n (i + 1) (modBy 1000003 (acc * 31 + i))


{-| Calls `loop` once, up to `n`. The parity of `r + acc` decides whether it starts from `r` and
`acc` or from one more than each.
-}
round : Int -> Int -> Int -> Int
round n r acc =
    if modBy 2 (r + acc) == 0 then
        loop n r acc

    else
        loop n (r + 1) (acc + 1)


{-| A program that makes the 8 calls, each given the result of the one before, and prints `sum` and
the last result.
-}
main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            let
                n =
                    List.drop 1 env.args |> List.head |> Maybe.andThen String.toInt |> Maybe.withDefault 150000000

                total =
                    List.foldl (round n) 7 (List.range 1 8)
            in
            Stream.logLine ("sum " ++ String.fromInt total) env.stdout
                |> Task.map (\_ -> ())
        )
