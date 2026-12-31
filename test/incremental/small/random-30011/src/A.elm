port module A exposing (main)

import M0
import M1
import M2
import M3
import M4
import Platform
import T0


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.fromInt (M0.f1 (\x -> x * n) n)
    , String.fromInt (Tuple.first (M0.f6 n 3))
    , String.fromInt (M0.f7 n)
    , String.fromInt (M0.f14 n)
    , String.fromInt (Tuple.first (M1.f2 n 3))
    , String.concat (M1.f5 "a" [ "b" ])
    , String.fromInt (M1.f9 n)
    , String.fromInt (List.length (M1.f12 [ n ]))
    , String.fromInt (Tuple.first (M2.f0 n 3))
    , (\(T0.Box a _) -> String.fromInt a) (M2.f4 n 2)
    , String.fromInt (Tuple.first (M2.f8 n 3))
    , String.fromInt M2.f10
    , String.concat (M3.f3 "a" [ "b" ])
    , (\(T0.Box a _) -> String.fromInt a) (M4.f13 n 2)
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
