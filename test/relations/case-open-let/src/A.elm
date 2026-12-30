module A exposing (main)

import Far
import Look
import Platform


main : Program () Int ()
main =
    Platform.worker
        { init = \_ -> ( Look.look 9 0 + Far.size 4, Cmd.none )
        , update = \_ n -> ( n, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
