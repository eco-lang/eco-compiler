module Main exposing (main)

import Alias
import Far
import Top


main : Program () Int ()
main =
    Platform.worker
        { init = \_ -> ( Top.result 1 + Alias.plain 2 + String.length (Far.alone "a"), Cmd.none )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
