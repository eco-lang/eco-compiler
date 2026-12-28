module BrowserEventsWorkerSubscriptionTest exposing (main)

{-| A worker whose subscriptions use `Browser.Events.onVisibilityChange` compiles, and ends with a
clear message when it runs, since there is no page natively.

`onVisibilityChange` starts with `let info = Elm.Kernel.Browser.visibilityInfo ()`. The kernel
function has no type of its own, so what `info` is follows only from its uses, `info.change` and
`info.hidden`. The compiler once did not look at them and crashed with "record expression whose type
is not an MRecord".

-}

-- DIVERGENCE: Elm 0.19.1 on node subscribes to an event that never comes and prints "update: 0" to "update: 2"
-- EXIT: 1
-- CHECK: Browser.Events.onVisibilityChange is not supported natively
-- CHECK-NOT: MONO_001

import Browser.Events as Ev
import Task


type Msg
    = Seen Ev.Visibility
    | Step


step : Cmd Msg
step =
    Task.perform (\_ -> Step) (Task.succeed ())


main : Program () Int Msg
main =
    Platform.worker
        { init = \_ -> ( 0, step )
        , update =
            \msg model ->
                case msg of
                    Seen visibility ->
                        ( Debug.log "seen" visibility |> (\_ -> model), Cmd.none )

                    Step ->
                        ( Debug.log "update" model + 1
                        , if model < 2 then
                            step

                          else
                            Cmd.none
                        )
        , subscriptions =
            \model ->
                if model < 2 then
                    Ev.onVisibilityChange Seen

                else
                    Sub.none
        }
