module DeepRecursionRun exposing (main)

{-| A recursion that leaves one stack frame per level. test/eco-run/run-eco-run-tests.sh runs it on
eco-run at half the depth at which a native executable overflows, where it must print the right
value, and at twice that depth, where it must die by a signal.

`bottom` is first called at the deepest level, so under lazy lowering its code can be asked for when
the program's stack is at its fullest. The lowering itself runs on a compile thread, not on this
stack. The depth is the first guest argument, 1000 by default.

-}

import Stream
import System


{-| Returns a checksum of the numbers 1 to 1000 that starts from `k`.
-}
bottom : Int -> Int
bottom k =
    List.foldl (\x acc -> modBy 1000003 (acc * 31 + x)) k (List.range 1 1000)


{-| Returns a value computed through `n` nested calls. The recursive call is not a tail call.
-}
depth : Int -> Int
depth n =
    if n <= 0 then
        bottom 7

    else
        modBy 1000003 (n + 3 * depth (n - 1))


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            let
                n =
                    List.drop 1 env.args |> List.head |> Maybe.andThen String.toInt |> Maybe.withDefault 1000
            in
            Stream.logLine ("depth " ++ String.fromInt (depth n)) env.stdout
        )
