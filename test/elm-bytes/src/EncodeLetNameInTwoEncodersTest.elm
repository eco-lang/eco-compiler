module EncodeLetNameInTwoEncodersTest exposing (main)

{-| Two item encoders each bind a `let` named `w` and write a byte computed
from it; each must use its own `w`.

Each list is written as a length-prefixed list, `unsignedInt32 BE (List.length
xs) :: List.map item xs`. `plusHundred` writes `x + 100` and `timesTwo` writes
`x * 2`, so `[1, 2]` and `[3, 4]` read back as 101, 102 and 6, 8.

## eco

Fused bytes encoding reifies the item function's body without compiling its
`let`s, and resolves a variable left unbound first from the lets it collected,
then from any inlined body (`findLetInInlineBodies` in
compiler/src/Compiler/GenerateMlir/Expr.elm). Taking the first `let` named `w`
anywhere in the program would give both item encoders the same `w`
(plans/kv-stores-and-interning.md §2.6).

-}

-- CHECK: first: [101,102]
-- CHECK: second: [6,8]

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


plusHundred : Int -> E.Encoder
plusHundred x =
    let
        w =
            x + 100
    in
    E.unsignedInt8 w


timesTwo : Int -> E.Encoder
timesTwo x =
    let
        w =
            x * 2
    in
    E.unsignedInt8 w


encodeFirst : List Int -> Bytes
encodeFirst xs =
    E.encode (E.sequence (E.unsignedInt32 BE (List.length xs) :: List.map plusHundred xs))


encodeSecond : List Int -> Bytes
encodeSecond xs =
    E.encode (E.sequence (E.unsignedInt32 BE (List.length xs) :: List.map timesTwo xs))


twoBytes : Bytes -> List Int
twoBytes bytes =
    D.decode (D.map3 (\_ a b -> [ a, b ]) (D.unsignedInt32 BE) D.unsignedInt8 D.unsignedInt8) bytes
        |> Maybe.withDefault []


main =
    let
        _ =
            Debug.log "first" (twoBytes (encodeFirst [ 1, 2 ]))

        _ =
            Debug.log "second" (twoBytes (encodeSecond [ 3, 4 ]))
    in
    text ""
