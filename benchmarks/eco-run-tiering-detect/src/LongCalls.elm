module LongCalls exposing (main)

{-| A separator workload of the detector comparison
(plans/eco-run-tiering-06x5-counting-detector.md, W6a): few long calls. `loop` is one
tail-recursive function, compiled to a loop, that runs for about a second at `-O0`; `main` calls
it 8 times. A sampler sees it after a few milliseconds of CPU; an entry counter sees 8 calls.

    LongCalls [iterations per call]      default 150000000

-}

import Stream
import System
import Task


loop : Int -> Int -> Int -> Int
loop n i acc =
    if i >= n then
        acc

    else
        loop n (i + 1) (modBy 1000003 (acc * 31 + i))


{-| One call of `loop`, behind a branch on a runtime value.
-}
round : Int -> Int -> Int -> Int
round n r acc =
    if modBy 2 (r + acc) == 0 then
        loop n r acc

    else
        loop n (r + 1) (acc + 1)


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
