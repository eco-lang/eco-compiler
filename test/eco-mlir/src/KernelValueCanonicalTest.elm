module KernelValueCanonicalTest exposing (main)

{-| A polymorphic kernel used as a function value must take and return Int, Float and Char raw, as
its Elm type at the use says, and not boxed; and a Task or a decoder made from an Int must hold it
raw. A mistake here can leave the results right and only cost allocations, so the test also allows
no boxed Int, Float or Char in the run (`BOXES`).

  - `todo`: `Debug.todo` is a value in one branch of an `if`. `Compiler.PreMono.TypedKernelValues`
    makes it a lambda around a full call, so no closure names the kernel itself.
  - `decoders`: `Json.Decode.null` is passed to `List.map` over Floats, so its specialization takes
    an `f64`.
  - `tasks`, `succeed`: `Task.succeed`, `Task.fail`, `Json.Decode.succeed` and `Json.Decode.null` at
    Int call the `_Int` variants of their kernels.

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


{-| `Got` carries the result of the Task that `init` performs.
-}
type Msg
    = Got Int


{-| A non-empty list, tested by `main` so that `Debug.todo` is not the branch taken.
-}
ints : List Int
ints =
    List.range 1 3


{-| The values the null decoders return.
-}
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
