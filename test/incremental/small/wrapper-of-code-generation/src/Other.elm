module Other exposing (encoder)

import Bytes
import Bytes.Encode as E
import Third


encoder : Int -> E.Encoder
encoder n =
    E.sequence [ E.unsignedInt16 Bytes.BE n, Third.mark (Third.Count n), E.unsignedInt8 7 ]
