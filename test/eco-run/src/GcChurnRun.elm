module GcChurnRun exposing (main)

{-| Allocates many short-lived records, so a small nursery collects often
(plans/eco-run-jit-07-host-binary.md).
-}

import Stream
import System


churnRound : Int -> Int -> Int
churnRound r s =
    List.range 1 10000
        |> List.map (\i -> { a = i, b = i * r })
        |> List.foldl (\x acc -> modBy 1000000007 (acc + x.a + x.b)) s


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            Stream.logLine ("total " ++ String.fromInt (List.foldl churnRound 0 (List.range 1 200))) env.stdout
        )
