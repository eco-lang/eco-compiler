module B exposing (b)

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE


d : BD.Decoder Int
d =
    BD.succeed () |> BD.andThen (\_ -> BD.unsignedInt8)


b : Int -> String
b n =
    case BD.decode d (BE.encode (BE.unsignedInt8 n)) of
        Just k ->
            String.fromInt k

        Nothing ->
            "-"
