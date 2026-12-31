module B exposing (enc, wrap)

import Bytes exposing (Bytes)
import Bytes.Encode as E


wrap : E.Encoder -> E.Encoder
wrap mono_cse_1 =
    mono_cse_1


enc : Int -> List E.Encoder -> Bytes
enc n items =
    let
        mono_cse_1 =
            E.unsignedInt8 (n * 5)
    in
    E.encode (E.sequence [ mono_cse_1, E.sequence (List.map wrap items), mono_cse_1 ])
