port module PortCharEchoTest exposing (main)

{-| A `Char` goes out through a port and comes back unchanged. The three sent are an ASCII one,
one outside ASCII and one outside the Basic Multilingual Plane, which does not fit in one 16-bit
unit.

On the typed path (native and JVM output) a port carries the Elm value itself, so a payload may be
a `Char`; ports compiled to JavaScript reject it. The test harness sends each `echoOut` payload
back into `echoIn`.

-}

-- DIVERGENCE: Elm 0.19.1 rejects a Char port payload with a PORT ERROR
-- CHECK: PortCharEchoTest got: 'a'
-- CHECK: PortCharEchoTest got: 'é'
-- CHECK: PortCharEchoTest got: '🙂'

import Platform


{-| Sends a `Char` to the harness, which sends it back on `echoIn`.
-}
port echoOut : Char -> Cmd msg


{-| Receives the characters sent on `echoOut`.
-}
port echoIn : (Char -> msg) -> Sub msg


{-| A character that has come back.
-}
type Msg
    = Got Char


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), Cmd.batch [ echoOut '🙂', echoOut 'é', echoOut 'a' ] )
        , update =
            \(Got c) model ->
                let
                    _ =
                        Debug.log "PortCharEchoTest got" c
                in
                ( model, Cmd.none )
        , subscriptions = \_ -> echoIn Got
        }
