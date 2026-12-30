port module A exposing (main)

import Cyc
import Aaa
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.fromInt (Cyc.depth (Cyc.build n) 0), String.fromInt (Aaa.go n 0) ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
