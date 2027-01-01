module A exposing (..)


shout : List String -> List String
shout items =
    List.map fromChars (List.reverse items)


fromChars : String -> String
fromChars =
    plain


plain : String -> String
plain s =
    s ++ "!"


normalize : String -> String
normalize s =
    s ++ "."
