module CrashRun exposing (main)

{-| A crash while a test is running. The third plain test, id 2, writes a `Debug.log` and then calls
`Debug.todo`.

A native worker dies. The slot, the small file in which a worker notes what it is doing, must then
name id 2 and the phase `running`, and the earlier results and the crashing test's partial log must
have been written out. On JavaScript and the JVM elm-explorations/test catches the crash, so it is
that test's failure, with its log, and the fourth test runs too.

-}

import Eco.Test.Worker
import Expect
import Test


main : Eco.Test.Worker.Program
main =
    Eco.Test.Worker.worker
        { plain =
            [ Test.test "one" (\_ -> Expect.pass)
            , Test.test "two" (\_ -> Expect.fail "two fails")
            , Test.test "three" (\_ -> Expect.equal 0 (Debug.log "before" 1 - Debug.todo "crash in three"))
            , Test.test "four" (\_ -> Expect.pass)
            ]
        , indexed = []
        }
