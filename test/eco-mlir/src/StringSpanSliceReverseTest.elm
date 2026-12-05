module StringSpanSliceReverseTest exposing (main)

{-| `String.slice` and `String.reverse` compile to `eco.span` sequences (plans/eco-span-04 P3),
not kernel calls: a slice is `eco.span.extract` (a copy, at most 128 units) or `eco.span.view` (a
shared range) after inline index normalisation, and a reverse is `eco.string.reverse`,
which the back end expands over the String's leaves (`read_char_back`, `write_char`).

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
