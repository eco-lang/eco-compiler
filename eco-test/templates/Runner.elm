module Runner exposing (main)

{{ imports }}
import Eco.Test.Worker
import Test exposing (Test)
import Test.Indexed exposing (IndexedSuite)


plainTests : List Test
plainTests =
    [ {{ plain_tests }} ]


indexedSuites : List IndexedSuite
indexedSuites =
    [ {{ indexed_suites }} ]


main : Eco.Test.Worker.Program
main =
    Eco.Test.Worker.worker { plain = plainTests, indexed = indexedSuites }
