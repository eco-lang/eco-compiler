module BytDec exposing (decoder)

import BytEnc exposing (Msg(..))
import Bytes exposing (Endianness(..))
import Bytes.Decode as BD


decoder : BD.Decoder Msg
decoder =
    BD.unsignedInt8 |> BD.andThen body


body : Int -> BD.Decoder Msg
body tag =
    case tag of
        0 ->
            BD.succeed Ping

        1 ->
            BD.map2 Data (BD.signedInt32 BE) (BD.unsignedInt32 BE |> BD.andThen BD.string)

        2 ->
            BD.map2 Pair again again

        _ ->
            BD.fail


again : BD.Decoder Msg
again =
    BD.succeed () |> BD.andThen (\_ -> BD.unsignedInt8 |> BD.andThen body)
