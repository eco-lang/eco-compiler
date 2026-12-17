module DupMixed exposing (main)

{-| A plain test named like an indexed suite's label ("sq #1"), and two suites with one name: duplicates across
the plain tests and the suites, which only the worker can see.
-}

import Eco.Test.Worker
import Expect
import Test
import Test.Indexed


main : Eco.Test.Worker.Program
main =
    Eco.Test.Worker.worker
        { plain = [ Test.test "sq #1" (\_ -> Expect.pass), Test.test "fine" (\_ -> Expect.pass) ]
        , indexed =
            [ Test.Indexed.indexed "sq" 3 (\_ -> Test.test "t" (\_ -> Expect.pass))
            , Test.Indexed.indexed "twice" 2 (\_ -> Test.test "t" (\_ -> Expect.pass))
            , Test.Indexed.indexed "twice" 2 (\_ -> Test.test "t" (\_ -> Expect.pass))
            ]
        }
