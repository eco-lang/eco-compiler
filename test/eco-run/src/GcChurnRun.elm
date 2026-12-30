module GcChurnRun exposing (main)

{-| Allocation that keeps little alive, for the tests that eco-run survives garbage collections
while JIT-compiled frames are on the stack. test/eco-run/run-eco-run-tests.sh runs it with the small
nursery of test/eco-run/small-nursery.json, where collections are frequent, and compares the printed
total. The tiering tests run it too, as a program with hot loops.
-}

import Stream
import System


{-| Adds the fields of 10,000 freshly built records, which depend on the round `r`, to the sum `s`.
-}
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
