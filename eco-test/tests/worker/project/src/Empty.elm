module Empty exposing (main)

{-| No tests at all.
-}

import Eco.Test.Worker
import Test.Indexed


main : Eco.Test.Worker.Program
main =
    Eco.Test.Worker.worker { plain = [], indexed = [] }
