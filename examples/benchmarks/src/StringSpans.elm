module StringSpans exposing (benchFoldCons, benchFoldUnicode, benchMapFilter, benchParserChomp, benchReverse, benchRopeThrashAny, benchRopeThrashParse, benchSliceLarge, benchSliceSmall)

{-| Workloads for plans/eco-span-04-string.md: String folds and maps over non-ASCII text, slices
below and above the copy limit (128 units), `String.reverse`, and an elm/parser lexer dominated by
`chompWhile`. Each checks its result against figures computed from the generator's `List Char`s
without the String function under test.

-}

import Parser exposing ((|.), (|=), Parser)


{-| 400 words of 4 to 15 characters; every third word holds a non-ASCII letter, every seventh an
astral one (two UTF-16 units).
-}
wordChars : List (List Char)
wordChars =
    List.map
        (\w ->
            List.map
                (\j ->
                    if modBy 7 w == 0 && j == 2 then
                        Char.fromCode 0x0001F600

                    else if modBy 3 w == 0 && j == 1 then
                        Char.fromCode (0xE0 + modBy 20 w)

                    else
                        Char.fromCode (97 + modBy 26 (w * 7 + j * 13))
                )
                (List.range 0 (3 + modBy 12 w))
        )
        (List.range 0 399)


codeSum : List Char -> Int
codeSum cs =
    List.foldl (\c acc -> acc + Char.toCode c) 0 cs


weighted : List Char -> Int
weighted cs =
    List.foldr (\c acc -> acc * 3 + Char.toCode c |> modBy 1000003) 7 cs


{-| `String.foldl` and `String.foldr` over the words, `n` passes.
-}
benchFoldUnicode : Int -> Bool
benchFoldUnicode n =
    let
        words =
            List.map String.fromList wordChars

        want =
            List.foldl (\cs acc -> acc + codeSum cs + weighted cs) 0 wordChars

        pass ws =
            List.foldl
                (\s acc ->
                    acc
                        + String.foldl (\c a -> a + Char.toCode c) 0 s
                        + String.foldr (\c a -> a * 3 + Char.toCode c |> modBy 1000003) 7 s
                )
                0
                ws

        go left ok =
            if left <= 0 then
                ok

            else
                go (left - 1) (ok && pass words == want)
    in
    go n True


shift : Char -> Char
shift c =
    if Char.isLower c then
        Char.fromCode (Char.toCode c + 1)

    else
        c


keep : Char -> Bool
keep c =
    Char.toCode c /= 0x65 && Char.toCode c /= 0x6F


{-| `String.map` and `String.filter` over the words, `n` passes; checked by code-point sums.
-}
benchMapFilter : Int -> Bool
benchMapFilter n =
    let
        words =
            List.map String.fromList wordChars

        want =
            List.foldl (\cs acc -> acc + codeSum (List.map shift cs) + codeSum (List.filter keep cs)) 0 wordChars

        sumOf s =
            String.foldl (\c a -> a + Char.toCode c) 0 s

        pass ws =
            List.foldl (\s acc -> acc + sumOf (String.map shift s) + sumOf (String.filter keep s)) 0 ws

        go left ok =
            if left <= 0 then
                ok

            else
                go (left - 1) (ok && pass words == want)
    in
    go n True


text : Int -> String
text len =
    String.fromList (List.map (\i -> Char.fromCode (97 + modBy 26 (i * 7))) (List.range 0 (len - 1)))


