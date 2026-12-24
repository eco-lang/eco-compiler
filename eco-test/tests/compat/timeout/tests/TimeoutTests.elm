module TimeoutTests exposing (suite)

{-| Checks that a test that never ends fails when its time is up, and that the tests beside it still
get their results. The project runs with `--timeout 2`, a limit of two seconds for each test.

elm-test-rs has no time limit and would never return, so this project runs under eco-test alone. The
exit code and counts it must give are in its `compat.json`.

-}

import Compat
import Expect
import Test exposing (Test, describe, test)


{-| Never returns when `n` is 0 or more. The argument of each further call is from 0 to 6, so it
never becomes negative, which would end the loop.
-}
spin : Int -> Int
spin n =
    if n < 0 then
        n

    else
        spin (modBy 7 (n + 1))


{-| A test that never ends between two passing ones.
-}
suite : Test
suite =
    describe "Timeout"
        [ test "before" (\_ -> Expect.equal 4 (Compat.double 2))
        , test "never ends" (\_ -> Expect.equal 0 (spin (Compat.double 1)))
        , test "after" (\_ -> Expect.equal 6 (Compat.factorial 3))
        ]
