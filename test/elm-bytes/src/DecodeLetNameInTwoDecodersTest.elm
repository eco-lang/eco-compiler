module DecodeLetNameInTwoDecodersTest exposing (main)

{-| Two decoders each bind a `let` named `w` and use it in the function they map
over a byte; each must use its own `w`.

The byte 5 is decoded by `plusHundred`, whose `w` is 100, and by `timesTwo`,
whose `w` is 2: 105 and 10. A failed decode would log -1.

## eco

Fused bytes decoding reifies a decoder past its `let`s without compiling them,
and resolves a variable left unbound first from the lets it collected, then
from any inlined body (`findLetInInlineBodies` in
compiler/src/Compiler/GenerateMlir/Expr.elm). Taking the first `let` named `w`
anywhere in the program would give both decoders the same `w`
(plans/kv-stores-and-interning.md §2.6).

-}

-- CHECK: plusHundred: 105
-- CHECK: timesTwo: 10

import Bytes exposing (Bytes)
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


plusHundred : D.Decoder Int
plusHundred =
    let
        w =
            String.length (String.fromInt 1234567) * 100 // 7
    in
    D.map (\x -> x + w) D.unsignedInt8


timesTwo : D.Decoder Int
timesTwo =
    let
        w =
            String.length (String.fromInt 12) * 1
    in
    D.map (\x -> x * w) D.unsignedInt8


main =
    let
        bytes =
            E.encode (E.unsignedInt8 5)

        a =
            D.decode plusHundred bytes |> Maybe.withDefault -1

        b =
            D.decode timesTwo bytes |> Maybe.withDefault -1

        _ =
            Debug.log "plusHundred" a

        _ =
            Debug.log "timesTwo" b
    in
    text (String.fromInt (a + b))
