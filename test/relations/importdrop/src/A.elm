port module A exposing (main)

import C
import G
import Platform


port out : String -> Cmd msg


results : Int -> List String
results n =
    List.map String.fromInt (C.c (G.count n [ 1, 2 ]) [ 1, 2, n ])


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.join "," (results n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
