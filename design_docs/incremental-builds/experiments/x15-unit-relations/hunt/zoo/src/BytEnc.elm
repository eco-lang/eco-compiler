module BytEnc exposing (Msg(..), encode)

import Bytes exposing (Endianness(..))
import Bytes.Encode as BE


type Msg
    = Ping
    | Data Int String
    | Pair Msg Msg


encode : Msg -> BE.Encoder
encode msg =
    case msg of
        Ping ->
            BE.unsignedInt8 0

        Data n s ->
            BE.sequence
                [ BE.unsignedInt8 1
                , BE.signedInt32 BE n
                , BE.unsignedInt32 BE (BE.getStringWidth s)
                , BE.string s
                ]

        Pair a b ->
            BE.sequence [ BE.unsignedInt8 2, encode a, encode b ]
