module C exposing (show, twice)

import D
import P


show : P.Text -> String
show (P.Text s) =
    s


twice : String -> String
twice s =
    show (D.go s) ++ show (D.go (s ++ "!"))
