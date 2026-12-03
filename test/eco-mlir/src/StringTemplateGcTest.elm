module StringTemplateGcTest exposing (main)

{-| A String template whose callback allocates on every call (plans/eco-span-04 P4): `String.map`,
`String.filter`, `String.foldl` and `String.foldr` over a 100,000-unit String with non-ASCII and
astral Chars, each callback building a list and a String, so minor collections run inside the
loops. The cursor over the String is rebuilt after each call (BFOPS_039) and `map` / `filter`
build their results in the unit scratch, outside the heap. Each result is compared with the same
computation over the String's `List Char` (`String.toList` / `String.fromList`, no template).

-}

-- CHECK: map: True
-- CHECK: filter: True
-- CHECK: foldl: True
-- CHECK: foldr: True


chunk : String
chunk =
    String.repeat 4 "ab\u{00E9}d" ++ "xyz\u{1F600}"


big : String
big =
    String.repeat 5000 chunk


{-| 0, after allocating a 40-cell list and a String: enough to run minor collections inside
every template's loop.
-}
churn : Char -> Int
churn c =
    List.length (List.map (\i -> i + Char.toCode c) (List.range 1 40)) - 40 + String.length (String.fromChar c) - 1


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    chars =
                        String.toList big

                    f c =
                        Char.fromCode (Char.toCode c + churn c)

                    p c =
                        churn c == 0 && Char.toCode c > 98

                    step c acc =
                        acc + churn c + modBy 257 (Char.toCode c)

                    _ =
                        Debug.log "map" (String.map f big == String.fromList (List.map f chars))

                    _ =
                        Debug.log "filter" (String.filter p big == String.fromList (List.filter p chars))

                    _ =
                        Debug.log "foldl" (String.foldl step 0 big == List.foldl step 0 chars)

                    _ =
                        Debug.log "foldr" (String.foldr step 0 big == List.foldr step 0 chars)
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
