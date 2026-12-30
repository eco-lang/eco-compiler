module Crashes exposing (suite)

{-| Tests that can end their worker or hang it. If the supervisor handled these badly, one bad test
would take the results of its neighbours with it. `run-supervisor-tests.py` checks that the
supervisor blames the right test, reports it, and goes on with the rest, with a new worker where the
old one is gone.

What happens depends on the target. `Debug.todo` ends a native worker; on JavaScript and the JVM it
throws, elm-explorations/test catches it, and the test fails in a worker that lives. The hanging
test never ends by itself: its worker has to be killed, at `--timeout` or when the run is
interrupted.

-}

import Expect
import Fixture
import Test exposing (Test, describe, test)


{-| Three passing tests with four others between them: a crash, a stack overflow, an ordinary
failure and a loop that never ends. The script picks single tests by parts of their names.
-}
suite : Test
suite =
    describe "Crashes"
        [ test "passes before" (\_ -> Expect.pass)
        , test "crash with Debug.todo" (\_ -> Debug.todo "boom in the test")
        , test "passes between" (\_ -> Expect.pass)
        , test "overflow the stack" (\_ -> Expect.equal 0 (Fixture.deep 100000000))
        , test "fails normally" (\_ -> Expect.equal 1 2)
        , test "hang forever" (\_ -> Expect.equal 0 (Fixture.spin 0))
        , test "passes after" (\_ -> Expect.pass)
        ]
