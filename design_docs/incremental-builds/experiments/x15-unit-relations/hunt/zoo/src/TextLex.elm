module TextLex exposing (Token(..), lex)


type Token
    = Num Int
    | Word String
    | Sym Char


lex : List Char -> List Token
lex cs =
    case cs of
        [] ->
            []

        c :: rest ->
            if Char.isDigit c then
                number (Char.toCode c - 48) rest

            else if Char.isAlpha c then
                word [ c ] rest

            else if c == ' ' then
                lex rest

            else
                Sym c :: lex rest


number : Int -> List Char -> List Token
number acc cs =
    case cs of
        c :: rest ->
            if Char.isDigit c then
                number (acc * 10 + Char.toCode c - 48) rest

            else
                Num acc :: lex cs

        [] ->
            [ Num acc ]


word : List Char -> List Char -> List Token
word acc cs =
    case cs of
        c :: rest ->
            if Char.isAlpha c then
                word (c :: acc) rest

            else
                Word (String.fromList (List.reverse acc)) :: lex cs

        [] ->
            [ Word (String.fromList (List.reverse acc)) ]
