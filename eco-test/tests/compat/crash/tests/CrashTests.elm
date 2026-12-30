module CrashTests exposing (suite)

{-| `Debug.todo` inside one test among passing ones. A crash must cost only the test it happens in:
the tests before and after it keep their results.

elm-test-rs reports the test as one that "threw an exception", and so does eco-test with JVM or
JavaScript workers. A native eco-test worker dies in it: the test is reported as crashed, and the
worker is replaced. `compare.py` counts each of these as a failure, and checks the number of crashes
that `compat.json` states for the target.

-}

import Compat
import Expect
import Test exposing (Test, describe, test)


{-| Crashes for a positive `n`, and returns `n` otherwise.
-}
boom : Int -> Int
boom n =
    if n > 0 then
        Debug.todo "boom in a test"

    else
        n


{-| One test that crashes, with one passing test before it and three after it.
-}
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
