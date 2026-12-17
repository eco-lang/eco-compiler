module EmptyDescribeTests exposing (suite)

import Expect
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "Has an empty group"
        [ test "fine" (\_ -> Expect.pass)
        , describe "empty" []
        ]
