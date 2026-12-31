module Lo exposing (lo)

import Bytes.Encode as E
import Kind exposing (Kind(..))


lo : Kind -> E.Encoder
lo kind =
    case kind of
        Two a b ->
            E.sequence [ E.unsignedInt8 a, E.unsignedInt8 b ]

        _ ->
            E.unsignedInt8 0
