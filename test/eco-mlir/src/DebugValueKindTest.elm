module DebugValueKindTest exposing (main)

{-| `Debug.log`, `Debug.log label` and `Debug.toString`, used as function values and returned from
another lambda, log and return the values they are given.

Each list below maps `\_ -> Debug.log`, or a similar lambda, over several lists, so the `Debug`
function is applied to arguments that the outer lambda does not name. The lines use `CHECK-DAG`
because the order of the log lines is not the same natively as in JavaScript.

## eco

`Compiler.PreMono.TypedDebugValues` turns each of these function values into a lambda around a full
call. That lambda must have the type of the place where it is used. With type variables of its own
it would take and return boxed values, and the Floats, Ints and Chars here would be boxed on the
way. The CHECK-MLIR lines assert lambdas that take and return a raw `f64`, `i64` and `i32`, and the
CHECK-MLIR-NOT lines that there is none of the same shape with boxed values only.

-}

-- CHECK-DAG: f: 1.5
-- CHECK-DAG: g: 2.5
-- CHECK-DAG: floats: 4
-- CHECK-DAG: i: 30
-- CHECK-DAG: j: 40
-- CHECK-DAG: counts: 70
-- CHECK-DAG: c: 'x'
-- CHECK-DAG: c: 'y'
-- CHECK-DAG: chars: "xy"
-- CHECK-DAG: shown: ["5","6"]
-- CHECK-MLIR: @DebugValueKindTest_{{[A-Za-z0-9_]+}}_$_{{[0-9]+}}_lambda_{{[0-9]+}}(%arg0: !eco.value, %arg1: f64) -> f64
-- CHECK-MLIR: @DebugValueKindTest_{{[A-Za-z0-9_]+}}_$_{{[0-9]+}}_lambda_{{[0-9]+}}(%arg0: !eco.value, %arg1: i64) -> i64
-- CHECK-MLIR: @DebugValueKindTest_{{[A-Za-z0-9_]+}}_$_{{[0-9]+}}_lambda_{{[0-9]+}}(%arg0: i32) -> i32
-- CHECK-MLIR-NOT: @DebugValueKindTest_{{[A-Za-z0-9_]+}}_$_{{[0-9]+}}_lambda_{{[A-Za-z0-9_]+}}(%arg0: !eco.value, %arg1: !eco.value) -> !eco.value
-- CHECK-MLIR-NOT: @DebugValueKindTest_{{[A-Za-z0-9_]+}}_$_{{[0-9]+}}_lambda_{{[A-Za-z0-9_]+}}(%arg0: !eco.value) -> !eco.value


{-| The list whose elements the mapped lambdas ignore.
-}
ints : List Int
ints =
    [ 1, 2 ]


{-| The Floats 1.5 and 2.5, logged as `f` and `g`. The map gives `Debug.log` both its arguments.
-}
floats : List Float
floats =
    List.map3 (\_ -> Debug.log) ints [ "f", "g" ] [ 1.5, 2.5 ]


{-| The Ints 30 and 40, logged as `i` and `j` in the same way as `floats`.
-}
counts : List Int
counts =
    List.map3 (\_ -> Debug.log) ints [ "i", "j" ] [ 30, 40 ]


{-| The Chars `'x'` and `'y'`, logged by `Debug.log "c"`.
-}
chars : List Char
chars =
    List.map2 (\_ -> Debug.log "c") ints [ 'x', 'y' ]


{-| The Ints 5 and 6 as written by `Debug.toString`.
-}
shown : List String
shown =
    List.map2 (\_ -> Debug.toString) ints [ 5, 6 ]


{-| Starts the program with no commands.
-}
init : () -> ( (), Cmd () )
init _ =
    ( (), Cmd.none )


{-| Leaves the model as it is.
-}
update : () -> () -> ( (), Cmd () )
update _ m =
    ( m, Cmd.none )


main : Program () () ()
main =
    let
        _ =
            Debug.log "floats" (List.sum floats)

        _ =
            Debug.log "counts" (List.sum counts)

        _ =
            Debug.log "chars" (String.fromList chars)

        _ =
            Debug.log "shown" shown
    in
    Platform.worker { init = init, update = update, subscriptions = always Sub.none }
