module StringTemplateTiersTest exposing (main)

{-| The call forms of the String span templates (plans/eco-span-04 P4): a saturated `String.foldl`,
`String.map` or `String.any` becomes its callback op (`eco.string.foldl`, ...) whose callback is

  - a known lambda with captures, called directly as its `$cap` clone;
  - a known global function, called directly as its specialization;
  - unknown, applied through the closure: each of two functions from a list.

No call of the String kernels is left. The results are checked too.

-}

-- CHECK: captured: 1467
-- CHECK: global: "bcd"
-- CHECK: unknown: ["ABC","bcd"]
-- CHECK: any: True
-- CHECK-MODE: optimized
-- CHECK-MLIR: "eco.string.foldl"({{[^)]*}}) <{callee = @StringTemplateTiersTest_{{[A-Za-z0-9_]+}}_$_{{[0-9]+}}_lambda_{{[0-9]+}}$cap
-- CHECK-MLIR: "eco.string.map"({{[^)]*}}) <{callee = @StringTemplateTiersTest_shift_{{[^,]*}}, result_kind = 3 : i64
-- CHECK-MLIR: "eco.string.map"({{[^)]*}}) <{result_kind = 3 : i64
-- CHECK-MLIR-NOT: @Elm_Kernel_String_foldl
-- CHECK-MLIR-NOT: @Elm_Kernel_String_map
-- CHECK-MLIR-NOT: @Elm_Kernel_String_any


bump : Char -> Char
bump c =
    Char.fromCode (Char.toCode c + 1)


{-| Only ever passed to `String.map` directly, so its lambda set at that call is a singleton (a
function also put in `fs` would share a set with the list's other members).
-}
shift : Char -> Char
shift c =
    Char.fromCode (Char.toCode c + 1)


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    s =
                        "abc"

                    k =
                        String.length s + 2

                    _ =
                        Debug.log "captured" (String.foldl (\c acc -> acc + Char.toCode c * k - 1) 0 s)

                    _ =
                        Debug.log "global" (String.map shift s)

                    fs =
                        [ Char.toUpper, bump ]

                    _ =
                        Debug.log "unknown" (List.map (\f -> String.map f s) fs)

                    _ =
                        Debug.log "any" (String.any (\c -> c == 'b') s)
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
