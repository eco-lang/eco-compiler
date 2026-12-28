module BytUse exposing (results)

import BytDec
import BytEnc exposing (Msg(..))
import Bytes
import Bytes.Decode as BD
import Bytes.Encode as BE


show : Msg -> String
show m =
    case m of
        Ping ->
            "ping"

        Data n s ->
            s ++ String.fromInt n

        Pair a b ->
            "(" ++ show a ++ " " ++ show b ++ ")"


results : Int -> List String
results n =
    let
        bytes =
            BE.encode (BytEnc.encode (Pair (Data n "hey") (Pair Ping (Data 7 ""))))
    in
    [ String.fromInt (Bytes.width bytes)
    , Maybe.withDefault "none" (Maybe.map show (BD.decode BytDec.decoder bytes))
    ]
