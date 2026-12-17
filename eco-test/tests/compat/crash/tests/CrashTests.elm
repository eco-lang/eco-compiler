module CrashTests exposing (suite)

{-| `Debug.todo` inside one test among passing ones. elm-test-rs reports it as a test that "threw an exception";
a native eco-test worker dies in it, the test is reported as crashed, and the worker is replaced.
-}

import Compat
import Expect
import Test exposing (Test, describe, test)


boom : Int -> Int
boom n =
    if n > 0 then
        Debug.todo "boom in a test"

    else
        n


suite : Test
suite =
    describe "Crash"
        [ test "before" (\_ -> Expect.equal 4 (Compat.double 2))
        , test "crashes" (\_ -> Expect.equal 0 (boom (Compat.double 1)))
        , test "after" (\_ -> Expect.equal 6 (Compat.factorial 3))
        , describe "more after"
            [ test "one" (\_ -> Expect.pass)
            , test "two" (\_ -> Expect.equal 2 (Compat.double 1))
            ]
        ]
