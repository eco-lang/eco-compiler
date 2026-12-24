port module PortProblemCharPayloadTest exposing (..)

{-| A port whose payload type is `Char` must be rejected on the JavaScript target, with a PORT ERROR
naming the port and the `Char` type.

There, ports can carry `Int`, `Float`, `Bool`, `String`, `Json.Encode.Value`, `Bytes`, `()`, and
`List`, `Maybe`, `Array`, tuples and records built from those, but not `Char`.

-}

-- JS-ONLY: native ports carry Char (plans/native-port-values.md); Elm 0.19.1 and eco's JS target reject it
-- COMPILE-ERROR: PORT ERROR
-- CHECK: -- PORT ERROR -
-- CHECK: The `charOut` port is trying to transmit a `Char` value:

import Platform


{-| The outgoing port with the payload that is rejected.
-}
port charOut : Char -> Cmd msg
