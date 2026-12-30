module ListAppendKindTest exposing (main)

{-| `++` on lists must compile to an `eco.list.append` op that says how the elements are held.
Without that `kind` the back end calls the C++ append instead of expanding the op, which gives the
same list, so the printed results alone would not show it. The MLIR lines check for an append of
each kind: 1 for Int, 2 for Float, 3 for Char and 0 for the boxed elements of a list of Strings. The
other lines check the appended lists. The `++` sites are in functions of this module, and not in
`List.append`'s own body.
-}

-- CHECK: ints: [1,2,3,4]
-- CHECK: floats: [1.5,2.5]
-- CHECK: chars: ['a','b']
-- CHECK: strings: ["x","y"]
-- CHECK-MLIR: eco.list.append {{.*}}kind = 1
-- CHECK-MLIR: eco.list.append {{.*}}kind = 2
-- CHECK-MLIR: eco.list.append {{.*}}kind = 3
-- CHECK-MLIR: eco.list.append {{.*}}kind = 0


{-| Appends two lists of Ints. The two reversals leave the result as it is.
-}
joinInts : List Int -> List Int -> List Int
joinInts a b =
    List.reverse (a ++ b) |> List.reverse


{-| Appends two lists of Floats. The two reversals leave the result as it is.
-}
joinFloats : List Float -> List Float -> List Float
joinFloats a b =
    List.reverse (a ++ b) |> List.reverse


{-| Appends two lists of Chars. The two reversals leave the result as it is.
-}
joinChars : List Char -> List Char -> List Char
joinChars a b =
    List.reverse (a ++ b) |> List.reverse


{-| Appends two lists of Strings. The two reversals leave the result as it is.
-}
joinStrings : List String -> List String -> List String
joinStrings a b =
    List.reverse (a ++ b) |> List.reverse


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "ints" (joinInts [ 1, 2 ] [ 3, 4 ])

                    _ =
                        Debug.log "floats" (joinFloats [ 1.5 ] [ 2.5 ])

                    _ =
                        Debug.log "chars" (joinChars [ 'a' ] [ 'b' ])

                    _ =
                        Debug.log "strings" (joinStrings [ "x" ] [ "y" ])
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
