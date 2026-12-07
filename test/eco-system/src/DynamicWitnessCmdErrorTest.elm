module DynamicWitnessCmdErrorTest exposing (main)

{-| `Dynamic.to` at a record holding a `Cmd` is rejected: a `Cmd`'s values hold functions its declaration
doesn't show (`Visibility.functionBearingTypes`, plans/dynamic.md). Native only.

-}

-- SKIP-JS: native compile-time check
-- COMPILE-ERROR: DYNAMIC TYPE, a witness of a type holding a Cmd
-- CHECK: -- DYNAMIC TYPE -
-- CHECK: whose values hold functions

import Dynamic
import System
import Task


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
