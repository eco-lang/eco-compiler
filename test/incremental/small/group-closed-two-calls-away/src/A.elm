module A exposing (main)

import C
import Platform


main : Program Int () ()
main =
    Platform.worker
        { init = \n -> ( Debug.log "R" (C.h n) |> (\_ -> ()), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
