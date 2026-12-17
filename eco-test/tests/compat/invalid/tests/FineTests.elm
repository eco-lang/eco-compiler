module FineTests exposing (suite)

import Expect
import Test exposing (Test, test)


suite : Test
suite =
    test "a valid test beside the invalid ones" (\_ -> Expect.pass)
