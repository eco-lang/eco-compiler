module A exposing (main)

import B
import Bytes
import Bytes.Decode as D
import Bytes.Encode as E
import Platform


bytes : Bytes.Bytes -> String
bytes b =
    D.decode (D.loop ( Bytes.width b, "" ) (\( k, s ) -> if k <= 0 then D.succeed (D.Done s) else D.map (\v -> D.Loop ( k - 1, s ++ " " ++ String.fromInt v )) D.unsignedInt8)) b |> Maybe.withDefault "?"


main : Program () String ()
main =
    Platform.worker
        { init = \_ -> ( Debug.log "out" (bytes (B.enc 20 [ E.unsignedInt8 1, E.unsignedInt8 2 ])), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
