module ListTemplateCalleeTest exposing (main)

{-| The callback of a List template op (plans/eco-span-05) is named as its `callee` even when the
template's body holds no call of it: lambda-set specialization makes the call in elm/core's body direct
and the inliner pastes the callee in, so AbiCloning reads the callee from the callback parameter's type
(`listCallbacks`). Each fold here is called directly:

  - `(+)` and `(::)`, kernel functions, as the specialization that forwards to the kernel;
  - `Set.insert`, a global, as its specialization (`Set.fromList` is a `List.foldl`).

The results are checked too.

-}

-- CHECK: sum: 5050
-- CHECK: fsum: 10.5
-- CHECK: rev: [3,2,1]
-- CHECK: set: [1,2,3]
-- CHECK-MODE: optimized
-- CHECK-MLIR: "eco.list.foldl"({{[^)]*}}) <{callee = @Basics_add_$_{{[0-9]+}}, in_kinds = array<i64: 1>
-- CHECK-MLIR: "eco.list.foldl"({{[^)]*}}) <{callee = @Basics_add_$_{{[0-9]+}}, in_kinds = array<i64: 2>
-- CHECK-MLIR: "eco.list.foldl"({{[^)]*}}) <{callee = @List_cons_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.list.foldl"({{[^)]*}}) <{callee = @Set_insert_$_{{[0-9]+}}


import Set


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "sum" (List.foldl (+) 0 (List.range 1 100))

                    _ =
                        Debug.log "fsum" (List.foldl (+) 0 [ 1.5, 2, 3, 4 ])

                    _ =
                        Debug.log "rev" (List.foldl (::) [] [ 1, 2, 3 ])

                    _ =
                        Debug.log "set" (Set.toList (Set.fromList [ 3, 1, 2, 3 ]))
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
