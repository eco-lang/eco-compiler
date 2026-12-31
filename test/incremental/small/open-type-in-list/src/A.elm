module A exposing (main)

import Platform
import Use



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
    [ String.fromInt (Use.use n)
    , String.fromInt (Use.use2 n)
    ]
