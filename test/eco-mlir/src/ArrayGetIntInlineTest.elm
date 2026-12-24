module ArrayGetIntInlineTest exposing (main)

{-| `Array.get` on an `Array Int` of 0 to 39 at indices 3 and 35, summed.

## eco

`Array.get` on an `Array Int` compiles to an inline `eco.span.load` of the raw Int, not to a call of
the kernel `Elm_Kernel_JsArray_unsafeGet_Int`, which returns its element boxed. The sum would be
right either way, so the CHECK-MLIR lines assert that the load is there and the kernel is not.

-}

-- CHECK: sum: 38
-- CHECK-MLIR: eco.span.load {{.*}} published : !eco.span.cursor<array, int> -> i64
-- CHECK-MLIR-NOT: Elm_Kernel_JsArray_unsafeGet_Int

import Array
import Html exposing (text)


main =
    let
        arr =
            Array.initialize 40 identity

        total =
            Maybe.withDefault 0 (Array.get 3 arr) + Maybe.withDefault 0 (Array.get 35 arr)

        _ =
            Debug.log "sum" total
    in
    text "done"
