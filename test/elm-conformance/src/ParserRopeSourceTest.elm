module ParserRopeSourceTest exposing (main)

{-| elm/parser over a source that is not one flat String (plans/string-native-slow-cases.md, S4):
eco reads a rope one leaf at a time, walking down to the leaf holding each offset, and a slice
through its base, without copying either at each primitive call.

The source is built by 2,000 appends of short pieces, some with `é` (so the rope mixes UTF-8 and
UTF-16 leaves), then a 1,100-unit piece ending in a lone high surrogate and a piece starting with
the matching low surrogate, so that one surrogate pair is split across two leaves. It is parsed as
`name,number;` items (`chompWhile`, `int`, `symbol`), then `chompUntil` the high surrogate and
`chompIf` on the pair, which must come back as the one Char U+1F600. The same is parsed from a flat
copy (`String.map identity`) and from a slice of one (`String.dropLeft`), and 10,000 items joined
by `String.join` (a balanced rope of 10,000 leaves) are parsed too; the reports must agree with
elm/core's, recorded from the JavaScript backend.

-}

-- CHECK: rope: "Ok ((2000,5997000),(14032,(41,1104)))"
-- CHECK: flat: "Ok ((2000,5997000),(14032,(41,1104)))"
-- CHECK: slice: "Ok ((2000,5997000),(14032,(41,1104)))"
-- CHECK: joined: "Ok ((10000,149985000),(74603,(201,1104)))"

import ConformanceHelp exposing (logAll, worker)
import Parser exposing ((|.), (|=), Parser)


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


{-| `items` followed by the end marker and the split surrogate pair, appended one at a time, left to
right: `++` is right-associative, so writing `items ++ "END" ++ x ++ y` would join `x` and `y` first,
into one flat piece.
-}
withTail : String -> String
withTail items =
    List.foldl (\s acc -> acc ++ s)
        items
        [ "END"
        , String.repeat 1099 "x" ++ String.fromChar (Char.fromCode 0xD83D)
        , String.fromChar (Char.fromCode 0xDE00) ++ "tail"
        ]


rope : String
rope =
    withTail (List.foldl (\i acc -> acc ++ piece i) "" (List.range 0 1999))


{-| 10,000 items joined at once: over 128 Ki units, so eco builds a balanced rope with one leaf per
item, which the parser reads by walking down to each offset.
-}
joined : String
joined =
    withTail (String.join "" (List.map piece (List.range 0 9999)))


type alias Totals =
    ( Int, Int, Int )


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


whole : Parser ( ( Int, Int ), ( Int, ( Int, Int ) ) )
whole =
    Parser.succeed (\( count, sum, names ) pos -> ( ( count, sum ), ( names, pos ) ))
        |= Parser.loop ( 0, 0, 0 ) item
        |. Parser.chompUntil (String.fromChar (Char.fromCode 0xD83D))
        |= Parser.getPosition
        |. Parser.chompIf (\c -> Char.toCode c == 0x0001F600)
        |. Parser.token "tail"
        |. Parser.end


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
