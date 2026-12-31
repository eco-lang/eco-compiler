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
    [ String.fromInt (M0.f0 [ n ])
    , String.fromInt (Tuple.first (M0.f11 n 3))
    , String.fromInt (M1.f4 (\x -> x * n) n)
    , String.fromInt (M1.f13 (\x -> x * n) n)
    , String.fromInt (Tuple.first (M2.f6 n 3))
    , String.fromInt (M3.f2 n)
    , String.fromInt (List.length (M3.f7 [ n ]))
    , String.fromInt (Tuple.first (M3.f10 n 3))
    , String.fromInt (Tuple.first (M5.f5 n 3))
    , String.fromInt (Tuple.first (M5.f8 n 3))
    , String.fromInt (List.length (M5.f12 [ n ]))
    , String.fromInt (M5.f14 (\x -> x * n) n)
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
