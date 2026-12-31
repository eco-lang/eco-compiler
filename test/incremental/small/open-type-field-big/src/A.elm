module A exposing (main)

import Platform
import B
import Pass
import T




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
    [ String.fromInt (B.all n)
    , String.fromInt (Pass.pick n (T.Id n) (T.Id (n + 1)) |> T.un)
    ]
