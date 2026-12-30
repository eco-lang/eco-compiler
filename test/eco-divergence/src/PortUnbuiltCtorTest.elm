port module PortUnbuiltCtorTest exposing (main)

{-| A value arriving on a port may use a constructor that the program itself never builds. Here
the constructors of `Command` appear only in patterns. A compiler that took the constructors it
sees built for all there are could drop a branch that an arriving value needs.
The intent is that a pass that chooses how values are represented, or folds a `case`, treats the
types of ports as built by the host.

The program sends JSON on `echoOut`, and the test harness sends each payload back into `echoIn`.
The two ports have different types, so the harness converts the JSON into a `Command`. The CHECK
lines fix the description of a value of each constructor.

-}

-- DIVERGENCE: Elm 0.19.1 rejects a custom-type port payload with a PORT ERROR
-- CHECK: PortUnbuiltCtorTest got: "Start 3"
-- CHECK: PortUnbuiltCtorTest got: "reset"
-- CHECK: PortUnbuiltCtorTest got: "Stop"

import Json.Encode as Encode
import Platform


{-| The incoming payload type. The program builds none of its constructors.
-}
type Command
    = Start Int
    | Stop
    | Reset


{-| Sends the JSON of a command to the harness.
-}
port echoOut : Encode.Value -> Cmd msg


{-| Receives the commands the harness makes from that JSON.
-}
port echoIn : (Command -> msg) -> Sub msg


{-| Returns the JSON for a constructor with this name and these arguments, in the form the harness
reads.
-}
ctor : String -> List Encode.Value -> Encode.Value
ctor name args =
    Encode.object [ ( "$", Encode.string name ), ( "a", Encode.list identity args ) ]


{-| A command that has arrived.
-}
type Msg
    = Got Command


{-| Returns a text that names the constructor. `Reset` comes out in lower case.
-}
describe : Command -> String
describe command =
    case command of
        Reset ->
            "reset"

        Start n ->
            "Start " ++ String.fromInt n

        Stop ->
            "Stop"


main : Program () () Msg
main =
    Platform.worker
        { init =
            \_ ->
                ( ()
                , Cmd.batch
                    [ echoOut (ctor "Stop" [])
                    , echoOut (ctor "Reset" [])
                    , echoOut (ctor "Start" [ Encode.int 3 ])
                    ]
                )
        , update =
            \(Got c) model ->
                let
                    _ =
                        Debug.log "PortUnbuiltCtorTest got" (describe c)
                in
                ( model, Cmd.none )
        , subscriptions = \_ -> echoIn Got
        }
