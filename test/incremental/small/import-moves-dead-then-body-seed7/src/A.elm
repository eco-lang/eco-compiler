module A exposing (main)

import Platform
import Lib
import P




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
    [ String.fromInt (Lib.twice P.f n)
    ]
