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
    [ String.fromInt (M0.f10 (\x -> x * n) n)
    , String.fromInt (M0.f11 ( n, 4 ) n)
    , String.fromInt (Tuple.first (M0.f12 n 3))
    , String.fromInt (Tuple.first (M1.f3 n 3))
    , String.fromInt (M1.f5 n)
    , String.fromInt (M2.f4 n)
    , String.fromInt (M2.f9 (\x -> x * n) n)
    , String.fromInt (M2.f13 (\x -> x * n) n)
    , String.fromInt (M4.f2 ( n, 4 ) n)
    , String.fromInt (M4.f6 [ n ])
    , String.fromInt (M5.f0 n)
    , String.fromInt (M5.f7 ( n, 4 ) n)
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
