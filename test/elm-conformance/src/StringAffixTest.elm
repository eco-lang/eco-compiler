module StringAffixTest exposing (main)

{-| `String.startsWith` and `String.endsWith`, inline since plans/eco-span-06-eta-expand.md E2: ASCII
(UTF-8 forms) and non-ASCII (UTF-16) Strings on either side, so all four width pairs; `""` on either side; an
affix longer than the String; equal Strings; an affix ending in half of a surrogate pair; ropes (long `++`
results) on either side, which call the kernel; and `List.filter (String.startsWith p)`. Recorded from Elm
on node.

-}

-- CHECK: starts: [True,False,True,True,False,True,False,True,True,False,True,False]
-- CHECK: ends: [True,False,True,True,False,True,False,True,True,False,True,False]
-- CHECK: ropes: [True,False,True,True,False,True]
-- CHECK: filtered: (["item-1","item-10"],2)


starts : List ( String, String ) -> List Bool
starts pairs =
    List.map (\( p, s ) -> String.startsWith p s) pairs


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
