module DupPlain exposing (main)

{-| Two plain tests with one name: the run is Invalid (DuplicatedName), as in elm-test.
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
