module ParserRopeAlternationTest exposing (main)

{-| `Parser.run` alternating between three sources that are each built by `++`.

A long String built by `++` can be a rope, a tree of smaller Strings. Where compiled native code
reads a rope itself, without a parser kernel, it reads a flat copy and keeps the last few, so that a
program going back and forth between sources does not copy one at every step; a copy kept for the
wrong source would show as a failed parse. These sources are meant as ropes, but with the default
heap settings native `++` copies Strings this short into a flat one.

`alternating` counts 300 runs of `symbol` that succeed, 100 on each source, and those that fail.
`chomped` uses `chompWhile` and `getChompedString` at the start of each source, `across` reads past
the middle of each, through both halves, and `nested` parses the end cut from a source.

The expected values are recorded from Elm on node.

-}

-- CHECK: alternating: (300,0)
-- CHECK: chomped: ["aaaa","bbbb","cccc"]
-- CHECK: across: [Ok 4000,Ok 4000,Ok 4000]
-- CHECK: nested: Ok "xy"

import Parser exposing ((|.), (|=), Parser)


{-| Three sources of two runs of 2,000 characters and an ending `xyz`. The last has a run that is
not ASCII.
-}
ropes : List String
ropes =
    [ String.repeat 2000 "a" ++ String.repeat 2000 "b" ++ "xyz"
    , String.repeat 2000 "b" ++ String.repeat 2000 "c" ++ "xyz"
    , String.repeat 2000 "c" ++ String.repeat 2000 "é" ++ "xyz"
    ]


{-| Produces a parser for the first character of `src`.
-}
firstUnit : String -> Parser ()
firstUnit src =
    Parser.symbol (String.left 1 src)


{-| A parser for the number of UTF-16 units before the first `x`.
-}
countRun : Parser Int
countRun =
    Parser.getChompedString (Parser.chompWhile (\c -> c /= 'x'))
        |> Parser.map String.length


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    results =
                        List.concatMap (\_ -> List.map (\src -> Parser.run (firstUnit src) src) ropes) (List.range 1 100)

                    _ =
                        Debug.log "alternating"
                            ( List.length (List.filter (\r -> r == Ok ()) results)
                            , List.length (List.filter (\r -> r /= Ok ()) results)
                            )

                    _ =
                        Debug.log "chomped"
                            (List.map
                                (\src ->
                                    let
                                        first =
                                            String.uncons src |> Maybe.map Tuple.first |> Maybe.withDefault ' '
                                    in
                                    Parser.run (Parser.getChompedString (Parser.chompWhile (\c -> c == first)))
                                        src
                                        |> Result.map (String.left 4)
                                        |> Result.withDefault ""
                                )
                                ropes
                            )

                    _ =
                        Debug.log "across" (List.map (Parser.run countRun) ropes)

                    _ =
                        Debug.log "nested"
                            (case ropes of
                                src :: _ ->
                                    Parser.run (Parser.getChompedString (Parser.symbol "x" |. Parser.symbol "y")) (String.dropLeft 4000 src)

                                [] ->
                                    Err []
                            )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
