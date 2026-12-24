module RegexMatchFormsTest exposing (main)

{-| `Regex.replace` and `Regex.find` hand Elm code the text of each match, and eco keeps an ASCII
String in another form (UTF-8) than the rest (UTF-16). Its `replace` also reads each replacement
where it lies in the heap. A mistake in a form would garble the match or the result. This program
checks:

  - `replaced`: ASCII matches, with a replacement built by `++`, a constant one and an upper-cased
    one.
  - `wide`: matches and results with `é`, `ö` and U+1F600, shown as code points.
  - `subs`: the match, submatches, index and number that `find` gives.
  - `nested`: a `Regex.find` inside the replacer of a `replace`.
  - `keys`: matches used as `Dict` keys, so compared with each other.
  - `big`: 50,000 matches in one `replace`. The length of the result, the number of replacements in
    it and its first six characters are checked.

The expected output is what Elm gives on node.

Among what is not tested: `Regex.replaceAtMost` with a limit, and a replacement that is empty, long
or a slice of the match.

-}

-- CHECK: replaced: ["[abc]12 [de]3","<>12 <>3","ABC12 DE3"]
-- CHECK: wide: [[40,104,233,108,108,111,41,32,40,119,246,114,108,100,41,32,40,128512,120,41],[104,233,108,108,111,58,53,32,119,246,114,108,100,58,53,32,128512,120,58,51]]
-- CHECK: subs: [("ab-12",[Just "ab",Just "12"],(0,1)),("cd-3",[Just "cd",Just "3"],(6,2))]
-- CHECK: nested: "[a:1][bb:2][ccc:3]"
-- CHECK: keys: [("abc",2),("de",1)]
-- CHECK: big: (400000,50000,True)

import Dict
import Regex


{-| Returns the regex for the pattern `s`, or one that matches nothing when `s` is not valid.
-}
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
