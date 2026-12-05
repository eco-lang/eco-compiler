module StringSliceReverseSpanTest exposing (main)

{-| `String.slice` (and `left`, `right`, `dropLeft`, `dropRight`, which call it) and `String.reverse`
over Strings of every shape: ASCII (a UTF-8 form on eco), non-ASCII and astral text (UTF-16, a
surrogate pair being two units), Strings over 128 units (where eco shares the
range instead of copying it, plans/eco-span-04 D4), slices of slices, and a rope built by appends.
Every index pair from a list of negative, small, boundary and out-of-range indices is sliced.

Each line folds the results for one String into a checksum of their lengths and code points, so
only ASCII is printed. Recorded from Elm on node. A lone surrogate is left out: on node
`String.toList`, `foldl` and `reverse` pair a lone high surrogate with the unit after it (a
JavaScript quirk eco's kernels do not share), which would test that, not the slicing.

-}



cases : List ( String, String )
cases =
    let
        long =
            String.repeat 23 "abcdefghij\u{00E9}"

        rope =
            String.repeat 2000 "xyz\u{20AC}" ++ String.repeat 3000 "pq\u{00FC}"
    in
    [ ( "ascii", "hello abcde" )
    , ( "unicode", "ch\u{00E9}llo\u{20AC}x" )
    , ( "astral", "\u{1D11E}a\u{1F600}\u{1D11E}b" )
    , ( "long", long )
    , ( "sliced", String.slice 7 230 long )
    , ( "rope", rope )
    ]


indices : List Int
indices =
    [ -20000, -300, -130, -129, -128, -5, -1, 0, 1, 2, 3, 7, 127, 128, 129, 200, 260, 5000, 12000 ]


{-| A checksum of a String: its length and its code points, position-weighted. The "astral" case
is checked by length only: a slice may cut one of its surrogate pairs, and on node `String.foldl`
pairs a lone high surrogate with the unit after it (a JavaScript quirk eco does not share), which
would test that rather than the slicing; its contents are checked by
test/span-codegen/span_string_cursor.mlir.
-}
sumOf : String -> Int
sumOf s =
    String.foldl (\c ( i, acc ) -> ( i + 1, modBy 1000003 (acc * 31 + Char.toCode c + i) )) ( 0, String.length s ) s
        |> Tuple.second


fold : List Int -> Int
fold xs =
    List.foldl (\x acc -> modBy 9999991 (acc * 17 + x)) 7 xs


sliceSum : String -> String -> Int
sliceSum label s =
    indices
        |> List.concatMap (\a -> List.map (\b -> check label (String.slice a b s)) indices)
        |> fold


check : String -> String -> Int
check label t =
    if label == "astral" then
        String.length t

    else
        sumOf t


endsSum : String -> String -> Int
endsSum label s =
    indices
        |> List.concatMap
            (\n ->
                [ check label (String.left n s)
                , check label (String.right n s)
                , check label (String.dropLeft n s)
                , check label (String.dropRight n s)
                ]
            )
        |> fold


reverseShown : String -> String
reverseShown s =
    let
        r =
            String.reverse s
    in
    if String.length s < 20 then
        Debug.toString ( String.length r, List.map Char.toCode (String.toList r) )

    else
        String.fromInt (sumOf r)


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        List.map (\( label, s ) -> Debug.log ("slice " ++ label) (sliceSum label s)) cases

                    _ =
                        List.map (\( label, s ) -> Debug.log ("ends " ++ label) (endsSum label s)) cases

                    _ =
                        List.map (\( label, s ) -> Debug.log ("reverse " ++ label) (reverseShown s)) cases
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
