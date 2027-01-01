port module A exposing (main)

import B1
import M
import Platform


port out : Int -> Cmd msg


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (B1.f n + M.run n) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
