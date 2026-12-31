module B exposing (fromChars)

import P


fromChars : String -> P.Text
fromChars =
    P.text << one


one : String -> String
one s =
    s ++ "1"
