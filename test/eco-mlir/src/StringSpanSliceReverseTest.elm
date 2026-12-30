module StringSpanSliceReverseTest exposing (main)

{-| `String.slice` and `String.reverse` should compile to inline ops and not to kernel calls, which
would give the same results. The MLIR lines check that neither kernel is named, and that the ops are
there: `eco.span.extract`, which copies a short range, `eco.span.view`, for a long range of a String
that is not flat, and `eco.string.reverse`. The other lines check a slice of 3 units, the length of
a slice of 200 units, which is longer than the ranges that are copied, and the reversal of a String
with an astral Char.
-}

-- CHECK: short: "cde"
-- CHECK: long: 200
-- CHECK: reversed: "c😀ba"
-- CHECK-MLIR: eco.span.extract
-- CHECK-MLIR: eco.span.view
-- CHECK-MLIR: eco.string.reverse
-- CHECK-MLIR-NOT: Elm_Kernel_String_slice
-- CHECK-MLIR-NOT: Elm_Kernel_String_reverse


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    s =
                        String.repeat 30 "abcdefghij"

                    _ =
                        Debug.log "short" (String.slice 2 5 s)

                    _ =
                        Debug.log "long" (String.length (String.slice 10 210 s))

                    _ =
                        Debug.log "reversed" (String.reverse "ab\u{1F600}c")
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
