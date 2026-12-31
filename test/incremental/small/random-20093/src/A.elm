port module A exposing (main)

import M0
import M1
import M2
import M3
import M4
import M5
import Platform
import T0


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.concat (M5.f1 "a" [ "b" ])
    , String.fromInt (M5.f6 ( n, 4 ) n)
    , String.fromInt (M5.f7 ( n, 4 ) n)
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
