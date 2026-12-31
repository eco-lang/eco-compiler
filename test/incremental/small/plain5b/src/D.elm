module D exposing (go)

import B
import P


go : String -> P.Text
go =
    B.fromChars
