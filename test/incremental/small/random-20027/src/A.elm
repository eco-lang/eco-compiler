port module A exposing (main)

import M0
import M1
import M2
import M3
import Platform
import T0


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.fromInt (M1.f2 n)
    , String.fromInt (List.length (M1.f3 [ n ]))
    , (\(T0.Box a _) -> String.fromInt a) (M2.f4 n 2)
    , String.fromInt (M2.f5 n)
    , String.fromInt (M3.f0 (\x -> x * n) n)
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
