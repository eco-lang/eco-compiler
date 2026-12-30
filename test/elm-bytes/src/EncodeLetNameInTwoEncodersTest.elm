module EncodeLetNameInTwoEncodersTest exposing (main)

{-| Two item encoders each bind a `let` named `w` and write a byte computed
from it; each must use its own `w`.

Each list is written as a length-prefixed list, `unsignedInt32 BE (List.length
xs) :: List.map item xs`. `plusHundred` writes `x + 100` and `timesTwo` writes
`x * 2`, so `[1, 2]` and `[3, 4]` read back as 101, 102 and 6, 8.

## eco

Fused bytes encoding looks through the item function's `let`s to find its
writes, and puts each binding around the writes that read it (`letInNode` in
compiler/src/Compiler/GenerateMlir/BytesFusion/Reify.elm). Taking the first
`let` named `w` anywhere in the program would give both item encoders the same
`w`.

-}

-- CHECK: first: [101,102]
-- CHECK: second: [6,8]

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


{-| Writes `x + 100` as a byte, through a `let` named `w`.
-}
plusHundred : Int -> E.Encoder
plusHundred x =
    let
        w =
            x + 100
    in
    E.unsignedInt8 w


{-| Writes `x * 2` as a byte, through a `let` named `w`.
-}
timesTwo : Int -> E.Encoder
timesTwo x =
    let
        w =
            x * 2
    in
    E.unsignedInt8 w


{-| Encodes a length-prefixed list with `plusHundred`.
-}
encodeFirst : List Int -> Bytes
encodeFirst xs =
    E.encode (E.sequence (E.unsignedInt32 BE (List.length xs) :: List.map plusHundred xs))


{-| Encodes a length-prefixed list with `timesTwo`.
-}
encodeSecond : List Int -> Bytes
encodeSecond xs =
    E.encode (E.sequence (E.unsignedInt32 BE (List.length xs) :: List.map timesTwo xs))


{-| Reads back the two bytes after the length, or gives `[]` if the decode fails.
-}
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
