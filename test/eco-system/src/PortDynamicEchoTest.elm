port module PortDynamicEchoTest exposing (main)

{-| Checks that `Dynamic` values sent out through a port come back holding the same values of the
same types. On a port a Dynamic carries the id of its type, which a native host reads with
`eco_value_dynamic` and writes with `eco_begin_dynamic`. If the id were lost, a value could not be
read back, or could be read at the wrong type.

The test harness feeds every payload of `echoOut` back into `echoIn`. The program sends an Int, a
String and a record, reads each back at its own type, and checks that reading the String as an Int
fails.

-}

-- SKIP-JS: Dynamic is native-only on ports; the JavaScript backend rejects it as a port payload
-- CHECK: PortDynamicEchoTest int: Ok 42
-- CHECK: PortDynamicEchoTest string as int: Err "wrong type"
-- CHECK: PortDynamicEchoTest string: Ok "hello"
-- CHECK: PortDynamicEchoTest record: Ok { x = 1.5 }

import Dynamic exposing (Dynamic)
import Platform


{-| Sends the values to the harness.
-}
port echoOut : List Dynamic -> Cmd msg


{-| Receives the values the harness sends back.
-}
port echoIn : (List Dynamic -> msg) -> Sub msg


{-| The values that came back.
-}
type Msg
    = Got (List Dynamic)


{-| Reads a Dynamic as an Int.
-}
asInt : Dynamic -> Result String Int
asInt d =
    Dynamic.to d |> Result.mapError (\_ -> "wrong type")


{-| Reads a Dynamic as a String.
-}
asString : Dynamic -> Result String String
asString d =
    Dynamic.to d |> Result.mapError (\_ -> "wrong type")


{-| Reads a Dynamic as a record with a Float field.
-}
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
