module A exposing (main)

import B
import Platform


main : Program () String ()
main =
    Platform.worker
        { init = \_ -> ( B.show 1, Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
