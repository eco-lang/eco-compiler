module CallbackKernelAccessorTest exposing (main)

{-| Kernel and accessor callbacks are called directly (plans/eco-span-06-eta-expand.md D1.1-D1.2), at
ordinary call sites inside elm/core's own Elm code and as template callees:

  - `List.any isNaN` and `Array.filter isInfinite`: `List.any` is a template since D3, which names the
    kernel's forwarding specialization; `isInfinite` is called by the lambda `Array.filter` gives `foldr`, an
    ordinary call site, which calls the forwarder directly, so its intrinsic is generated in place; nothing
    in the program is applied generically;
  - `Array.map sqrt`, `Array.foldl (+)`, `Array.toList` (`foldr (::)`), `String.map Char.toUpper`,
    `String.toList` (`String.foldr (::)`), `List.map2 (+)`: kernels given to call-site templates;
  - `List.map .name` and `Array.map .name`: an accessor, given to a template.

The results are checked too.

-}

-- CHECK: any: [False,True]
-- CHECK: filter: 1
-- CHECK: sqrt: [1,2,3]
-- CHECK: foldl: 10
-- CHECK: toList: [1,2,3]
-- CHECK: upper: "ABC"
-- CHECK: chars: ['a','b']
-- CHECK: map2: [11,22]
-- CHECK: names: [1,2]
-- CHECK: arrayNames: [3,4]
-- CHECK-MODE: optimized
-- CHECK-MLIR: "eco.list.any"({{[^)]*}}) <{callee = @Basics_isNaN_$_{{[0-9]+}}
-- CHECK-MLIR-NOT: "generic_apply"
-- CHECK-MLIR-NOT: "segmentation_unknown"
-- CHECK-MLIR: "eco.array.map"({{[^)]*}}) <{callee = @Basics_sqrt_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.array.foldl"({{[^)]*}}) <{callee = @Basics_add_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.array.foldr"({{[^)]*}}) <{callee = @List_cons_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.string.map"({{[^)]*}}) <{callee = @Char_toUpper_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.string.foldr"({{[^)]*}}) <{callee = @List_cons_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.list.map2"({{[^)]*}}) <{callee = @Basics_add_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.list.map"({{[^)]*}}) <{callee = @accessor_name_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.array.map"({{[^)]*}}) <{callee = @accessor_name_$_{{[0-9]+}}


import Array


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    floats =
                        [ 1, 4, 9 ]

                    _ =
                        Debug.log "any" [ List.any isNaN floats, List.any isNaN [ 0 / 0 ] ]

                    _ =
                        Debug.log "filter" (Array.length (Array.filter isInfinite (Array.fromList [ 1, 1 / 0, 2 ])))

                    _ =
                        Debug.log "sqrt" (Array.toList (Array.map sqrt (Array.fromList floats)))

                    _ =
                        Debug.log "foldl" (Array.foldl (+) 0 (Array.fromList [ 1, 2, 3, 4 ]))

                    _ =
                        Debug.log "toList" (Array.toList (Array.fromList [ 1, 2, 3 ]))

                    _ =
                        Debug.log "upper" (String.map Char.toUpper "abc")

                    _ =
                        Debug.log "chars" (String.toList "ab")

                    _ =
                        Debug.log "map2" (List.map2 (+) [ 1, 2 ] [ 10, 20 ])

                    _ =
                        Debug.log "names" (List.map .name [ { name = 1 }, { name = 2 } ])

                    _ =
                        Debug.log "arrayNames" (Array.toList (Array.map .name (Array.fromList [ { name = 3 }, { name = 4 } ])))
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
