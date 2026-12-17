module CrashRun exposing (main)

{-| The third plain test crashes while running, after logging: the worker dies with the slot naming id 2,
running, and the partial log flushed.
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
