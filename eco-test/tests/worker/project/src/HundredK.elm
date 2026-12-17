module HundredK exposing (main)

{-| An indexed suite of 100000 cheap tests: the worker's memory must not grow with the count.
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
