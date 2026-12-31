port module A exposing (main)

import Look
import Platform
import Use


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ Use.go n, Look.go n ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
