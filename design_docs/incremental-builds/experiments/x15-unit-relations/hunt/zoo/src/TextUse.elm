module TextUse exposing (results)

import TextFmt
import TextLex


source : String
source =
    "let x = 42 + y in x * 7"


vowel : Char -> Bool
vowel c =
    case c of
        'a' ->
            True

        'e' ->
            True

        'i' ->
            True

        _ ->
            False


results : Int -> List String
results n =
    [ String.join " " (List.map TextFmt.show (TextLex.lex (String.toList source)))
    , TextFmt.pad (n + 5) "ab"
    , String.filter (vowel >> not) "a tie in here"
    , String.fromInt (String.foldl (\c k -> k * 2 + Char.toCode c) n "xyz")
    ]
