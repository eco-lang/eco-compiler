port module A exposing (main)

import D
import Platform
import Tuple


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.fromInt (Tuple.first (D.d n 4)) ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
