module Only exposing (main)

{-| A `Test.only` among the plain tests. The marked test must be the one test that runs: the plain
test that would fail is left out, and the indexed suite is announced as not queued.
-}

import Eco.Test.Worker
import Expect
import Test
import Test.Indexed


main : Eco.Test.Worker.Program
main =
    Eco.Test.Worker.worker
        { plain =
            [ Test.test "a" (\_ -> Expect.pass)
            , Test.only (Test.test "b" (\_ -> Expect.pass))
            , Test.test "c" (\_ -> Expect.fail "c is not only")
            ]
        , indexed = [ Test.Indexed.indexed "suite" 3 (\_ -> Test.test "t" (\_ -> Expect.pass)) ]
        }
