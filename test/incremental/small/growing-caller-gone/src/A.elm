module A exposing (main)

import B
import C
import Platform


main : Program () Int ()
main =
    Platform.worker
        { init = \_ -> ( B.one 1 + C.two 2, Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
