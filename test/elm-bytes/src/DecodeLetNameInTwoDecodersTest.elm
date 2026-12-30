module DecodeLetNameInTwoDecodersTest exposing (main)

{-| Two decoders each bind a `let` named `w` and use it in the function they map
over a byte; each must use its own `w`.

The byte 5 is decoded by `plusHundred`, whose `w` is 100, and by `timesTwo`,
whose `w` is 2: 105 and 10. A failed decode would log -1.

## eco

Fused bytes decoding recognises a decoder past its `let`s without compiling
them, so the mapped function can name a variable that has no value yet. It is
then replaced by what the decoder's own `let`s bind it to (`resolveFusedLets` in
compiler/src/Compiler/GenerateMlir/Expr.elm). Taking the first `let` named `w`
anywhere in the program would give both decoders the same `w`.

-}

-- CHECK: plusHundred: 105
-- CHECK: timesTwo: 10

import Bytes exposing (Bytes)
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


{-| A decoder of one byte that adds 100 to it. Its `w` is computed, not a literal.
-}
plusHundred : D.Decoder Int
plusHundred =
    let
        w =
            String.length (String.fromInt 1234567) * 100 // 7
    in
    D.map (\x -> x + w) D.unsignedInt8


{-| A decoder of one byte that doubles it. Its `w` is computed, not a literal.
-}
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
