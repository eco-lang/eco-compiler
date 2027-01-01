module A exposing (main)

import C
import D
import K
import Platform


main : Program Int () ()
main =
    Platform.worker
        { init = \n -> ( Debug.log "R" ( D.un (C.h n), D.un (C.h 7), K.fix (\r y -> if y < 2 then y else r (y - D.un (C.h 2))) n ) |> (\_ -> ()), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
