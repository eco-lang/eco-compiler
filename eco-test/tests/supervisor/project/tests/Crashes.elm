module Crashes exposing (suite)

{-| Tests that end their worker: the supervisor must blame, report and replace (plan 11).
-}

import Expect
import Fixture
import Test exposing (Test, describe, test)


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
