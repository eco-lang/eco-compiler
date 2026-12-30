module StringSliceReverseSpanTest exposing (main)

{-| `String.slice` (and `left`, `right`, `dropLeft`, `dropRight`, which call it) and
`String.reverse` on Strings of several shapes: ASCII (a UTF-8 form on eco), non-ASCII and astral
text (UTF-16, a surrogate pair being two units), a String over 128 units (where eco shares the range
instead of copying it), a slice of that one, and a longer String joined by `++`. Every pair of
indices from a list of negative, small, boundary and out-of-range ones is sliced.

The file has no lines of expected output, so a run shows only that the program ends normally. The
values it logs are meant to be compared with those of Elm on node.

Each `slice` and `ends` line folds the results for one String into one number, made from their
lengths and code points. `reverse` shows a short result in full and a long one as a number. Only
ASCII is printed. The contents of a slice that can hold a lone surrogate are left out: on node
`String.toList`, `foldl` and `reverse` pair a lone high surrogate with the unit after it (a
JavaScript quirk eco's kernels do not share), which would test that, not the slicing.

The case named `rope` was meant to be a rope, a String kept as a tree of its pieces. It is one on
the JVM, but in the native runtime its halves are too short for that, so no rope is sliced or
reversed there.

-}



{-| The Strings to slice and reverse, each with its label.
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


{-| The indices to slice at. They lie on both sides of 0, of 128 and of the ends of the shorter
Strings.
-}
indices : List Int
indices =
    [ -20000, -300, -130, -129, -128, -5, -1, 0, 1, 2, 3, 7, 127, 128, 129, 200, 260, 5000, 12000 ]


{-| Returns a checksum of a String: its length and its code points, position-weighted. The "astral"
case is checked by length only: a slice may cut one of its surrogate pairs, and on node
`String.foldl` pairs a lone high surrogate with the unit after it (a JavaScript quirk eco does not
share), which would test that rather than the slicing. Reading astral text through a String cursor
is tested by `test/span-codegen/span_string_cursor.mlir`.
-}
sumOf : String -> Int
sumOf s =
    String.foldl (\c ( i, acc ) -> ( i + 1, modBy 1000003 (acc * 31 + Char.toCode c + i) )) ( 0, String.length s ) s
        |> Tuple.second


{-| Returns one number that depends on the elements of `xs` and their order.
-}
fold : List Int -> Int
fold xs =
    List.foldl (\x acc -> modBy 9999991 (acc * 17 + x)) 7 xs


{-| Returns the `fold` of `check` over the slices of `s` at each pair of `indices`.
-}
sliceSum : String -> String -> Int
sliceSum label s =
    indices
        |> List.concatMap (\a -> List.map (\b -> check label (String.slice a b s)) indices)
        |> fold


{-| Returns the number that stands for the slice `t` of the case `label`: its length for the case
`astral`, and otherwise `sumOf t`.
-}
check : String -> String -> Int
check label t =
    if label == "astral" then
        String.length t

    else
        sumOf t


{-| Returns the `fold` of `check` over `left`, `right`, `dropLeft` and `dropRight` of `s` at each
index.
-}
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


{-| Returns the reverse of `s` as text: its length and code points when `s` is under 20 units, and
otherwise its `sumOf`.
-}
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
