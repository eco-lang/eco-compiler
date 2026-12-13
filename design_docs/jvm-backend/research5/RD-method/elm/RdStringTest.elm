module RdStringTest exposing (main)

import Html exposing (text)


countA : String -> Int
countA s =
    String.foldl (\c n -> if c == 'a' then n + 1 else n) 0 s


revChars : String -> List Char
revChars s =
    String.foldr (::) [] s


digits : String -> Bool
digits s =
    String.all Char.isDigit s


hasSpace : String -> Bool
hasSpace s =
    String.any (\c -> c == ' ') s


upper : String -> String
upper s =
    String.map Char.toUpper s


noVowels : String -> String
noVowels s =
    String.filter (\c -> not (List.member c [ 'a', 'e', 'i', 'o', 'u' ])) s


lexIdent : Int -> String -> Int
lexIdent i src =
    case String.uncons (String.dropLeft i src) of
        Just ( c, _ ) ->
            if Char.isAlpha c then
                lexIdent (i + 1) src

            else
                i

        Nothing ->
            i


misc : String -> ( String, ( String, Bool ), ( Maybe Int, String ) )
misc s =
    ( String.slice 1 4 s ++ String.left 2 s ++ String.right 2 s
    , ( String.reverse s, String.startsWith "ab" s )
    , ( String.toInt "123", String.cons 'x' (String.toUpper s) )
    )


main : Html.Html msg
main =
    let
        s =
            "abc def aaa 123"

        _ =
            Debug.log "r" ( ( countA s, revChars s, digits "123" ), ( hasSpace s, upper s, noVowels s ), ( lexIdent 0 s, misc s ) )
    in
    text "done"
