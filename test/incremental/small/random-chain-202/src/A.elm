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
    [ String.fromInt (M0.f3 (\x -> x * n) n)
    , String.fromInt (M3.f0 (\x -> x * n) n)
    , String.fromInt (Tuple.first (M3.f8 n 3))
    , String.fromInt (M3.f13 ( n, 4 ) n)
    , String.fromInt (List.length (M4.f9 [ n ]))
    , String.fromInt (Tuple.first (M5.f2 n 3))
    , String.fromInt (M5.f10 [ n ])
    , String.fromInt (M5.f15 (\x -> x * n) n)
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
