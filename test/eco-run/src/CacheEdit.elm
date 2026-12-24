module CacheEdit exposing (main)

{-| A program for the tests of eco-run's object cache. test/eco-run/run-eco-run-tests.sh compiles it
as it is and again with the literal in `scale` changed, by a `sed` that matches that line exactly.
The edit is meant to change the content of one compiled unit and leave the others as they are.
The number of arguments reaches both functions, so that no stage can fold the calls to a constant.
-}

import Stream
import System


{-| The function whose literal the script changes.
-}
scale : Int -> Int
scale n =
    n * 37


{-| A second function, which the edit leaves as it is.
-}
offset : Int -> Int
offset n =
    n + 1000


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\env ->
            let
                args =
                    List.drop 1 env.args
            in
            Stream.logLine (String.fromInt (scale (List.length args + 5)) ++ " " ++ String.fromInt (offset (List.length args))) env.stdout
        )
