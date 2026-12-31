port module A exposing (main)

import B
import C
import D
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    [ B.b n, C.c n, D.d n ]


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
