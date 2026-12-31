port module A exposing (main)

import Platform
import X


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.fromInt (X.x n ( n, n + 1 )) ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
