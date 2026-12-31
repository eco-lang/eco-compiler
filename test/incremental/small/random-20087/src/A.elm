port module A exposing (main)

import M0
import M1
import M2
import Platform
import T0


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.fromInt (List.length (M0.f3 [ n ]))
    , String.fromInt (Tuple.first (M0.f6 n 3))
    , String.fromInt (M0.f8 n)
    , String.fromInt (M0.f9 ( n, 4 ) n)
    , String.fromInt M1.f2
    , String.fromInt (M2.f7 (\x -> x * n) n)
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
