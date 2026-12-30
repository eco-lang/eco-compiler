module DupMixed exposing (main)

{-| Names that clash across the plain tests and the indexed suites: a plain test named like the
label of an index (`sq #1`), and two suites with one name. `Test.concat` compares only the plain
tests with each other, so the worker has to find these clashes itself. It must replace the whole run
by one failing test that names `sq #1`, `twice #0` and `twice #1`.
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
