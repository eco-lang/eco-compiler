module CrashBuild exposing (main)

{-| A crash while a test is being built, before it runs. The function that makes the tests of the
indexed suite calls `Debug.todo` for index 3, and the worker dies. The slot, the small file in which
a worker notes what it is doing, must then name test 3 and the phase `building`, and the results of
the three tests before it must have been written out.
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
