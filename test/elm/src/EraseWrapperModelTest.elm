module EraseWrapperModelTest exposing (main)

{-| A `Platform.worker` whose model is a wrapper of a `Float`, `type Model = Model
Float`, must keep its model intact across the platform boundary.

`Compiler.MonoOpt.EraseWrappers` can represent such a wrapper as its field. The
model is then a raw Float in the pairs that `init` and `update` return, and the
runtime must keep it as one and hand it back to `update` as one. The type variable
through which `Platform.worker` sees the model does not prevent this, because the
kernel only moves the model.

`init` starts at 1.5 and asks for two `Add` messages through `Task.perform`, which
the platform delivers last first. `update` adds each to the model and logs it. The
program checks the values, that the model prints as `Model ...`, and that no
number is boxed on the way.

-}

-- BOXES: 0
-- CHECK: model: Model 1.5
-- CHECK: model: Model 3.5
-- CHECK: model: Model 6.5

import Platform
import Task


{-| The wrapper under test.
-}
type Model
    = Model Float


{-| The one message, which carries the amount to add.
-}
type Msg
    = Add Float


{-| Logs the first model and asks for `Add 3` and `Add 2`, in that order.
-}
init : () -> ( Model, Cmd Msg )
init _ =
    let
        m =
            Model 1.5

        _ =
            Debug.log "model" m
    in
    ( m, Cmd.batch [ Task.perform Add (Task.succeed 3), Task.perform Add (Task.succeed 2) ] )


{-| Adds the amount to the model and logs the new model.
-}
update : Msg -> Model -> ( Model, Cmd Msg )
update (Add d) (Model x) =
    let
        m =
            Model (x + d)

        _ =
            Debug.log "model" m
    in
    ( m, Cmd.none )


main : Program () Model Msg
main =
    Platform.worker
        { init = init
        , update = update
        , subscriptions = \_ -> Sub.none
        }
