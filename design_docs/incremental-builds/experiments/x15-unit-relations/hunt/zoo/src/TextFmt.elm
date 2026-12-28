module TextFmt exposing (keyword, pad, show)

import TextLex exposing (Token(..))


show : Token -> String
show t =
    case t of
        Num n ->
            "#" ++ String.fromInt n

        Word w ->
            keyword w

        Sym c ->
            String.fromChar c


keyword : String -> String
keyword w =
    case w of
        "let" ->
            "LET"

        "in" ->
            "IN"

        "" ->
            "EMPTY"

        _ ->
            w


pad : Int -> String -> String
pad n s =
    String.padLeft n '.' s
