module DebugValueTypedTest exposing (main)

{-| `Debug.toString` mapped over a list of a custom type, and `Debug.log "logged"` mapped over
another, print the constructors by name.

## eco

Printing a constructor's name needs the type of the value, which a closure over the kernel function
`Elm_Kernel_Debug_toString` does not have: it would print `Ctor0` for `Leaf`. The compiler therefore
turns a `Debug` function used as a value into a lambda around a full call, which is given the type.
The CHECK-MLIR lines assert that the program uses `Elm_Kernel_Debug_toString_typed` and not the
kernel function without a type.

-}

-- CHECK: shown: ["Leaf 1","Node"]
-- CHECK: logged: Leaf 2
-- CHECK-MLIR: Elm_Kernel_Debug_toString_typed
-- CHECK-MLIR-NOT: sym_name = "Elm_Kernel_Debug_toString"
-- CHECK-MLIR-NOT: @Elm_Kernel_Debug_toString,

import Html exposing (text)


{-| A type with one constructor that has a field and one that has none.
-}
type Tree
    = Leaf Int
    | Node


main =
    let
        _ =
            Debug.log "shown" (List.map Debug.toString [ Leaf 1, Node ])

        _ =
            List.map (Debug.log "logged") [ Leaf 2 ]
    in
    text "done"
