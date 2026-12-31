port module A exposing (main)

import D
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ String.fromInt (List.sum (D.d n [ 1, 2, n ])) ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
