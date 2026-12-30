module Encode exposing (bytesOf)

{-| Encodes a list of `Encoded` with the encoder of `EncodeLib`. Fusion makes a loop of it with a copy of
that encoder's body, which alone reads a field of an `Encoded`.
-}

import Bytes exposing (Bytes)
import Bytes.Encode as BE
import EncodeLib
import Types exposing (Encoded)


bytesOf : List Encoded -> Bytes
bytesOf items =
    BE.encode (BE.sequence (List.map EncodeLib.encodeSecond items))
