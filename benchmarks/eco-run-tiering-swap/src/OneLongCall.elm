module OneLongCall exposing (main)

{-| Shows what loop swapping gains: moving a loop that is already running from quickly compiled code
to optimized code.

The usual way to bring in optimized code is to redirect the calls made after it is ready. This
program leaves nothing to redirect. `loop` calls itself only in tail position, so it is compiled to
a loop, and `main` calls it once. Unless the running loop itself is swapped, it ends in the code it
started in, however early it was found to be worth optimizing.

The program's one argument is the number that `loop` counts up to. Without it, or if it is not an
integer, the number is 1200000000.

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


{-| A program that calls `loop` once, counting from 0, and prints `sum` and the result.
-}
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
