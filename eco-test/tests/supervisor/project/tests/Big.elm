module Big exposing (big)

{-| A run long enough to disturb: `run-supervisor-tests.py` kills a worker in the middle of it, and
interrupts it, and checks what the supervisor does.
-}

import Expect
import Test
import Test.Indexed exposing (IndexedSuite)


{-| Ten million cheap tests, all of which pass. After a worker is killed, each of them must still
get a result.
-}
big : IndexedSuite
big =
    Test.Indexed.indexed "big" 10000000 (\i -> Test.test "ok" (\_ -> Expect.atLeast 0 i))
