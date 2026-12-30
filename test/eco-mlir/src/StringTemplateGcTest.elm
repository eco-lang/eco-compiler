module StringTemplateGcTest exposing (main)

{-| `String.map`, `String.filter`, `String.foldl` and `String.foldr` compile to loops that hold a
position in the String while they call the callback. If the callback allocates, a garbage collection
can move the String, and a loop that kept its old position could read the wrong memory. The
callbacks here build lists and Strings, over a String of 105,000 units with non-ASCII and astral
Chars, to make minor collections run inside the loops. Each line checks that the result equals the
same computation over the String's `List Char`, taken with `String.toList`, which in elm/core is
itself a `String.foldr`.
-}

-- CHECK: map: True
-- CHECK: filter: True
-- CHECK: foldl: True
-- CHECK: foldr: True


{-| 21 units: ASCII, a non-ASCII Char and an astral Char.
-}
chunk : String
chunk =
    String.repeat 4 "ab\u{00E9}d" ++ "xyz\u{1F600}"


{-| The String under test, `chunk` 5,000 times over.
-}
big : String
big =
    String.repeat 5000 chunk


{-| Returns 0 for a Char of one UTF-16 unit and 1 for an astral Char. It gets there through lists of
40 elements and a String, so that the callbacks allocate.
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
