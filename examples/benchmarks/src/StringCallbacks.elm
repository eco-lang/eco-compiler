module StringCallbacks exposing (bench)

{-| Times `String.foldl`, `String.any`, `String.all`, `String.filter` and `String.map`, each given a
small function, on short Strings. A short String has few characters to work through, so the cost of
starting the call is a larger share of the time than on a long one.

The Strings are 2,000 words of 3 to 12 characters, about one in eleven of them with a non-ASCII
letter. A pass runs the five functions over the words and reduces the results to five totals, the
`Figures`. Each pass is checked against the same totals computed from the characters the words are
made of, as `List Char`s and without any `String` function. The totals are sums and counts, so the
check does not compare the filtered and mapped words themselves.

-}


{-| The number of words in a pass.
-}
wordCount : Int
wordCount =
    2000


{-| Returns character `j` of word `w`, both counted from 0.

It is 'é' as the second character of a word whose number is a multiple of 11. Otherwise it is a digit
where `w + j` is a multiple of 7, and a letter from 'a' to 'z' elsewhere.

-}
charAt : Int -> Int -> Char
charAt w j =
    if modBy 11 w == 0 && j == 1 then
        'é'

    else if modBy 7 (w + j) == 0 then
        Char.fromCode (48 + modBy 10 (w * 3 + j))

    else
        Char.fromCode (97 + modBy 26 (w * 7 + j * 13))


{-| The characters of each word. Word `w` has `3 + w mod 10` of them.
-}
wordChars : List (List Char)
wordChars =
    List.map (\w -> List.map (charAt w) (List.range 0 (2 + modBy 10 w))) (List.range 0 (wordCount - 1))


{-| Returns whether `c` is a letter from 'a' to 'z' or lies outside ASCII. In these words that is every
character but the digits.
-}
isLetter : Char -> Bool
isLetter c =
    Char.isLower c || Char.toCode c > 127


{-| The totals of one pass over the words, one for each of the five `String` functions.

`codes` is the sum of the code points, and `mapped` is that sum after `swapE`. `withDigit` and
`allLetters` count words, and `notA` counts the characters other than 'a'.

-}
type alias Figures =
    { codes : Int, withDigit : Int, allLetters : Int, notA : Int, mapped : Int }


{-| The totals of no words, which a pass starts from.
-}
zero : Figures
zero =
    { codes = 0, withDigit = 0, allLetters = 0, notA = 0, mapped = 0 }


{-| Returns 'f' for 'e', and any other character unchanged.
-}
swapE : Char -> Char
swapE c =
    if c == 'e' then
        'f'

    else
        c


{-| Returns 1 for `True` and 0 for `False`.
-}
countIf : Bool -> Int
countIf b =
    if b then
        1

    else
        0


{-| Returns the totals of `words`, computed with the five `String` functions.
-}
pass : List String -> Figures
pass words =
    List.foldl
        (\s f ->
            { codes = f.codes + String.foldl (\c acc -> acc + Char.toCode c) 0 s
            , withDigit = f.withDigit + countIf (String.any Char.isDigit s)
            , allLetters = f.allLetters + countIf (String.all isLetter s)
            , notA = f.notA + String.length (String.filter (\c -> c /= 'a') s)
            , mapped = f.mapped + String.foldl (\c acc -> acc + Char.toCode c) 0 (String.map swapE s)
            }
        )
        zero
        words


{-| The totals a pass must give, computed from `wordChars` with `List` functions.
-}
expected : Figures
expected =
    List.foldl
        (\cs f ->
            { codes = f.codes + List.sum (List.map Char.toCode cs)
            , withDigit = f.withDigit + countIf (List.any Char.isDigit cs)
            , allLetters = f.allLetters + countIf (List.all isLetter cs)
            , notA = f.notA + List.length (List.filter (\c -> c /= 'a') cs)
            , mapped = f.mapped + List.sum (List.map (swapE >> Char.toCode) cs)
            }
        )
        zero
        wordChars


{-| Makes `n` passes over the words and returns whether each gave the `expected` totals. The passes
after a wrong one are skipped. With `n` below 1 there is no pass, and the result is `True`.
-}
bench : Int -> Bool
bench n =
    let
        words =
            List.map String.fromList wordChars

        want =
            expected

        go : Int -> Bool -> Bool
        go left ok =
            if left <= 0 then
                ok

            else
                go (left - 1) (ok && pass words == want)
    in
    go n True
