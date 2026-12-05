module ParserRopeAlternationTest exposing (main)

{-| `Parser.run` alternating between three rope sources (plans/native-vs-js-gaps.md N3: the flattened copy of
each is kept while the program alternates), with `symbol`, `keyword`, `chompWhile` and `getChompedString`
over the start of each, a parser that reads past the middle of a rope (both children), and a nested run on a
slice of a rope. Recorded from Elm on node.

-}

-- CHECK: alternating: (300,0)
-- CHECK: chomped: ["aaaa","bbbb","cccc"]
-- CHECK: across: [Ok 4000,Ok 4000,Ok 4000]
-- CHECK: nested: Ok "xy"

import Parser exposing ((|.), (|=), Parser)


ropes : List String
ropes =
    [ String.repeat 2000 "a" ++ String.repeat 2000 "b" ++ "xyz"
    , String.repeat 2000 "b" ++ String.repeat 2000 "c" ++ "xyz"
    , String.repeat 2000 "c" ++ String.repeat 2000 "é" ++ "xyz"
    ]


firstUnit : String -> Parser ()
firstUnit src =
    Parser.symbol (String.left 1 src)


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
