module StringConsTest exposing (main)

{-| `String.cons` and `String.fromChar`, inline for an ASCII Char on an empty or ASCII String of under 31
units since plans/eco-span-06-eta-expand.md E6: ASCII and non-ASCII Chars (an astral one too) on ASCII,
UTF-16, empty, 30-, 31- and 40-unit Strings and a rope, and `String.fromChar`. Recorded from Elm on node.

-}

-- CHECK: consed: [[120,97,98,99],[120],[233,97,98,99],[120,233,116,233],[128512,97]]
-- CHECK: long: ["x123456789012345678901234567890","x1234567890123456789012345678901","x1234567890123456789012345678901234567890"]
-- CHECK: lengths: [4,1,4,4,3,31,32,41]
-- CHECK: fromChar: [[97],[233],[128512],[32]]
-- CHECK: rope: (802,"xab",[233])


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    pairs =
                        [ ( 'x', "abc" )
                        , ( 'x', "" )
                        , ( 'é', "abc" )
                        , ( 'x', "été" )
                        , ( '😀', "a" )
                        , ( 'x', String.repeat 3 "1234567890" )
                        , ( 'x', String.repeat 3 "1234567890" ++ "1" )
                        , ( 'x', String.repeat 4 "1234567890" )
                        ]

                    consed =
                        List.map (\( c, s ) -> String.cons c s) pairs

                    rope =
                        String.cons 'x' (String.repeat 50 "abcdefgh" ++ String.repeat 50 "abcdefgh" ++ "é")

                    codes s =
                        List.map Char.toCode (String.toList s)

                    _ =
                        Debug.log "consed" (List.map codes (List.take 5 consed))

                    _ =
                        Debug.log "long" (List.drop 5 consed)

                    _ =
                        Debug.log "lengths" (List.map String.length consed)

                    _ =
                        Debug.log "fromChar" (List.map (String.fromChar >> codes) [ 'a', 'é', '😀', ' ' ])

                    _ =
                        Debug.log "rope" ( String.length rope, String.left 3 rope, codes (String.right 1 rope) )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
