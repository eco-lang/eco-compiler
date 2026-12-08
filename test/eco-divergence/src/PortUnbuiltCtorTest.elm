port module PortUnbuiltCtorTest exposing (main)

{-| A value arriving on an incoming port may use a constructor that the program's
own code never builds; a `case` on it must still find it.

`Reset` appears only in a pattern, never in an expression, so the compiler sees
no construction of it; the host builds it (plans/native-port-values.md: port
types are roots of every representation decision, and `knownCtorCase` folds only
constructors it sees built). The program sends JSON describing commands on
`echoOut`; the harness echo turns each into a value of `echoIn`'s type, a
`Command`, through the JSON a JS host would see (`{"$": "Reset"}`), since the two
ports' types differ.

-}

-- DIVERGENCE: Elm 0.19.1 rejects a custom-type port payload with a PORT ERROR
-- CHECK: PortUnbuiltCtorTest got: "Start 3"
-- CHECK: PortUnbuiltCtorTest got: "reset"
-- CHECK: PortUnbuiltCtorTest got: "Stop"

import Json.Encode as Encode
import Platform


type Command
    = Start Int
    | Stop
    | Reset


port echoOut : Encode.Value -> Cmd msg


port echoIn : (Command -> msg) -> Sub msg


ctor : String -> List Encode.Value -> Encode.Value
ctor name args =
    Encode.object [ ( "$", Encode.string name ), ( "a", Encode.list identity args ) ]


type Msg
    = Got Command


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
