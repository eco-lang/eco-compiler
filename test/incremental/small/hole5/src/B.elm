module B exposing (fromChars)

import P


fromChars : String -> P.Text
fromChars s =
    P.text (s ++ "?")
