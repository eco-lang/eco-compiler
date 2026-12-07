module DynamicWitnessFunctionErrorTest exposing (main)

{-| `Dynamic.to` at a function type is rejected after monomorphization (plans/dynamic.md): a Dynamic may
hold a function (`from` accepts it), but recovering one would hand the program a closure the lambda-set
solver never saw. Native only: the JavaScript backend compiles it.

-}

-- SKIP-JS: native compile-time check
-- COMPILE-ERROR: DYNAMIC TYPE, a witness of a function type
-- CHECK: -- DYNAMIC TYPE -
-- CHECK: contains the function type

import Dynamic
import System
import Task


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
