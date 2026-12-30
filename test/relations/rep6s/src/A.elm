port module A exposing (main)

import Bas
import Aaa
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.fromInt (Bas.go n), String.fromInt (Aaa.go n) ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
