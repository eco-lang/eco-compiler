module DeepRecursionRun exposing (main)

{-| `depth` is not a tail call. `bottom` is called only at the bottom of the recursion, so under
the lazy engine its unit is normally lowered while about n frames of `depth` are on the stack
(M33d: the lowering runs on a compile thread, not on this stack). The depth is the first guest
argument (default 1000). plans/eco-run-jit-07-host-binary.md.
-}

import Stream
import System


bottom : Int -> Int
bottom k =
    List.foldl (\x acc -> modBy 1000003 (acc * 31 + x)) k (List.range 1 1000)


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
