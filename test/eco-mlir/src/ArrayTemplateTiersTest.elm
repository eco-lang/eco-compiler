module ArrayTemplateTiersTest exposing (main)

{-| The call forms of the JsArray span templates (plans/eco-span-03-jsarray.md, P2/P3): a
saturated `JsArray.map`, reached through `Array.map`, becomes an `eco.array.map` whose
callback is

  - a known lambda with captures, called directly as its `$cap` clone (`Array.map (\x -> x * k + j)`);
  - a known global function, called directly as its specialization (`Array.map double`);
  - unknown, applied through the closure: each of two functions from a list (`List.map (\f -> Array.map f arr) fs`).

No call of the `Elm_Kernel_JsArray_map` kernel is left. The sums are checked too.

-}

-- CHECK: captured: 4720
-- CHECK: double: 4680
-- CHECK: unknown: [2380,7140]
-- CHECK-MODE: optimized
-- CHECK-MLIR: "eco.array.map"({{[^)]*}}) <{callee = @ArrayTemplateTiersTest_{{[A-Za-z0-9_]+}}_$_{{[0-9]+}}_lambda_{{[0-9]+}}$cap, elem_kind = 1 : i64
-- CHECK-MLIR: "eco.array.map"({{[^)]*}}) <{callee = @ArrayTemplateTiersTest_double_{{[^,]*}}, elem_kind = 1 : i64
-- CHECK-MLIR: "eco.array.map"({{[^)]*}}) <{elem_kind = 1 : i64
-- CHECK-MLIR-NOT: @Elm_Kernel_JsArray_map

import Array exposing (Array)


arr : Array Int
arr =
    Array.initialize 40 (\i -> i * 3)


double : Int -> Int
double x =
    x * 2


main : Program () () ()
main =
    let
        k =
            Array.length arr // 40 + 1

        j =
            Array.length arr // 20 - 1

        sum a =
            Array.foldl (+) 0 a

        _ =
            Debug.log "captured" (sum (Array.map (\x -> x * k + j) arr))

        _ =
            Debug.log "double" (sum (Array.map double arr))

        fs =
            [ \x -> x + 1, \x -> x * 3 + 3 ]

        _ =
            Debug.log "unknown" (List.map (\f -> sum (Array.map f arr)) fs)
    in
    Platform.worker { init = \_ -> ( (), Cmd.none ), update = \_ m -> ( m, Cmd.none ), subscriptions = \_ -> Sub.none }
