module DebugLogTests exposing (suite)

{-| `Debug.log` in passing and failing tests, and in a top-level value that is evaluated as the tests load (a setup
log).
-}

import Compat
import Expect
import Test exposing (Test, describe, test)


setupValue : Int
setupValue =
    Debug.log "computed at the top level" (Compat.factorial 4)


suite : Test
suite =
    describe "DebugLog"
        [ test "logs, passes" (\_ -> Expect.equal 4 (Debug.log "in a passing test" (Compat.double 2)))
        , test "logs, fails" (\_ -> Expect.equal 5 (Debug.log "in a failing test" (Compat.double 2)))
        , test "logs a record and a list" (\_ -> Expect.equal 2 (List.length (Debug.log "values" [ { a = 1, b = "x" }, { a = 2, b = "y\n" } ])))
        , test "logs twice, fails" (\_ -> Expect.equal 0 (Debug.log "second" (Debug.log "first" 1)))
        , test "uses the top-level value" (\_ -> Expect.equal 24 setupValue)
        , test "logs nothing" (\_ -> Expect.pass)
        ]
