module FineTests exposing (suite)

{-| Checks that the invalid groups in the other modules of this project do not stop a valid test
from running.
-}

import Expect
import Test exposing (Test, test)


{-| One passing test, outside any group.
-}
suite : Test
suite =
    test "a valid test beside the invalid ones" (\_ -> Expect.pass)
