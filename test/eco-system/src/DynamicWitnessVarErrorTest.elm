module DynamicWitnessVarErrorTest exposing (main)

{-| `Dynamic.to` at a type with a type variable that nothing fixes must be a compile error in a
build that has run-time types. Different unfixed variables share one type id, so the check in `to`
could not tell such types apart.
-}

-- SKIP-JS: native compile-time check
-- COMPILE-ERROR: DYNAMIC TYPE, a witness of an unresolved type variable
-- CHECK: -- DYNAMIC TYPE -
-- CHECK: type variable that nothing fixes

import Dynamic
import System
import Task


{-| The rejected use: a list whose element type stays open, taken out of a Dynamic.
-}
recovered : Result Dynamic.Error (List a)
recovered =
    Dynamic.to (Dynamic.from [])


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\_ ->
            let
                _ =
                    Debug.log "length" (Result.map List.length recovered)
            in
            Task.succeed ()
        )
