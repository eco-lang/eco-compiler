module DynamicWitnessVarErrorTest exposing (main)

{-| `Dynamic.to` at a type with a type variable nothing fixes is rejected: every such variable shares one
type id, so the check could not tell the types apart (plans/dynamic.md). Native only.

-}

-- SKIP-JS: native compile-time check
-- COMPILE-ERROR: DYNAMIC TYPE, a witness of an unresolved type variable
-- CHECK: -- DYNAMIC TYPE -
-- CHECK: type variable that nothing fixes

import Dynamic
import System
import Task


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
