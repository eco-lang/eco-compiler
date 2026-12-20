module OneLongCall exposing (main)

{-| The one-call separator of the loop-swapping measurement
(plans/eco-run-tiering-08x5-loop-swapping.md, W7): `loop` is one tail-recursive function,
compiled to a loop, and `main` calls it once, for about 8 seconds at `-O0`. A tier-up redirects
calls made afterwards, and there is none: without loop swapping no detector can move this
program out of tier-0 code.

    OneLongCall [iterations]      default 1200000000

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


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            let
                n =
                    List.drop 1 env.args |> List.head |> Maybe.andThen String.toInt |> Maybe.withDefault 1200000000
            in
            Stream.logLine ("sum " ++ String.fromInt (loop n 0 7)) env.stdout
                |> Task.map (\_ -> ())
        )
