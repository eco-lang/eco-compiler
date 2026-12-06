module SliceFormsTest exposing (main)

{-| `String.slice`, `left`, `right`, `dropLeft` and `dropRight` (plans/native-vs-js-gaps-2.md M5: from a
flat String a range is built inline, a copy of at most 31 bytes of a UTF-8 form as a leaf with a hash slot and
a longer range as a view or slice): lengths around 31/32 and 128/129, slices of slices and of views (collapsed
onto the root), UTF-16 sources and ropes, negative and clamped indices, results compared, appended, used as
Dict keys, and taken in a loop of 300,000 slices so that collections fall between them. Recorded from Elm on
node.

-}

-- CHECK: lens: [31,32,128,129,600,1,0,0,5]
-- CHECK: codes: [3357,3462,14024,14129,65720,97,0,0,560]
-- CHECK: nested: ["fghijklm","ijkl","jkl"]
-- CHECK: wide: [(24,2824),(200,22940),(3,435)]
-- CHECK: rope: [(31,3422),(129,14135),(600,65720)]
-- CHECK: neg: ["xyz","uvw","","abcdefghijklmnopqrstuvwxyz"]
-- CHECK: dict: (6,[("abc",3),("bcd",2),("cde",1)])
-- CHECK: loop: 6461533

import Dict


alphabet : String
alphabet =
    "abcdefghijklmnopqrstuvwxyz"


ascii : String
ascii =
    String.repeat 400 alphabet


wide : String
wide =
    String.repeat 400 "abcdéfghij"


rope : String
rope =
    String.repeat 700 alphabet ++ String.repeat 700 alphabet


sumCodes : String -> Int
sumCodes s =
    String.foldl (\c a -> a + Char.toCode c) 0 s


loop : Int -> Int -> Int
loop i acc =
    if i >= 300000 then
        acc

    else
        let
            t =
                String.slice (modBy 9000 i) (modBy 9000 i + 1 + modBy 40 i) ascii
        in
        loop (i + 1) (acc + String.length t + modBy 3 (sumCodes (String.left 1 t)))


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    samples =
                        [ String.slice 3 34 ascii
                        , String.slice 3 35 ascii
                        , String.slice 10 138 ascii
                        , String.slice 10 139 ascii
                        , String.slice 100 700 ascii
                        , String.left 1 ascii
                        , String.slice 5 5 ascii
                        , String.slice 9 2 ascii
                        , String.right 5 (String.left 200 ascii)
                        ]

                    view =
                        String.slice 5 400 ascii

                    _ =
                        Debug.log "lens" (List.map String.length samples)

                    _ =
                        Debug.log "codes" (List.map sumCodes samples)

                    _ =
                        Debug.log "nested"
                            [ String.slice 0 8 view
                            , String.slice 3 7 (String.slice 0 8 view)
                            , String.dropLeft 1 (String.dropRight 1 (String.slice 3 8 (String.slice 0 8 view)))
                            ]

                    _ =
                        Debug.log "wide"
                            (List.map (\t -> ( String.length t, sumCodes t ))
                                [ String.slice 1 25 wide, String.slice 7 207 wide, String.left 3 (String.slice 3 300 wide) ]
                            )

                    _ =
                        Debug.log "rope"
                            (List.map (\t -> ( String.length t, sumCodes t ))
                                [ String.slice 18190 18221 rope, String.slice 18100 18229 rope, String.slice 100 700 rope ]
                            )

                    _ =
                        Debug.log "neg" [ String.slice -3 26 alphabet, String.slice -6 -3 alphabet, String.slice -3 -6 alphabet, String.slice -100 100 alphabet ]

                    keys =
                        List.map (\i -> String.slice (modBy 3 i) (modBy 3 i + 3) alphabet) (List.range 0 5)

                    counts =
                        List.foldl (\k d -> Dict.update k (\m -> Just (Maybe.withDefault 0 m + 1)) d) Dict.empty (keys ++ [ "abc", "abc", "bcd" ] |> List.drop 3)

                    _ =
                        Debug.log "dict" ( List.length keys, Dict.toList counts )

                    _ =
                        Debug.log "loop" (loop 0 0)
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
