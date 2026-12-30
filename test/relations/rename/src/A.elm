port module A exposing (main)

import B
import C
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    List.map String.fromInt (B.b n (C.c n [ 1, 2, n ]))


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
