module StringFoldConsGcTest exposing (main)

{-| `String.toList` is `String.foldr (::) []`. It and `String.foldl (::) []` compile to loops that
hold a position in the String while they call `(::)`, which allocates one list cell. The room for
that cell is reserved before the call, and reserving it can run a garbage collection that moves the
String, so the loop must find its position again in the String's new place.

The Strings here have 3,000 to 7,500 units, which is small enough for a collection to move them.
Under the default heap a collection seldom runs inside one of these loops, so the test fails for a
loop that keeps its old position only where the nursery is small, as in the gates that run with
`test/support/heap-tiny-nursery.json`.
-}

-- CHECK: toList: True
-- CHECK: foldl: True
-- CHECK: lambda: True
-- CHECK: wide: True
-- CHECK: rope: True


sizes : List Int
sizes =
    [ 3000, 4000, 4096, 5000, 6000, 7000, 7500 ]


{-| The Char at index `i` of an ASCII String under test.
-}
ascii : Int -> Char
ascii i =
    Char.fromCode (97 + modBy 26 i)


{-| The Char at index `i` of a String under test that has Greek letters and, at every 50th index, an
astral Char, which takes two UTF-16 units.
-}
wide : Int -> Char
wide i =
    if modBy 50 i == 49 then
        Char.fromCode (0x0001F600 + modBy 16 i)

    else
        Char.fromCode (0x03B1 + modBy 24 i)


{-| The first `n` Chars that `charAt` gives.
-}
charsOf : (Int -> Char) -> Int -> List Char
charsOf charAt n =
    List.map charAt (List.range 0 (n - 1))


{-| Whether `check` holds for a String of each of `sizes`, given the String's Chars.
-}
every : (Int -> Char) -> (List Char -> Bool) -> Bool
every charAt check =
    List.all (\n -> check (charsOf charAt n)) sizes


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "toList" (every ascii (\chars -> String.toList (String.fromList chars) == chars))

                    _ =
                        Debug.log "foldl"
                            (every ascii (\chars -> String.foldl (::) [] (String.fromList chars) == List.reverse chars))

                    _ =
                        Debug.log "lambda"
                            (every ascii
                                (\chars -> String.foldr (\c acc -> c :: acc) [] (String.fromList chars) == chars)
                            )

                    _ =
                        Debug.log "wide" (every wide (\chars -> String.toList (String.fromList chars) == chars))

                    _ =
                        Debug.log "rope"
                            (every ascii
                                (\chars ->
                                    String.toList (String.fromList chars ++ "-" ++ String.fromList chars)
                                        == (chars ++ ('-' :: chars))
                                )
                            )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
