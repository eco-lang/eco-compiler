module StringRopeSearchTest exposing (main)

{-| eco keeps a long String built by `++` or `String.concat` as a rope, a tree of its pieces, and
can search it piece by piece. A match that spans two pieces is the one such a search would miss.
This program runs `String.indexes`, `split`, `contains`, `startsWith` and `endsWith` on ropes of
more than 128 Ki units. The results must be elm/core's, which the JavaScript run gives.

The text is 200 chunks of 1,024 units: `abcdefgh` 127 times, `aaa`, and the chunk's number in five
digits. Needles include ones that span the join of two chunks (`9abcdefgh`, `00042abcdefgh`), the
self-overlapping `aa` (matches never overlap, as in elm/core), absent ones, and affixes that match
and do not. `concat-same` checks four results on the text built by `String.concat`, and `mixed`
checks a third String, the two joined around an `é`. Only ASCII is printed.

A rope that is searched repeatedly may be searched through a flat copy instead, which
`RopeSearchRepeatTest` is about.

-}

-- CHECK: indexes-aa: (200,[1016,2040,3064,4088,5112])
-- CHECK: indexes-straddle: (19,[10239,20479,30719,40959,51199])
-- CHECK: contains: [True,True,True,False,False]
-- CHECK: affix: [True,True,False,False]
-- CHECK: split: (201,[1016,1021,1021],5)
-- CHECK: concat-same: [True,True,True,True]
-- CHECK: mixed: ((400,[10239,20479,30719]),[True,True,True],(401,[204800]))


{-| Returns chunk number `i` of the text, 1,024 units.
-}
chunk : Int -> String
chunk i =
    String.repeat 127 "abcdefgh" ++ "aaa" ++ String.padLeft 5 '0' (String.fromInt i)


{-| The text built by appending one chunk at a time.
-}
byAppend : String
byAppend =
    List.foldl (\i acc -> acc ++ chunk i) "" (List.range 0 199)


{-| The same text built by one `String.concat`.
-}
byConcat : String
byConcat =
    String.concat (List.map chunk (List.range 0 199))


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    s =
                        byAppend

                    aa =
                        String.indexes "aa" s

                    _ =
                        Debug.log "indexes-aa" ( List.length aa, List.take 5 aa )

                    straddle =
                        String.indexes "9abcdefgh" s

                    _ =
                        Debug.log "indexes-straddle" ( List.length straddle, List.take 5 straddle )

                    _ =
                        Debug.log "contains"
                            [ String.contains "00042abcdefgh" s
                            , String.contains "aaa00199" s
                            , String.contains "abcdefgh" s
                            , String.contains "00199abc" s
                            , String.contains "zz" s
                            ]

                    _ =
                        Debug.log "affix"
                            [ String.startsWith (String.repeat 127 "abcdefgh") s
                            , String.endsWith "aaa00199" s
                            , String.startsWith "abd" s
                            , String.endsWith "00198" s
                            ]

                    parts =
                        String.split "aaa" s

                    _ =
                        Debug.log "split"
                            ( List.length parts
                            , List.take 3 (List.map String.length parts)
                            , parts |> List.reverse |> List.head |> Maybe.map String.length |> Maybe.withDefault -1
                            )

                    t =
                        byConcat

                    _ =
                        Debug.log "concat-same"
                            [ String.indexes "aa" t == aa
                            , String.split "aaa" t == parts
                            , String.contains "00042abcdefgh" t
                            , String.endsWith "aaa00199" t
                            ]

                    u =
                        s ++ "é" ++ String.dropLeft 1 t

                    _ =
                        Debug.log "mixed"
                            ( ( List.length (String.indexes "aa" u), List.take 3 (String.indexes "9abcdefgh" u) )
                            , [ String.contains "99ébcdefgh" u, String.startsWith "abcdefgh" u, String.endsWith "aaa00199" u ]
                            , ( List.length (String.split "aaa" u), String.indexes "é" u )
                            )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
