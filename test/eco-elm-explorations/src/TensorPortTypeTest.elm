port module TensorPortTypeTest exposing (main)

{-| PORT TYPE (native only): a port whose payload holds a `Tensor`, a type whose values the runtime can
neither read nor build (`Visibility.opaqueTypes`;
plans/eco-0.3.0-elm-explorations-04-tensor-experimental-api.md).
-}

-- SKIP-JS: native ports reject opaque payload types; JavaScript passes any value through
-- COMPILE-ERROR: PORT TYPE, a Tensor in a port payload
-- CHECK: PORT TYPE
-- CHECK: TensorPortTypeTest.tensors
-- CHECK: Tensor.Tensor

import Platform
import Tensor exposing (Tensor)


port tensors : List Tensor -> Cmd msg


main : Program () () ()
main =
    Platform.worker
        { init = \_ -> ( (), tensors [ Tensor.fromFloatList [ 1 ] ] )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
