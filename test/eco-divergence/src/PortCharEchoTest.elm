port module PortCharEchoTest exposing (main)

{-| A `Char` goes out through a port and comes back unchanged, including one
outside the Basic Multilingual Plane.

Native ports pass values in the heap's own layout (plans/native-port-values.md),
so they carry `Char`; Elm 0.19.1 and eco's JS target reject it (the
elm-compile-errors test PortProblemCharPayloadTest pins that). The harness echo
feeds every `echoOut` payload back into `echoIn`.

-}

-- DIVERGENCE: Elm 0.19.1 rejects a Char port payload with a PORT ERROR
-- CHECK: PortCharEchoTest got: 'a'
-- CHECK: PortCharEchoTest got: 'é'
-- CHECK: PortCharEchoTest got: '🙂'

import Platform


port echoOut : Char -> Cmd msg


port echoIn : (Char -> msg) -> Sub msg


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
