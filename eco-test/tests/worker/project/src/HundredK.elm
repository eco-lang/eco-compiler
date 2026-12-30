module HundredK exposing (main)

{-| An indexed suite of 100000 cheap tests, the smaller half of a pair with `Million`. The worker's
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
        , indexed = [ Test.Indexed.indexed "cheap" 100000 (\i -> Test.test "ok" (\_ -> Expect.atLeast 0 i)) ]
        }
