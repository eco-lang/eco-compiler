module DupPlain exposing (main)

{-| Two plain tests with one name. As in elm-test, the whole run becomes one failing test that names
the clash. There are no indexed suites, so the clash is found by `Test.concat`, not by the worker.
-}

import Eco.Test.Worker
import Expect
import Test


main : Eco.Test.Worker.Program
main =
    Eco.Test.Worker.worker
        { plain = [ Test.test "same" (\_ -> Expect.pass), Test.test "same" (\_ -> Expect.pass) ]
        , indexed = []
        }
