module DebugRawPrimitiveTest exposing (main)

{-| `Debug.log`, `Debug.toString` and `Debug.todo` at Int, Float, Char and an
erased wrapper over Int (plans/primitive-boxing-elimination.md step 7b): `eco.dbg`
takes the primitive raw (its kind passed with the type id), `Debug.toString`
calls `Elm_Kernel_Debug_toString_typed_Int` and its kin with the value raw, and
`Debug.todo` at a primitive result calls its own `_Int`/`_Float`/`_Char`
symbol, so a program using it at two result types compiles (F4). The todos are
in branches never taken. Nothing is boxed.

-}

-- BOXES: 0
-- CHECK: n: 42
-- CHECK: f: 2.5
-- CHECK: c: 'x'
-- CHECK: wrapped: Wrapped 7
-- CHECK: shown: "42 2.5 'x' Wrapped 7"
-- CHECK: picks: 3
-- CHECK-MLIR: @Elm_Kernel_Debug_toString_typed_Int
-- CHECK-MLIR: <{callee = @Elm_Kernel_Debug_todo_Float}> : (!eco.value) -> f64
-- CHECK-MLIR: <{callee = @Elm_Kernel_Debug_todo_Int}> : (!eco.value) -> i64

import Html


type Wrapped
    = Wrapped Int


myTodo : String -> a
myTodo msg =
    Debug.todo msg


pickI : Int -> Int
pickI n =
    if n > 100 then
        Debug.todo "too big"

    else
        n


pickF : Float -> Float
pickF x =
    if x > 100 then
        Debug.todo "too big"

    else
        x


pickS : String -> String
pickS s =
    if String.length s > 100 then
        myTodo "too long"

    else
        s


main =
    let
        _ =
            Debug.log "n" 42

        _ =
            Debug.log "f" 2.5

        _ =
            Debug.log "c" 'x'

        _ =
            Debug.log "wrapped" (Wrapped 7)

        _ =
            Debug.log "shown" (Debug.toString 42 ++ " " ++ Debug.toString 2.5 ++ " " ++ Debug.toString 'x' ++ " " ++ Debug.toString (Wrapped 7))

        _ =
            Debug.log "picks" (pickI 1 + round (pickF 1.0) + String.length (pickS "a"))
    in
    Html.text "done"
