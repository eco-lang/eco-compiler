module StringRopeLeavesTest exposing (main)

{-| A _rope_ is a long String held as a tree of flat pieces, its leaves. The ops that the String
functions with a callback compile to, and `String.reverse`, walk a rope leaf by leaf, so a surrogate
pair split across two leaves could be seen as two Chars instead of one. Each `++` in `cases` has an
operand of at least 18,000 units, which is long enough to give a rope and not a copy, so that a leaf
boundary falls where the test needs it:

  - `split`: the two halves of an astral Char, one at the end of a leaf and the other at the start
    of the next;
  - `mixed`: a lone high surrogate at the end of a UTF-16 leaf, then ASCII text, then UTF-16 text;
  - `loneEnd`: a lone high surrogate at the very end of the last leaf;
  - `loneStart`: a lone low surrogate at the very start of the first leaf;
  - `flat`: a short String with an astral Char, which is not a rope.

Each line prints whether the results agree with the same computations over `String.toList`. In
elm/core that is itself a `String.foldr`, so the comparison does not check `String.foldr`
independently.

-}

-- CHECK: split: True
-- CHECK: mixed: True
-- CHECK: loneEnd: True
-- CHECK: loneStart: True
-- CHECK: flat: True


{-| A String of one Char outside the Basic Multilingual Plane, held as a surrogate pair.
-}
astral : String
astral =
    "\u{1D11E}"


{-| The high surrogate of `astral`, alone.
-}
hi : String
hi =
    String.slice 0 1 astral


{-| The low surrogate of `astral`, alone.
-}
lo : String
lo =
    String.slice 1 2 astral


{-| 18,000 units that are not all ASCII.
-}
wide : String
wide =
    String.repeat 9000 "\u{00E9}b"


{-| 18,000 ASCII units.
-}
ascii : String
ascii =
    String.repeat 9000 "xy"


{-| The Strings to test, with their labels.
-}
cases : List ( String, String )
cases =
    [ ( "split", (wide ++ hi) ++ (lo ++ wide) )
    , ( "mixed", (wide ++ hi) ++ (ascii ++ wide) )
    , ( "loneEnd", wide ++ (wide ++ hi) )
    , ( "loneStart", (lo ++ wide) ++ wide )
    , ( "flat", "a\u{1D11E}b" )
    ]


{-| Converts Chars to their code points, so that lists are compared as numbers.
-}
codes : List Char -> List Int
codes cs =
    List.map Char.toCode cs


{-| Tells whether `String.foldl`, `foldr`, `map`, `filter`, `any`, `all` and `reverse` on `s` agree
with the `List` functions on its Chars. `shift` leaves the Chars from 0xD800 up as they are, lone
surrogates among them.
-}
agree : String -> Bool
agree s =
    let
        cs =
            String.toList s

        step c acc =
            modBy 1000003 (acc * 31 + Char.toCode c)

        shift c =
            if Char.toCode c < 0xD800 then
                Char.fromCode (Char.toCode c + 1)

            else
                c

        keep c =
            modBy 3 (Char.toCode c) /= 0
    in
    (String.foldl step 7 s == List.foldl step 7 cs)
        && (String.foldr step 7 s == List.foldr step 7 cs)
        && (codes (String.toList (String.map shift s)) == codes (List.map shift cs))
        && (codes (String.toList (String.filter keep s)) == codes (List.filter keep cs))
        && (String.any (\c -> Char.toCode c >= 0x10000) s == List.any (\c -> Char.toCode c >= 0x10000) cs)
        && (String.all (\c -> Char.toCode c < 0xDC00) s == List.all (\c -> Char.toCode c < 0xDC00) cs)
        && (codes (String.toList (String.reverse s)) == codes (List.reverse cs))
        && (String.length (String.map shift s) == String.length (String.fromList (List.map shift cs)))


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        List.map (\( label, s ) -> Debug.log label (agree s)) cases
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
