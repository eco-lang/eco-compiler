module DebugValueKindTest exposing (main)

{-| `Debug.log`, `Debug.log label` and `Debug.toString` used as function values and returned from
another lambda build closures with the kinds of their Elm types (plans/eco-span-02-canonical-kinds.md,
P7, REP_CLOSURE_003).

`Compiler.PreMono.TypedDebugValues` turns each into a lambda around a saturated call. It used to give
that lambda freshened type variables, because `VarDebug` carried `Debug`'s generic annotation, and a
lambda returned from `\_ -> …` was never tied to its context: the inner lambdas were specialized as
`(!eco.value, !eco.value) -> !eco.value`, so `List.map3` got each `Float` and `Int` result boxed. The
`CHECK-MLIR` lines pin the raw signatures. The output was checked against Elm on node; its log order
differs from native, hence `CHECK-DAG`.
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
-- CHECK-MLIR-NOT: @DebugValueKindTest_{{[A-Za-z0-9_]+}}_$_{{[0-9]+}}_lambda_{{[0-9]+}}(%arg0: !eco.value, %arg1: !eco.value) -> !eco.value
-- CHECK-MLIR-NOT: @DebugValueKindTest_{{[A-Za-z0-9_]+}}_$_{{[0-9]+}}_lambda_{{[0-9]+}}(%arg0: !eco.value) -> !eco.value


ints : List Int
ints =
    [ 1, 2 ]


floats : List Float
floats =
    List.map3 (\_ -> Debug.log) ints [ "f", "g" ] [ 1.5, 2.5 ]


counts : List Int
counts =
    List.map3 (\_ -> Debug.log) ints [ "i", "j" ] [ 30, 40 ]


chars : List Char
chars =
    List.map2 (\_ -> Debug.log "c") ints [ 'x', 'y' ]


shown : List String
shown =
    List.map2 (\_ -> Debug.toString) ints [ 5, 6 ]


init : () -> ( (), Cmd () )
init _ =
    ( (), Cmd.none )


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
