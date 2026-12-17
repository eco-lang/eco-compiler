module CacheEdit exposing (main)

{-| The object cache's edit-reuse program (plans/eco-run-jit-13-warm-start-cache.md, test
`edit-reuse`): run-eco-run-tests.sh builds it as is and with `scale`'s literal changed, so exactly
one unit's content changes. The guest's arguments reach both functions, so no stage can fold the
calls to a constant.
-}

import Stream
import System


scale : Int -> Int
scale n =
    n * 37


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
