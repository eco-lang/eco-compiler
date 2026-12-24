module ArrayTemplateTiersTest exposing (main)

{-| A saturated `JsArray.map`, reached through `Array.map`, compiles to the op `eco.array.map` in
place of a call of the `Elm_Kernel_JsArray_map` kernel. How the op calls the mapped function depends
on what is known about it, and falling back to a slower form would leave the results right.

The CHECK-MLIR lines look for three forms:

  - `captured`, a lambda that captures variables: the op names the lambda's `$cap` function, which
    takes the captures as arguments.
  - `double`, a top-level function: the op names its specialization.
  - `unknown`, a function taken from a list of two: the op names no function and applies the
    closure.

The CHECK-MLIR-NOT line asserts that the kernel does not appear. The other CHECK lines give the sum
of each mapped array.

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


{-| The multiples of 3 from 0 to 117.
-}
arr : Array Int
arr =
    Array.initialize 40 (\i -> i * 3)


{-| Returns twice `x`; the top-level function that is mapped.
-}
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
