module StringTemplateTiersTest exposing (main)

{-| The op that `String.foldl`, `String.map` or `String.any` compiles to calls its callback directly
when the compiler knows which function it is, and through a closure when it does not. The results
are the same, so the MLIR lines check which form is used:

  - `captured`: a lambda with a captured variable. The fold names the lambda's `$cap` function,
    which takes the captures as arguments, as its `callee`.
  - `global`: a known top-level function. The map names its specialization as its `callee`.
  - `unknown`: each of two functions from a list. The map has no `callee`.

They also check that the kernels of the three functions are not named. The other lines check the
results, `any` included.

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


{-| Returns the next Char. It is passed to `String.map` only through the list `fs`.
-}
bump : Char -> Char
bump c =
    Char.fromCode (Char.toCode c + 1)


{-| Returns the next Char. Unlike `bump` it is passed to `String.map` directly and is not in `fs`,
so that the compiler knows it is the only function at that call.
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
