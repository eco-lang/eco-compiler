port module TensorPortTypeTest exposing (main)

{-| In a native or JVM program a port carries an Elm value and not JSON, and the other side reads
it by its type. The declaration of `Tensor` does not describe its values, so for these programs the
compiler must refuse a port whose payload holds a tensor, here inside a `List`. The assertions
check that the error is a PORT TYPE one and names the port and the type.
-}

-- SKIP-JS: native ports reject opaque payload types; JavaScript passes any value through
-- COMPILE-ERROR: PORT TYPE, a Tensor in a port payload
-- CHECK: PORT TYPE
-- CHECK: TensorPortTypeTest.tensors
-- CHECK: Tensor.Tensor

import Platform
import Tensor exposing (Tensor)


{-| The port that the compiler must reject.
-}
port tensors : List Tensor -> Cmd msg


main : Program () () ()
main =
    Platform.worker
        { init = \_ -> ( (), tensors [ Tensor.fromFloatList [ 1 ] ] )
        , update = \_ model -> ( model, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
