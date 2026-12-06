module RegexMatchFormsTest exposing (main)

{-| `Regex.replace`, `replaceAtMost` and `find` (plans/native-vs-js-gaps-2.md M6: an ASCII match and an ASCII
result are UTF-8 Strings, the replacement is read where it lies): ASCII and non-ASCII and astral matches,
submatches, replacements that are empty, long, UTF-16, slices and appends of the match, a nested `Regex` call
inside the replacer, the match Strings compared, appended and used as Dict keys, and a replace over 50,000
matches. Recorded from Elm on node.

-}

-- CHECK: replaced: ["[abc]12 [de]3","<>12 <>3","ABC12 DE3"]
-- CHECK: wide: [[40,104,233,108,108,111,41,32,40,119,246,114,108,100,41,32,40,128512,120,41],[104,233,108,108,111,58,53,32,119,246,114,108,100,58,53,32,128512,120,58,51]]
-- CHECK: subs: [("ab-12",[Just "ab",Just "12"],(0,1)),("cd-3",[Just "cd",Just "3"],(6,2))]
-- CHECK: nested: "[a:1][bb:2][ccc:3]"
-- CHECK: keys: [("abc",2),("de",1)]
-- CHECK: big: (400000,50000,True)

import Dict
import Regex


re : String -> Regex.Regex
re s =
    Regex.fromString s |> Maybe.withDefault Regex.never


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    text =
                        "abc12 de3"

                    _ =
                        Debug.log "replaced"
                            [ Regex.replace (re "[a-z]+") (\m -> "[" ++ m.match ++ "]") text
                            , Regex.replace (re "[a-z]+") (\_ -> "<>") text
                            , Regex.replace (re "[a-z]+") (\m -> String.toUpper m.match) text
                            ]

                    _ =
                        Debug.log "wide"
                            (List.map (String.toList >> List.map Char.toCode)
                                [ Regex.replace (re "[^ ]+") (\m -> "(" ++ m.match ++ ")") "héllo wörld 😀x"
                                , Regex.replace (re "[^ ]+") (\m -> m.match ++ ":" ++ String.fromInt (String.length m.match)) "héllo wörld 😀x"
                                ]
                            )

                    _ =
                        Debug.log "subs"
                            (Regex.find (re "([a-z]+)-([0-9]+)") "ab-12 cd-3"
                                |> List.map (\m -> ( m.match, m.submatches, ( m.index, m.number ) ))
                            )

                    _ =
                        Debug.log "nested"
                            (Regex.replace (re "[a-z]+")
                                (\m -> "[" ++ m.match ++ ":" ++ String.fromInt (List.length (Regex.find (re ".") m.match)) ++ "]")
                                "a bb ccc"
                                |> String.replace " " ""
                            )

                    _ =
                        Debug.log "keys"
                            (Regex.find (re "[a-z]+") "abc1 de2 abc3"
                                |> List.foldl (\m d -> Dict.update m.match (\c -> Just (Maybe.withDefault 0 c + 1)) d) Dict.empty
                                |> Dict.toList
                            )

                    bigText =
                        String.repeat 50000 "xyz12 "

                    bigOut =
                        Regex.replace (re "[a-z]+") (\m -> "[" ++ m.match ++ "]") bigText

                    _ =
                        Debug.log "big" ( String.length bigOut, List.length (String.indexes "[xyz]" bigOut), String.left 6 bigOut == "[xyz]1" )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
