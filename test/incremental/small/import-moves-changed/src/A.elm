module A exposing (main)

import Platform
import Lib
import P
import Q




main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "R" (String.join "|" (results 3))
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }


results : Int -> List String
results n =
    [ String.fromInt (Lib.apply P.f Q.f n + P.g n)
    ]