{-| `String.slice` of `width` units at every offset step of a 64 Ki-unit ASCII String, `n` passes;
checked by the sum of the slices' lengths and first characters.
-}
benchSlices : Int -> Int -> Bool
benchSlices width n =
    let
        len =
            65536

        s =
            text len

        starts =
            List.range 0 ((len - width) // 97) |> List.map (\k -> k * 97)

        want =
            List.foldl (\i acc -> acc + width + (97 + modBy 26 (i * 7))) 0 starts

        firstCode t =
            String.foldl (\c a -> if a < 0 then Char.toCode c else a) -1 (String.left 1 t)

        pass str =
            List.foldl (\i acc -> let t = String.slice i (i + width) str in acc + String.length t + firstCode t) 0 starts

        go left ok =
            if left <= 0 then
                ok

            else
                go (left - 1) (ok && pass s == want)
    in
    go n True


{-| Slices of 24 units, under the copy limit.
-}
benchSliceSmall : Int -> Bool
benchSliceSmall n =
    benchSlices 24 n


{-| Slices of 600 units, over the copy limit (views).
-}
benchSliceLarge : Int -> Bool
benchSliceLarge n =
    benchSlices 600 n


{-| `String.reverse` of every word (non-ASCII and astral included), `n` passes; checked against
the reversed `List Char`s.
-}
benchReverse : Int -> Bool
benchReverse n =
    let
        words =
            List.map String.fromList wordChars

        want =
            List.foldl (\cs acc -> acc + weighted (List.reverse cs)) 0 wordChars

        pass ws =
            List.foldl (\s acc -> acc + String.foldr (\c a -> a * 3 + Char.toCode c |> modBy 1000003) 7 (String.reverse s)) 0 ws

        go left ok =
            if left <= 0 then
                ok

            else
                go (left - 1) (ok && pass words == want)
    in
    go n True


{-| A document of `count` tokens: identifiers, numbers and spaces. -}
document : Int -> String
document count =
    List.range 0 (count - 1)
        |> List.map
            (\i ->
                if modBy 3 i == 0 then
                    String.fromInt (i * 37)

                else
                    String.fromList (List.map (\j -> Char.fromCode (97 + modBy 26 (i + j * 5))) (List.range 0 (2 + modBy 9 i)))
            )
        |> String.join "  "


type Token
    = Ident Int
    | Number Int


token : Parser Token
token =
    Parser.oneOf
        [ Parser.getChompedString (Parser.chompIf Char.isLower |. Parser.chompWhile Char.isAlphaNum)
            |> Parser.map (\s -> Ident (String.length s))
        , Parser.getChompedString (Parser.chompIf Char.isDigit |. Parser.chompWhile Char.isDigit)
            |> Parser.map (\s -> Number (String.length s))
        ]


tokens : Parser Int
tokens =
    Parser.loop 0
        (\acc ->
            Parser.oneOf
                [ Parser.succeed (\t -> Parser.Loop (acc + weight t)) |= token |. Parser.chompWhile (\c -> c == ' ')
                , Parser.succeed (Parser.Done acc) |. Parser.end
                ]
        )


weight : Token -> Int
weight t =
    case t of
        Ident k ->
            k

        Number k ->
            1000 * k


{-| Lex a 600-token document with `chompWhile`, `n` times; checked by the token weights computed
from the generator.
-}
benchParserChomp : Int -> Bool
benchParserChomp n =
    let
        doc =
            document 600

        want =
            List.range 0 599
                |> List.map
                    (\i ->
                        if modBy 3 i == 0 then
                            1000 * String.length (String.fromInt (i * 37))

                        else
                            3 + modBy 9 i
                    )
                |> List.sum

        go left ok =
            if left <= 0 then
                ok

            else
                go (left - 1) (ok && Parser.run tokens doc == Ok want)
    in
    go n True


{-| Two Strings of 40,000 units each, built by `++` of two 20,000-unit halves, so that each is a rope
(an operand of 16 Ki units or more makes `++` build one). `a` starts with "abc", `b` with "zyx".
-}
ropePair : ( String, String )
ropePair =
    ( String.repeat 2000 "abcdefghij" ++ String.repeat 2000 "klmnopqrst"
    , String.repeat 2000 "zyxwvutsrq" ++ String.repeat 2000 "ponmlkjihg"
    )


{-| `n` short parses that alternate between two rope sources: each `Parser.run` matches a symbol at
the start of its source, so the parse itself is a few units; anything that copies or flattens the
whole source on each run (a one-entry cache that the alternation keeps missing) shows here. Checked
by the count of successful parses.
-}
benchRopeThrashParse : Int -> Bool
benchRopeThrashParse n =
    let
        ( a, b ) =
            ropePair

        go i acc =
            if i >= n then
                acc

            else
                let
                    ok =
                        if modBy 2 i == 0 then
                            Parser.run (Parser.symbol "abc") a == Ok ()

                        else
                            Parser.run (Parser.symbol "zyx") b == Ok ()
                in
                go (i + 1)
                    (if ok then
                        acc + 1

                     else
                        acc
                    )
    in
    go 0 0 == n


{-| `n` calls of `String.any` that alternate between two ropes, each with a predicate that holds
for the first Char, so the answer needs one Char; a template that flattens the whole rope per call
(and a cache the alternation keeps missing) shows here. Checked by the count of True answers.
-}
benchRopeThrashAny : Int -> Bool
benchRopeThrashAny n =
    let
        ( a, b ) =
            ropePair

        go i acc =
            if i >= n then
                acc

            else
                let
                    hit =
                        if modBy 2 i == 0 then
                            String.any (\c -> c == 'a') a

                        else
                            String.any (\c -> c == 'z') b
                in
                go (i + 1)
                    (if hit then
                        acc + 1

                     else
                        acc
                    )
    in
    go 0 0 == n



{-| `String.foldl (::) []` over three 90 000-unit Strings, size passes: a large UTF-16 String, a slice
of it (a view, above the copy limit), and a large all-ASCII String. The callback allocates a cons cell,
so it may collect, and the template rebuilds its cursor from the String around every call; each String
is a form whose data pointer is not in the object itself (plans/eco-span-04, inline follow-ups). The
lists' lengths and first codes are checked against the generators.
-}
benchFoldCons : Int -> Bool
benchFoldCons size =
    let
        wide =
            String.repeat 10000 "ab\u{00E9}cdefgh"

        slice =
            String.slice 5 89995 wide

        ascii =
            String.repeat 10000 "abcdefghi"

        pass _ acc =
            let
                a =
                    String.foldl (::) [] wide

                b =
                    String.foldl (::) [] slice

                c =
                    String.foldl (::) [] ascii
            in
            acc + List.length a + List.length b + List.length c + firstCode a + firstCode b + firstCode c

        firstCode cs =
            case cs of
                x :: _ ->
                    Char.toCode x

                [] ->
                    0
    in
    -- `foldl (::)` puts the last Char first: 'h' (104) for wide, 'c' (99) for the slice (its last unit
    -- is 89 994, and 89 994 mod 9 = 3 in "abécdefgh"), 'i' (105) for ascii.
    List.foldl pass 0 (List.range 1 size)
        == size * (90000 + 89990 + 90000 + 104 + 99 + 105)
