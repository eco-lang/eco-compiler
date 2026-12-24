module DynamicWitnessFunctionErrorTest exposing (main)

{-| `Dynamic.to` at a function type must be a compile error in a build that has run-time types.
`from` accepts a function, but type ids do not record which functions a value can be, so taking one
out could bring a function to a call that was compiled for a known set without it. The JavaScript
backend has no such check and compiles the program.
-}

-- SKIP-JS: native compile-time check
-- COMPILE-ERROR: DYNAMIC TYPE, a witness of a function type
-- CHECK: -- DYNAMIC TYPE -
-- CHECK: contains the function type

import Dynamic
import System
import Task


{-| The rejected use: a function taken out of a Dynamic.
-}
recovered : Result Dynamic.Error (Int -> Int)
recovered =
    Dynamic.to (Dynamic.from (\x -> x + 1))


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\_ ->
            let
                _ =
                    Debug.log "applied" (Result.map (\f -> f 1) recovered)
            in
            Task.succeed ()
        )
