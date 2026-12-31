port module A exposing (main)

import Platform
import U


port out : String -> Cmd msg


main : Program Int Int ()
main =
    Platform.worker
        { init = \n -> ( n, out (String.fromInt (U.go n)) )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
