module Empty exposing (main)

{-| A program with no tests at all. The worker must announce 0 tests and exit normally, where an
empty `Test.concat` would give a failing test.
-}

import Eco.Test.Worker
import Test.Indexed


main : Eco.Test.Worker.Program
main =
    Eco.Test.Worker.worker { plain = [], indexed = [] }
