module ListAppendKindTest exposing (main)

{-| `++` on lists reaches `eco.list.append` with the element slot kind (plans/native-vs-js-gaps.md N1), so
the list template expands it rather than the C++ `ListOps::append`: kind 1 for Int, 2 for Float, 3 for Char
and 0 for String, at `++` sites outside `List.append`'s own body. The results are checked too.

-}

-- CHECK: ints: [1,2,3,4]
-- CHECK: floats: [1.5,2.5]
-- CHECK: chars: ['a','b']
-- CHECK: strings: ["x","y"]
-- CHECK-MLIR: eco.list.append {{.*}}kind = 1
-- CHECK-MLIR: eco.list.append {{.*}}kind = 2
-- CHECK-MLIR: eco.list.append {{.*}}kind = 3
-- CHECK-MLIR: eco.list.append {{.*}}kind = 0


joinInts : List Int -> List Int -> List Int
joinInts a b =
    List.reverse (a ++ b) |> List.reverse


joinFloats : List Float -> List Float -> List Float
joinFloats a b =
    List.reverse (a ++ b) |> List.reverse


joinChars : List Char -> List Char -> List Char
joinChars a b =
    List.reverse (a ++ b) |> List.reverse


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
