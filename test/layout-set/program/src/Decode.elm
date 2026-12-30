module Decode exposing (decodeAll)

{-| Names a `Decoded` only as what a constructor given to `Bytes.Decode.map` returns. Fusion builds the
call of that constructor itself. The constructor does not change.
-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Types exposing (Decoded(..))


decodeAll : List Bytes -> List (Maybe Decoded) -> List (Maybe Decoded)
decodeAll all acc =
    case all of
        [] ->
            acc

        bytes :: rest ->
            let
                decoder : BD.Decoder Decoded
                decoder =
                    BD.map DSized BD.unsignedInt8

                decoded : Maybe Decoded
                decoded =
                    BD.decode decoder bytes
            in
            decodeAll rest (decoded :: acc)
