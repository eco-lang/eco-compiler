module Big exposing (big)

{-| Ten million cheap tests, for killing workers mid-range and interrupting a long run.
-}

import Expect
import Test
import Test.Indexed exposing (IndexedSuite)


big : IndexedSuite
big =
    Test.Indexed.indexed "big" 10000000 (\i -> Test.test "ok" (\_ -> Expect.atLeast 0 i))
