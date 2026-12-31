module A exposing (main)

import B
import C
import E
import Platform


main : Program () Int ()
main =
    Platform.worker
        { init = \_ -> ( C.two 2 + E.three 3 + B.one 1, Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
