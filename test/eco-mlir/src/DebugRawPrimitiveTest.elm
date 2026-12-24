module DebugRawPrimitiveTest exposing (main)

{-| `Debug.log` and `Debug.toString` print an Int, a Float, a Char and a constructor around an Int
as Elm writes them, and `Debug.todo` can stand in branches of type Int, Float and String.

The branches with a `Debug.todo` are not taken: `picks` adds the results of the other branches,
1, 1 and 1.


## eco

Int, Float and Char values are passed to `Debug.log` and `Debug.toString` as raw numbers, and so is
`Wrapped 7`, which is represented as its Int. The CHECK-MLIR lines assert that a variant of
`Debug.toString` taking a raw Int is used, and variants of `Debug.todo` returning a raw Float and a
raw Int. `Debug.todo` needs a symbol for each of these result types, because one symbol cannot be
declared with two, and a program that uses it at both must compile. The BOXES line allows no boxed
Int, Float or Char at all.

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


{-| A single constructor around an Int, which must still be printed with its name.
-}
type Wrapped
    = Wrapped Int


{-| Calls `Debug.todo` at a result type that each caller chooses.
-}
myTodo : String -> a
myTodo msg =
    Debug.todo msg


{-| Returns `n`, with a `Debug.todo` of type Int in the branch not taken.
-}
pickI : Int -> Int
pickI n =
    if n > 100 then
        Debug.todo "too big"

    else
        n


{-| Returns `x`, with a `Debug.todo` of type Float in the branch not taken.
-}
pickF : Float -> Float
pickF x =
    if x > 100 then
        Debug.todo "too big"

    else
        x


{-| Returns `s`, with `myTodo` at type String in the branch not taken.
-}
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
