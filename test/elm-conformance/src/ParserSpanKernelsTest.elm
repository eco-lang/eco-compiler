module ParserSpanKernelsTest exposing (main)

{-| elm/parser reads its source through a few kernel functions, and eco compiles calls of them to
code of its own. A mistake there would give wrong tokens, or a wrong row and column in an error,
with no other sign. This program runs parsers that reach those kernels:

  - `numbers`: `isAsciiCode`, `consumeBase` and `consumeBase16`, through `number` with decimal,
    hexadecimal, octal and binary literals.
  - `words`: `isSubChar`, through `chompIf` and `chompWhile`, over ASCII, `é` and U+1F600.
  - `keywords`: `isSubString`, through `keyword` and `symbol`, with positions taken after newlines
    and after a symbol that is not ASCII.
  - `int`: `Parser.int` on a plain number.
  - The three `fail` lines: the row and column of the dead ends of parses that fail.

U+1F600 is two UTF-16 units but moves the column by one. Only ASCII is printed: a word is shown as
its length. The expected output is what Elm gives on node.

Among what is not tested: the kernel `chompBase10`, which elm/parser calls for the digits after a
decimal point or in an exponent.

-}

-- CHECK: numbers: Ok [0,42,31,255,15,11,1234567]
-- CHECK: words: Ok ([2,3,4,3,1],(4,3))
-- CHECK: keywords: Ok ([(2,3),(2,7),(3,2)],(3,4))
-- CHECK: keyword fail: "2:6"
-- CHECK: number fail: "1:6"
-- CHECK: int: Ok 98765
-- CHECK: int fail: "1:1"

import Parser exposing ((|.), (|=), Parser)


{-| A row and a column, both counted from 1.
-}
type alias Pos =
    ( Int, Int )


{-| A parser for a bracketed list of integers in any of the four bases, without floats.
-}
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


{-| A parser for words separated by spaces and newlines: each word's length in UTF-16 units, then
the position at the end.
-}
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


{-| A parser for `let`, `==`, a symbol of `é`, U+1F600 and `x`, then `in`. It gives the position
before each of the last three and the position at the end.
-}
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


{-| Returns the `row:column` of each dead end, joined by `;`, or `ok` for a parse that succeeded.
-}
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
