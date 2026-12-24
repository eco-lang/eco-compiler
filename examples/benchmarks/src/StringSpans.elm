module StringSpans exposing (benchFoldCons, benchFoldUnicode, benchMapFilter, benchParserChomp, benchReverse, benchRopeThrashAny, benchRopeThrashParse, benchSliceLarge, benchSliceSmall)

{-| Times the String functions that walk, copy or cut a String. Most of the workloads use Strings
that are less simple to read than one flat run of ASCII: text with characters outside ASCII, long
slices, or _ropes_, the trees of shorter Strings that eco's native and JVM runtimes make when `++`
joins long ones.

  - `benchFoldUnicode`, `benchMapFilter` and `benchReverse` work on short words, some with
    characters outside ASCII.
  - `benchSliceSmall` and `benchSliceLarge` cut one String into slices. Those two runtimes copy a
    slice of up to 128 units, and make a longer one share the text of its source.
  - `benchParserChomp` runs a lexer written with elm/parser that reads most characters with
    `chompWhile`.
  - `benchRopeThrashParse` and `benchRopeThrashAny` are decided by a few characters at the start of
    two long ropes, taken in turn. Work that depended on the length of the whole String would
    dominate their time.
  - `benchFoldCons` folds three long Strings into lists of characters.

Each workload checks its result against a figure worked out without the function being timed.

-}

import Parser exposing ((|.), (|=), Parser)


{-| 400 words of 4 to 15 characters. Every third word holds a letter outside ASCII, and every
seventh an emoji, which is one character but two UTF-16 units.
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


{-| Returns the sum of the code points of `cs`.
-}
codeSum : List Char -> Int
codeSum cs =
    List.foldl (\c acc -> acc + Char.toCode c) 0 cs


{-| Returns a number that depends on the order of `cs` as well as on its characters: a fold from the
right that multiplies by 3 and adds the code point, modulo 1,000,003.
-}
weighted : List Char -> Int
weighted cs =
    List.foldr (\c acc -> acc * 3 + Char.toCode c |> modBy 1000003) 7 cs


{-| Folds each word with `String.foldl` and `String.foldr`, in `n` passes. Checks each pass against
the same folds over `wordChars`.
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


{-| Returns the character after `c` when `c` is `a` to `z`, and `c` itself otherwise.
-}
shift : Char -> Char
shift c =
    if Char.isLower c then
        Char.fromCode (Char.toCode c + 1)

    else
        c


{-| Returns whether `c` is neither `e` nor `o`.
-}
keep : Char -> Bool
keep c =
    Char.toCode c /= 0x65 && Char.toCode c /= 0x6F


{-| Applies `String.map` and `String.filter` to each word, in `n` passes. Checks each pass by the
sum of the code points in the results.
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


{-| Returns `len` lower-case ASCII letters. Their pattern repeats every 26 letters, and the letter
at index `i` can be computed from `i`.
-}
text : Int -> String
text len =
    String.fromList (List.map (\i -> Char.fromCode (97 + modBy 26 (i * 7))) (List.range 0 (len - 1)))


{-| Takes the slices of `width` units that start at the multiples of 97 in a String of 65,536 ASCII
letters, in `n` passes. Checks each pass by the sum of the slices' lengths and first characters.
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


{-| Runs `benchSlices` with slices of 24 units, short enough for eco's native and JVM runtimes to
copy.
-}
benchSliceSmall : Int -> Bool
benchSliceSmall n =
    benchSlices 24 n


{-| Runs `benchSlices` with slices of 600 units, long enough for eco's native and JVM runtimes to
share the source's text.
-}
benchSliceLarge : Int -> Bool
benchSliceLarge n =
    benchSlices 600 n


{-| Reverses each word with `String.reverse`, in `n` passes. Checks each pass by `weighted` sums,
which depend on the order of the characters.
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


{-| Returns a document of `count` tokens with two spaces between them. Every third token is a
number, and the others are identifiers of 4 to 11 lower-case letters.
-}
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


{-| A token of the document, reduced to its length in characters.

`Ident` is a lower-case letter and the letters and digits that follow it.

`Number` is a run of digits.

-}
type Token
    = Ident Int
    | Number Int


{-| A parser for one token, without the spaces after it.
-}
token : Parser Token
token =
    Parser.oneOf
        [ Parser.getChompedString (Parser.chompIf Char.isLower |. Parser.chompWhile Char.isAlphaNum)
            |> Parser.map (\s -> Ident (String.length s))
        , Parser.getChompedString (Parser.chompIf Char.isDigit |. Parser.chompWhile Char.isDigit)
            |> Parser.map (\s -> Number (String.length s))
        ]


{-| A parser for a whole document, giving the sum of its tokens' weights. It fails on text that is
not tokens and spaces, and on spaces before the first token.
-}
tokens : Parser Int
tokens =
    Parser.loop 0
        (\acc ->
            Parser.oneOf
                [ Parser.succeed (\t -> Parser.Loop (acc + weight t)) |= token |. Parser.chompWhile (\c -> c == ' ')
                , Parser.succeed (Parser.Done acc) |. Parser.end
                ]
        )


{-| Returns the length of a token, multiplied by 1,000 for a number so that numbers and identifiers
count differently in a sum.
-}
weight : Token -> Int
weight t =
    case t of
        Ident k ->
            k

        Number k ->
            1000 * k


{-| Parses a 600-token document with `tokens`, `n` times. Checks each result against the weights
computed from the rule that `document` follows.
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


{-| Two Strings of 40,000 units, the first starting with `abc` and the second with `zyx`. Each is
two halves of 20,000 units joined by `++`, long enough for eco's native and JVM runtimes to make a
rope.
-}
ropePair : ( String, String )
ropePair =
    ( String.repeat 2000 "abcdefghij" ++ String.repeat 2000 "klmnopqrst"
    , String.repeat 2000 "zyxwvutsrq" ++ String.repeat 2000 "ponmlkjihg"
    )


{-| Runs `n` parsers, alternately on the two Strings of `ropePair`. Each matches three characters at
the start, so copying or flattening the whole String for a run would cost far more than the parse,
and keeping the last such copy would not help. Checks the number of parses that succeed.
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


{-| Calls `String.any` `n` times, alternately on the two Strings of `ropePair`. The first character
satisfies the test, so a search from the front reads only that one, and flattening the whole String
for a call would cost far more. Checks the number of `True` answers.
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



{-| Folds three Strings into lists with `String.foldl (::) []`, in `size` passes: one of 90,000
units with some `é`s in it, a slice of 89,990 units of that one, and one of 90,000 ASCII letters.
The function given to the fold allocates a list cell for each character, so a garbage collection can
happen in the middle of a String. Checks the sum of the lists' lengths and first characters.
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
