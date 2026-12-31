port module A exposing (main)

import N
import Platform


port out : String -> Cmd msg


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.fromFloat (toFloat n * N.a)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
