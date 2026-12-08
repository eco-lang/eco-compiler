port module PortDynamicEchoTest exposing (main)

{-| `Dynamic` values go out through a port and come back holding the same
values of the same types (plans/native-port-values.md: a Dynamic carries its
type id, which the host reads with `eco_value_dynamic` and builds with
`eco_begin_dynamic`). The harness echo feeds every `echoOut` payload back into
`echoIn`.

-}

-- SKIP-JS: Dynamic is native-only on ports; the JavaScript backend rejects it as a port payload
-- CHECK: PortDynamicEchoTest int: Ok 42
-- CHECK: PortDynamicEchoTest string as int: Err "wrong type"
-- CHECK: PortDynamicEchoTest string: Ok "hello"
-- CHECK: PortDynamicEchoTest record: Ok { x = 1.5 }

import Dynamic exposing (Dynamic)
import Platform


port echoOut : List Dynamic -> Cmd msg


port echoIn : (List Dynamic -> msg) -> Sub msg


type Msg
    = Got (List Dynamic)


asInt : Dynamic -> Result String Int
asInt d =
    Dynamic.to d |> Result.mapError (\_ -> "wrong type")


asString : Dynamic -> Result String String
asString d =
    Dynamic.to d |> Result.mapError (\_ -> "wrong type")


asRecord : Dynamic -> Result String { x : Float }
asRecord d =
    Dynamic.to d |> Result.mapError (\_ -> "wrong type")


main : Program () () Msg
main =
    Platform.worker
        { init = \_ -> ( (), echoOut [ Dynamic.from 42, Dynamic.from "hello", Dynamic.from { x = 1.5 } ] )
        , update =
            \(Got ds) model ->
                let
                    _ =
                        case ds of
                            [ a, b, c ] ->
                                let
                                    _ =
                                        Debug.log "PortDynamicEchoTest int" (asInt a)

                                    _ =
                                        Debug.log "PortDynamicEchoTest string as int" (asInt b)

                                    _ =
                                        Debug.log "PortDynamicEchoTest string" (asString b)
                                in
                                Debug.log "PortDynamicEchoTest record" (asRecord c)

                            _ ->
                                Debug.log "PortDynamicEchoTest wrong length" (Err "none")
                in
                ( model, Cmd.none )
        , subscriptions = \_ -> echoIn Got
        }
