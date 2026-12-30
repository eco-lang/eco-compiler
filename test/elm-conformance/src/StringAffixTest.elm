module StringAffixTest exposing (main)

{-| eco compiles `String.startsWith` and `String.endsWith` to inline code that compares units, with
a separate reading for ASCII Strings (UTF-8) and for others (UTF-16) on each side. It calls the
kernel for an affix of more than 32 units. This program checks:

  - `starts` and `ends`: `""` on either side, an affix longer than the String, equal Strings, and
    Strings that differ only in the second half of a surrogate pair. `starts` has each of the four
    pairs of widths. `ends` lacks an ASCII affix of a UTF-16 String.
  - `ropes`: affixes of a longer UTF-16 String, short ones and two of more than 32 units. The ASCII
    affix that `ends` lacks is here.
  - `filtered`: a partial application of each function passed to `List.filter`.

The expected output is what Elm gives on node.

Among what is not tested: a rope, a String kept as a tree of its pieces. The String named `rope` was
meant to be one, but at 649 units it is short enough for `++` to copy.

-}

-- CHECK: starts: [True,False,True,True,False,True,False,True,True,False,True,False]
-- CHECK: ends: [True,False,True,True,False,True,False,True,True,False,True,False]
-- CHECK: ropes: [True,False,True,True,False,True]
-- CHECK: filtered: (["item-1","item-10"],2)


{-| Returns `String.startsWith` for each pair of an affix and a String.
-}
starts : List ( String, String ) -> List Bool
starts pairs =
    List.map (\( p, s ) -> String.startsWith p s) pairs


{-| Returns `String.endsWith` for each pair of an affix and a String.
-}
ends : List ( String, String ) -> List Bool
ends pairs =
    List.map (\( p, s ) -> String.endsWith p s) pairs


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    long =
                        String.repeat 40 "abcdefgh"

                    rope =
                        long ++ "-middle-" ++ long ++ "é"

                    _ =
                        Debug.log "starts"
                            (starts
                                [ ( "ab", "abc" )
                                , ( "abd", "abc" )
                                , ( "", "abc" )
                                , ( "", "" )
                                , ( "a", "" )
                                , ( "abc", "abc" )
                                , ( "abcd", "abc" )
                                , ( "é", "été" )
                                , ( "ab", "abé" )
                                , ( "é", "e" )
                                , ( "\u{1F600}", "\u{1F600}x" )
                                , ( "x\u{1F600}", "x\u{1F601}" )
                                ]
                            )

                    _ =
                        Debug.log "ends"
                            (ends
                                [ ( "bc", "abc" )
                                , ( "bd", "abc" )
                                , ( "", "abc" )
                                , ( "", "" )
                                , ( "a", "" )
                                , ( "abc", "abc" )
                                , ( "zabc", "abc" )
                                , ( "té", "été" )
                                , ( "bé", "abé" )
                                , ( "é", "e" )
                                , ( "\u{1F600}", "x\u{1F600}" )
                                , ( "\u{1F600}x", "\u{1F601}x" )
                                ]
                            )

                    _ =
                        Debug.log "ropes"
                            (starts [ ( "abcdefgha", rope ), ( "b", rope ), ( rope, rope ) ]
                                ++ ends [ ( "é", rope ), ( "x", rope ), ( long ++ "é", rope ) ]
                            )

                    _ =
                        Debug.log "filtered"
                            ( List.filter (String.startsWith "item-1") [ "item-1", "item-2", "item-10", "item", "xitem-1" ]
                            , List.length (List.filter (String.endsWith "é1") [ "item-é1", "item-e1", "é1" ])
                            )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
