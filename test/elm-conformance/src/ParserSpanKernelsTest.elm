module ParserSpanKernelsTest exposing (main)

{-| elm/parser over its kernels, which eco compiles to span sequences (plans/eco-span-04 P5):
`isSubChar` (`chompIf`, `chompWhile`, a callback op), `isSubString` (`symbol`, `keyword`, with rows
and columns across newlines), `isAsciiCode`, `chompBase10`, `consumeBase` and `consumeBase16`
(`int`, `number` with hexadecimal, octal and binary), over ASCII, non-ASCII and astral text (an
astral Char is two units and one column), and failing parses, whose dead ends report their
position. Only ASCII is printed. Recorded from Elm on node.

-}

-- CHECK: numbers: Ok [0,42,31,255,15,11,1234567]
-- CHECK: words: Ok ([2,3,4,3,1],(4,3))
-- CHECK: keywords: Ok ([(2,3),(2,7),(3,2)],(3,4))
-- CHECK: keyword fail: "2:6"
-- CHECK: number fail: "1:6"
-- CHECK: int: Ok 98765
-- CHECK: int fail: "1:1"

import Parser exposing ((|.), (|=), Parser)


type alias Pos =
    ( Int, Int )


numbers : Parser (List Int)
numbers =
    Parser.sequence
        { start = "["
        , separator = ","
        , end = "]"
        , spaces = Parser.spaces
        , item =
            Parser.number
                { int = Just identity
                , hex = Just identity
                , octal = Just identity
                , binary = Just identity
                , float = Nothing
                }
        , trailing = Parser.Forbidden
        }


words : Parser ( List Int, Pos )
words =
    Parser.loop []
        (\acc ->
            Parser.oneOf
                [ Parser.succeed (\n -> Parser.Loop (n :: acc))
                    |= (Parser.getChompedString (Parser.chompIf (\c -> c /= ' ' && c /= '\n') |. Parser.chompWhile (\c -> c /= ' ' && c /= '\n'))
                            |> Parser.map String.length
                       )
                    |. Parser.chompWhile (\c -> c == ' ' || c == '\n')
                , Parser.succeed (Parser.Done (List.reverse acc))
                ]
        )
        |> Parser.andThen (\ws -> Parser.map (\p -> ( ws, p )) Parser.getPosition)


keywords : Parser ( List Pos, Pos )
keywords =
    Parser.succeed (\a b c d -> ( [ a, b, c ], d ))
        |. Parser.keyword "let"
        |. Parser.spaces
        |= Parser.getPosition
        |. Parser.symbol "=="
        |. Parser.spaces
        |= Parser.getPosition
        |. Parser.symbol "\u{00E9}\u{1F600}x"
        |. Parser.spaces
        |= Parser.getPosition
        |. Parser.keyword "in"
        |= Parser.getPosition


deadEnds : Result (List Parser.DeadEnd) a -> String
deadEnds r =
    case r of
        Ok _ ->
            "ok"

        Err ds ->
            String.join ";" (List.map (\d -> String.fromInt d.row ++ ":" ++ String.fromInt d.col) ds)


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "numbers" (Parser.run numbers "[ 0, 42, 0x1F, 0xfF, 0o17, 0b1011, 1234567 ]")

                    _ =
                        Debug.log "words" (Parser.run words "ab c\u{00E9}d\n\u{1F600}\u{1F600} xyz\n\n q")

                    _ =
                        Debug.log "keywords" (Parser.run keywords "let\n  ==  \u{00E9}\u{1F600}x\n in")

                    _ =
                        Debug.log "keyword fail" (deadEnds (Parser.run keywords "let\n  == \u{00E9}\u{1F600}y in"))

                    _ =
                        Debug.log "number fail" (deadEnds (Parser.run numbers "[ 1, 0x, 3 ]"))

                    _ =
                        Debug.log "int" (Parser.run Parser.int "98765")

                    _ =
                        Debug.log "int fail" (deadEnds (Parser.run Parser.int "x1"))
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
