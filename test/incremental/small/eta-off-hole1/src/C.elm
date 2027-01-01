module C exposing (show, twice)

import B
import P


show : P.Text -> String
show (P.Text s) =
    s


twice : String -> String
twice s =
    show (B.fromChars s) ++ show (B.fromChars (s ++ "!"))
