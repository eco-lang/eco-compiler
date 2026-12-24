module ParserRopeSourceTest exposing (main)

{-| elm/parser over a source that is not one flat String.

A long String built by appending is a rope, a tree of smaller Strings called leaves, and a slice
shares the text of another String. eco's native parser kernels read a rope one leaf at a time,
walking down to the leaf that holds an offset, and a slice through its base, so that no primitive
call has to copy the source. Where compiled code does the work of a kernel itself, it reads a flat
copy of a rope, which is kept for the next call. An offset taken to the wrong leaf would give a
wrong character.

The source is built by 2,000 appends of short pieces, some with `é` so that not all of it is ASCII.
Then come a piece of 1,100 units that ends in a lone high surrogate and a piece that starts with the
matching low one, so that one surrogate pair is split across two leaves. It is parsed as
`name,number;` items (`chompWhile`, `int`, `symbol`), then `chompUntil` the high surrogate and
`chompIf` on the pair, which must come back as the one Char U+1F600.

The rows parse the rope, a flat copy (`String.map identity`), a slice of one (`String.dropLeft`),
and 10,000 items joined by `String.join`. Each prints the number of items, the sum of the numbers,
the total length of the names, and the row and column of the pair; the first three must agree.

The expected values are recorded from Elm on node.

-}

-- CHECK: rope: "Ok ((2000,5997000),(14032,(41,1104)))"
-- CHECK: flat: "Ok ((2000,5997000),(14032,(41,1104)))"
-- CHECK: slice: "Ok ((2000,5997000),(14032,(41,1104)))"
-- CHECK: joined: "Ok ((10000,149985000),(74603,(201,1104)))"

import ConformanceHelp exposing (logAll, worker)
import Parser exposing ((|.), (|=), Parser)


{-| Returns the text of item `i`: a name, the number `i * 3`, and a space, or a newline after every
fiftieth item.
-}
piece : Int -> String
piece i =
    (if modBy 7 i == 0 then
        "é"

     else
        "item"
    )
        ++ String.fromInt i
        ++ ","
        ++ String.fromInt (i * 3)
        ++ ";"
        ++ (if modBy 50 i == 49 then
                "\n"

            else
                " "
           )


{-| Returns `items` followed by the end marker and the split surrogate pair, appended one at a
time, left to right.

`++` is right-associative, so writing `items ++ "END" ++ x ++ y` would join `x` and `y` first, into
one flat piece. The piece of 1,100 units is too long for an append to merge into a neighbouring
leaf.

-}
withTail : String -> String
withTail items =
    List.foldl (\s acc -> acc ++ s)
        items
        [ "END"
        , String.repeat 1099 "x" ++ String.fromChar (Char.fromCode 0xD83D)
        , String.fromChar (Char.fromCode 0xDE00) ++ "tail"
        ]


{-| The source of 2,000 items, appended one at a time.
-}
rope : String
rope =
    withTail (List.foldl (\i acc -> acc ++ piece i) "" (List.range 0 1999))


{-| The source of 10,000 items, joined at once.

That is over 128 Ki units, so eco builds a balanced rope with one leaf per item, some of them ASCII
and some not.

-}
joined : String
joined =
    withTail (String.join "" (List.map piece (List.range 0 9999)))


{-| What has been read so far: the number of items, the sum of their numbers, and the total length
of their names.
-}
type alias Totals =
    ( Int, Int, Int )


{-| Produces a parser for one step of the loop: the end marker, which finishes it, or one more item
and the white space after it.
-}
item : Totals -> Parser (Parser.Step Totals Totals)
item ( count, sum, names ) =
    Parser.oneOf
        [ Parser.succeed (Parser.Done ( count, sum, names ))
            |. Parser.symbol "END"
        , Parser.succeed (\name n -> Parser.Loop ( count + 1, sum + n, names + String.length name ))
            |= Parser.getChompedString (Parser.chompWhile (\c -> c /= ','))
            |. Parser.symbol ","
            |= Parser.int
            |. Parser.symbol ";"
            |. Parser.chompWhile (\c -> c == ' ' || c == '\n')
        ]


{-| A parser for a whole source, giving the totals and the position of the split surrogate pair.
-}
whole : Parser ( ( Int, Int ), ( Int, ( Int, Int ) ) )
whole =
    Parser.succeed (\( count, sum, names ) pos -> ( ( count, sum ), ( names, pos ) ))
        |= Parser.loop ( 0, 0, 0 ) item
        |. Parser.chompUntil (String.fromChar (Char.fromCode 0xD83D))
        |= Parser.getPosition
        |. Parser.chompIf (\c -> Char.toCode c == 0x0001F600)
        |. Parser.token "tail"
        |. Parser.end


{-| Returns the result as text, or `Err` for any failure.
-}
show : Result x ( ( Int, Int ), ( Int, ( Int, Int ) ) ) -> String
show r =
    case r of
        Ok ( ( count, sum ), ( names, ( row, col ) ) ) ->
            "Ok (("
                ++ String.fromInt count
                ++ ","
                ++ String.fromInt sum
                ++ "),("
                ++ String.fromInt names
                ++ ",("
                ++ String.fromInt row
                ++ ","
                ++ String.fromInt col
                ++ ")))"

        Err _ ->
            "Err"


{-| Logs the parse of the four sources.
-}
report : ()
report =
    let
        flat =
            String.map identity rope

        slice =
            String.dropLeft 3 (String.map identity ("abc" ++ rope))
    in
    logAll
        [ ( "rope", show (Parser.run whole rope) )
        , ( "flat", show (Parser.run whole flat) )
        , ( "slice", show (Parser.run whole slice) )
        , ( "joined", show (Parser.run whole joined) )
        ]


main : Program () () ()
main =
    worker report
