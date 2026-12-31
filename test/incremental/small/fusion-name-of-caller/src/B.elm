module B exposing (show)

import Bytes
import Bytes.Encode as E
import C


show : Int -> List E.Encoder -> String
show n items =
    let
        mono_cse_1 =
            E.unsignedInt8 (n * 5)
    in
    Debug.toString (E.encode (E.sequence [ mono_cse_1, E.sequence (List.map C.wrap items), mono_cse_1 ]))
