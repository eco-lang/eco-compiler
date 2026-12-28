port module PortEchoUnusedNumberFunctionTest exposing (main)

{-| `PortEchoStringTest` with a function `aa : number -> number` that nothing calls.

The name of `aa` comes first in the program, so its type variable, a `number`, is the first one that
the compiler numbers. The compiler also needs a type variable that stands for "any boxed value", such
as the payload of a port, and that must not be the same one: the payload would be taken for an
unboxed `Int`, and the program would crash or log wrong values.

Like that test, it assumes a host that passes every value sent out on the `echoOut` port straight back
in on the `echoIn` port.

-}

-- CHECK: PortEchoUnusedNumberFunctionTest got: []
-- CHECK: PortEchoUnusedNumberFunctionTest got: [104,101,108,108,111]
-- CHECK: PortEchoUnusedNumberFunctionTest got: [113,117,111,116,101,32,34,32,98,97,99,107,92,115,108,97,115,104]
-- CHECK: PortEchoUnusedNumberFunctionTest got: [108,105,110,101,10,98,114,101,97,107,9,116,97,98]
-- CHECK: PortEchoUnusedNumberFunctionTest got: [99,97,102,233,32,128512]
-- CHECK: PortEchoUnusedNumberFunctionTest got: [110,117,108,0,105,110,115,105,100,101]
-- CHECK: PortEchoUnusedNumberFunctionTest: "done"

import Platform


port echoOut : String -> Cmd msg


port echoIn : (String -> msg) -> Sub msg


aa : number -> number
aa x =
    x + 1


values : List (String)
values =
    [ ""
    , "hello"
    , "quote \" back\\slash"
    , "line\nbreak\ttab"
    , "caf\u{00E9} \u{1F600}"
    , "nul\u{0000}inside"
    ]


type Msg
    = Got (String)


type alias Model =
    { remaining : List (String), done : Bool }


init : () -> ( Model, Cmd Msg )
init _ =
    case values of
        first :: rest ->
            ( { remaining = rest, done = False }, echoOut first )

        [] ->
            ( { remaining = [], done = True }, Cmd.none )


update : Msg -> Model -> ( Model, Cmd Msg )
update (Got v) model =
    let
        _ =
            Debug.log "PortEchoUnusedNumberFunctionTest got" (List.map Char.toCode (String.toList v))
    in
    case model.remaining of
        next :: rest ->
            ( { model | remaining = rest }, echoOut next )

        [] ->
            let
                _ =
                    Debug.log "PortEchoUnusedNumberFunctionTest" "done"
            in
            ( { model | done = True }, Cmd.none )


subscriptions : Model -> Sub Msg
subscriptions model =
    if model.done then
        Sub.none

    else
        echoIn Got


main : Program () Model Msg
main =
    Platform.worker
        { init = init
        , update = update
        , subscriptions = subscriptions
        }
