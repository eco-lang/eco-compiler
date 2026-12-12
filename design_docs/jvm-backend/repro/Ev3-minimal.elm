module Ev3 exposing (main)

import Browser.Events as Ev


type Msg
    = M


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Ev.onVisibilityChange (\_ -> M)
        }
