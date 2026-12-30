port module NullableMaybePortTest exposing (main)

{-| A `Maybe { n : Int }` sent out through a port comes back unchanged through an incoming
port, for each of three sample values.

The program assumes a host that passes every value sent out on the `echoOut`
port straight back in on the `echoIn` port; without one, nothing after `init`
is logged. It sends the values in `values` one at a time, sending the next only
after the previous one has come back, logs each value received, logs
`"done"` after the last one, and then drops its subscription.

The values are `Just { n = 3 }`, `Nothing` and `Just { n = -7 }`.

-}

-- CHECK: NullableMaybePortTest got: Just { n = 3 }
-- CHECK: NullableMaybePortTest got: Nothing
-- CHECK: NullableMaybePortTest got: Just { n = -7 }
-- CHECK: NullableMaybePortTest: "done"

import Platform


{-| Sends a value to the host.
-}
port echoOut : Maybe { n : Int } -> Cmd msg


{-| Receives the values that the host sends back.
-}
port echoIn : (Maybe { n : Int } -> msg) -> Sub msg


{-| The values to send, in order.
-}
values : List (Maybe { n : Int })
values =
    [ Just { n = 3 }
    , Nothing
    , Just { n = -7 }
    ]


{-| The arrival of a value on `echoIn`.
-}
type Msg
    = Got (Maybe { n : Int })


{-| The values still to send after the one under way, and whether the last one has come back.
-}
type alias Model =
    { remaining : List (Maybe { n : Int }), done : Bool }


{-| Sends the first of `values`.
-}
init : () -> ( Model, Cmd Msg )
init _ =
    case values of
        first :: rest ->
            ( { remaining = rest, done = False }, echoOut first )

        [] ->
            ( { remaining = [], done = True }, Cmd.none )


{-| Logs the value received, then sends the next one, or logs `"done"` when there is none.
-}
update : Msg -> Model -> ( Model, Cmd Msg )
update (Got v) model =
    let
        _ =
            Debug.log "NullableMaybePortTest got" (v)
    in
    case model.remaining of
        next :: rest ->
            ( { model | remaining = rest }, echoOut next )

        [] ->
            let
                _ =
                    Debug.log "NullableMaybePortTest" "done"
            in
            ( { model | done = True }, Cmd.none )


{-| Listens on `echoIn` until the last value has come back.
-}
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
