module KernelValueCanonicalTest exposing (main)

{-| Polymorphic kernels used as function values make closures with the kinds of their Elm types
(plans/eco-span-02-canonical-kinds.md, G2, REP_CLOSURE_003), and Task and decoder constructors hold
an Int, Float or Char raw (G3).

`Compiler.PreMono.TypedKernelValues` rewrites `List.map Debug.todo …` into a lambda around a
saturated call, so no closure names the untyped `Elm_Kernel_Debug_todo`. `Json.Decode.null` selects a
typed variant, so its alias wrapper used as a value (`List.map D.null floats`) takes an `f64`, not a
boxed `a` as before. `Task.succeed`, `Task.fail`, `Json.Decode.succeed` and `Json.Decode.null` at Int
select their `_Int` variants, which take the value as an `i64`.
-}

-- BOXES: 0
-- CHECK: tasks: 47
-- CHECK: decoders: [1.5,2.5]
-- CHECK: succeed: Ok 9
-- CHECK: todo: 7
-- CHECK-MLIR: Elm_Kernel_Scheduler_succeed_Int
-- CHECK-MLIR: Elm_Kernel_Scheduler_fail_Int
-- CHECK-MLIR: Elm_Kernel_Json_succeed_Int
-- CHECK-MLIR: Elm_Kernel_Json_decodeNull_Int
-- CHECK-MLIR: @Json_Decode_null_{{.*}}(%arg0: f64) -> !eco.value
-- CHECK-MLIR-NOT: function = @Elm_Kernel_Debug_todo

import Json.Decode as D
import Task


type Msg
    = Got Int


ints : List Int
ints =
    List.range 1 3


floats : List Float
floats =
    [ 1.5, 2.5 ]


main : Program () () Msg
main =
    let
        decoders =
            List.map D.null floats
                |> List.filterMap (\d -> D.decodeString d "null" |> Result.toMaybe)

        todoOrSeven =
            if List.isEmpty ints then
                Debug.todo

            else
                \_ -> 7

        _ =
            Debug.log "decoders" decoders

        _ =
            Debug.log "succeed" (D.decodeString (D.oneOf [ D.null 8, D.succeed 9 ]) "1")

        _ =
            Debug.log "todo" (List.sum (List.map todoOrSeven [ "x" ]))
    in
    Platform.worker
        { init =
            \_ ->
                ( ()
                , Task.succeed 40
                    |> Task.andThen (\n -> Task.fail (n + 7))
                    |> Task.onError Task.succeed
                    |> Task.perform Got
                )
        , update =
            \(Got n) m ->
                let
                    _ =
                        Debug.log "tasks" n
                in
                ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
