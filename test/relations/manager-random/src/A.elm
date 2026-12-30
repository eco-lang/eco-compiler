port module A exposing (main)

import Far
import Look
import Platform
import Random


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ Look.run n, String.fromInt (Far.go n 0) ]


main : Program Int Int (Maybe String)
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
