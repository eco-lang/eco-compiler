module CrashBuild exposing (main)

{-| Building test 3 of the suite crashes (Debug.todo): the worker dies with the slot naming id 3, building.
-}

import Eco.Test.Worker
import Expect
import Test
import Test.Indexed


main : Eco.Test.Worker.Program
main =
    Eco.Test.Worker.worker
        { plain = []
        , indexed =
            [ Test.Indexed.indexed "builds" 6
                (\i ->
                    if i == 3 then
                        Debug.todo "cannot build test 3"

                    else
                        Test.test "ok" (\_ -> Expect.pass)
                )
            ]
        }
