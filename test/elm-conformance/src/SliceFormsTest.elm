module SliceFormsTest exposing (main)

{-| eco makes a slice of a String in several ways: at most 128 units are copied and a longer range
shares the source, and a copy of at most 31 units from an ASCII String is built by inline code. A
mistake at one of those limits, or in the offset of a slice of a slice, would give the wrong text.
This program checks `String.slice`, `left`, `right`, `dropLeft` and `dropRight`:

  - `lens` and `codes`: the length and the sum of codes of slices of 31, 32, 128, 129 and 600 units,
    of one unit, of empty and reversed ranges, and of a `right` of a `left`.
  - `nested`: slices of a slice that shares its source.
  - `wide` and `rope`: a UTF-16 source, and a rope (a String kept as a tree of its pieces) sliced
    across its join and inside one half.
  - `neg`: negative indices and indices past the ends.
  - `dict`: slices used as `Dict` keys.
  - `loop`: 300,000 slices, meant to be enough for garbage collections to fall between them.

The expected output is what Elm gives on node.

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


{-| The 26 lower-case letters.
-}
alphabet : String
alphabet =
    "abcdefghijklmnopqrstuvwxyz"


{-| An ASCII String of 10,400 units, flat in the native runtime.
-}
ascii : String
ascii =
    String.repeat 400 alphabet


{-| A UTF-16 String of 4,000 units, flat in the native runtime, with an `é` in every ten.
-}
wide : String
wide =
    String.repeat 400 "abcdéfghij"


{-| A rope of two halves of 18,200 units, each long enough for `++` not to copy it.
-}
rope : String
rope =
    String.repeat 700 alphabet ++ String.repeat 700 alphabet


{-| Returns the sum of the code points of `s`.
-}
sumCodes : String -> Int
sumCodes s =
    String.foldl (\c a -> a + Char.toCode c) 0 s


{-| Adds to `acc`, for each `i` up to 300,000, the length of a slice of `ascii` of 1 to 40 units and
its first code modulo 3.
-}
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
