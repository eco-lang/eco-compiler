module DynamicWitnessCmdErrorTest exposing (main)

{-| `Dynamic.to` at a record holding a `Cmd` must be a compile error in a build that has run-time
types. The declaration of `Cmd` shows no function, but its values hold functions, so it has to be
rejected as a function type is.
-}

-- SKIP-JS: native compile-time check
-- COMPILE-ERROR: DYNAMIC TYPE, a witness of a type holding a Cmd
-- CHECK: -- DYNAMIC TYPE -
-- CHECK: whose values hold functions

import Dynamic
import System
import Task


{-| The rejected use: a record with a `Cmd` in it, taken out of a Dynamic.
-}
recovered : Result Dynamic.Error { cmd : Cmd (), n : Int }
recovered =
    Dynamic.to (Dynamic.from { cmd = Cmd.none, n = 1 })


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram
        (\_ ->
            let
                _ =
                    Debug.log "n" (Result.map .n recovered)
            in
            Task.succeed ()
        )
