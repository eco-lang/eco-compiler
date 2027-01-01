module Third exposing (Count(..), mark)

import Bytes.Encode as E


{-| A type that only wraps another: a build holds it as the Int. -}
type Count
    = Count Int


mark : Count -> E.Encoder
mark (Count n) =
    if n > 40 then
        mark (Count (n - 3))

    else
        E.unsignedInt8 n
