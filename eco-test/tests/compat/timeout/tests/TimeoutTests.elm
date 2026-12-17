module TimeoutTests exposing (suite)

{-| An endless loop in one test among passing ones, run with `--timeout 2`. elm-test-rs has no time limit and would
never return, so this project has eco-only expectations (the counts and exit code in compat.json).
-}

import Compat
import Expect
import Test exposing (Test, describe, test)


spin : Int -> Int
spin n =
    if n < 0 then
        n

    else
        spin (modBy 7 (n + 1))


suite : Test
suite =
    describe "Timeout"
        [ test "before" (\_ -> Expect.equal 4 (Compat.double 2))
        , test "never ends" (\_ -> Expect.equal 0 (spin (Compat.double 1)))
        , test "after" (\_ -> Expect.equal 6 (Compat.factorial 3))
        ]
