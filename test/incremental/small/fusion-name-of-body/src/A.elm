module A exposing (main)

import B
import Bytes.Encode as E
import Platform


main : Program () String ()
main =
    Platform.worker
        { init = \_ -> ( B.show 20 [ E.unsignedInt8 1, E.unsignedInt8 2 ], Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
