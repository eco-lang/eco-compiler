module StringRopeLeavesTest exposing (main)

{-| The String templates over ropes (plans/eco-span-04, follow-up "loop over rope leaves without
flattening"): each template walks a rope's leaves in place, and must see every Char once, as Elm does,
when a surrogate pair is split across two leaves. Each rope is built with `++` from operands of at
least 16 Ki units, so that `++` makes a rope whose leaf boundary falls where the test puts it:

  - `split`: the two halves of an astral Char (each made with `String.slice`, so each a lone
    surrogate) at the end of one leaf and the start of the next;
  - `mixed`: a UTF-16 leaf ending in a split high surrogate, then a pure-ASCII leaf, then UTF-16;
  - `loneEnd`: a lone high surrogate at the very end of the last leaf;
  - `loneStart`: a lone low surrogate at the very start of the first leaf.

Every result is compared with the same computation over `String.toList`, which reads ropes through the
kernel; each line prints whether all templates agreed.

-}

-- CHECK: split: True
-- CHECK: mixed: True
-- CHECK: loneEnd: True
-- CHECK: loneStart: True
-- CHECK: flat: True


astral : String
astral =
    "\u{1D11E}"


hi : String
hi =
    String.slice 0 1 astral


lo : String
lo =
    String.slice 1 2 astral


wide : String
wide =
    String.repeat 9000 "\u{00E9}b"


ascii : String
ascii =
    String.repeat 9000 "xy"


cases : List ( String, String )
cases =
    [ ( "split", (wide ++ hi) ++ (lo ++ wide) )
    , ( "mixed", (wide ++ hi) ++ (ascii ++ wide) )
    , ( "loneEnd", wide ++ (wide ++ hi) )
    , ( "loneStart", (lo ++ wide) ++ wide )
    , ( "flat", "a\u{1D11E}b" )
    ]


codes : List Char -> List Int
codes cs =
    List.map Char.toCode cs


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
