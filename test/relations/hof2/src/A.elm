port module A exposing (main)

import Mmm
import Zzz
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.fromInt (Mmm.go n)
    , String.fromInt (Zzz.go n)
    ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
