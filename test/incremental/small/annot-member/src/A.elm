port module A exposing (main)

import G
import Platform
import U
import V


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.fromInt (V.go n), String.fromInt (U.use G.f n), String.fromInt (U.use (G.mk n) n) ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
