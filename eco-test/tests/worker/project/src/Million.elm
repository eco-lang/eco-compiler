module Million exposing (main)

{-| An indexed suite of 1000000 cheap tests, the larger half of a pair with `HundredK`. The worker's
memory must not grow with the number of tests, so `run-worker-tests.py` compares the peak memory of
the two.
-}

import Eco.Test.Worker
import Expect
import Test
import Test.Indexed


main : Eco.Test.Worker.Program
main =
    Eco.Test.Worker.worker
        { plain = []
        , indexed = [ Test.Indexed.indexed "cheap" 1000000 (\i -> Test.test "ok" (\_ -> Expect.atLeast 0 i)) ]
        }
