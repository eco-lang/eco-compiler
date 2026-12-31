port module A exposing (main)

import M0
import M1
import M2
import M3
import M4
import M5
import M6
import Platform
import T0


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.fromInt M1.f2
    , String.fromInt (Tuple.first (M4.f1 n 3))
    , String.fromInt (M4.f4 (\x -> x * n) n)
    , String.fromInt (M5.f5 [ n ])
    , String.concat (M6.f3 "a" [ "b" ])
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
