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
    [ String.fromInt (M0.f2 n)
    , String.fromInt (List.length (M1.f6 [ n ]))
    , String.fromInt (M1.f7 n)
    , String.fromInt (M1.f9 (\x -> x * n) n)
    , String.fromInt (M3.f0 n)
    , String.fromInt (M3.f8 (\x -> x * n) n)
    , String.fromInt (M5.f4 n)
    , String.fromInt (M5.f5 (\x -> x * n) n)
    , String.fromInt (M6.f13 ( n, 4 ) n)
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
