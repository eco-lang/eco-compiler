module ListTemplateCalleeTest exposing (main)

{-| The op a `List` fold compiles to should name the function it folds with as its `callee`, so that
the back end can call it directly. If it does not, the fold applies a closure for each element and
still gives the same result. Lambda-set specialization and inlining can leave no call of the
callback in the fold's body, so `Compiler.MonoOpt.AbiCloning` reads the callee from the type of the
callback parameter.

The MLIR lines check the callees of four folds:

  - `(+)` at Int and at Float, and `(::)`: each is a kernel function, and the callee is a
    wrapper that is named after the kernel function and calls it;
  - `Set.insert`, folded with by `Set.fromList`.

The other lines check the results of the folds.

-}

-- CHECK: sum: 5050
-- CHECK: fsum: 10.5
-- CHECK: rev: [3,2,1]
-- CHECK: set: [1,2,3]
-- CHECK-MODE: optimized
-- CHECK-MLIR: "eco.list.foldl"({{[^)]*}}) <{callee = @Elm_Kernel_Basics_add_$_{{[0-9]+}}, in_kinds = array<i64: 1>
-- CHECK-MLIR: "eco.list.foldl"({{[^)]*}}) <{callee = @Elm_Kernel_Basics_add_$_{{[0-9]+}}, in_kinds = array<i64: 2>
-- CHECK-MLIR: "eco.list.foldl"({{[^)]*}}) <{callee = @Elm_Kernel_List_cons_$_{{[0-9]+}}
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
