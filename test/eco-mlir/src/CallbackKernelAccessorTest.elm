module CallbackKernelAccessorTest exposing (main)

{-| Core functions such as `sqrt`, `(+)` and `(::)`, and record accessors such as `.name`, give the
right results when passed as callbacks to `List`, `Array` and `String` functions.


## eco

A callback that is known at compile time can be called directly, without a generic closure call. A
callback that lost this would still give the right output, so the CHECK-MLIR lines check the
generated code. A _template_ here is an op such as `eco.list.map`, whose `callee` attribute names
the function it calls for each element.

  - `List.any isNaN`, `Array.map sqrt`, `Array.foldl (+)`, `String.map Char.toUpper` and
    `List.map2 (+)` pass a kernel function of elm/core. In the first three the template is in the
    called function, which gets the callback as a parameter, and it names a wrapper that is named
    after the kernel function. The other two calls are inlined into `main`, where the callback is
    in sight, and their templates name the Elm function.
  - `Array.toList` and `String.toList` are right folds with `(::)`. Their templates name the
    kernel's wrapper and `List.cons`, for the same reason.
  - `List.map .name` and `Array.map .name` pass an accessor, and the templates name the accessor's
    function.
  - `Array.filter isInfinite` calls its callback from a lambda inside elm/core, not from a template.
    It is covered by the CHECK-MLIR-NOT lines, which assert that the program has no generic
    application.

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
-- CHECK-MLIR: "eco.list.any"({{[^)]*}}) <{callee = @Elm_Kernel_Basics_isNaN_$_{{[0-9]+}}
-- CHECK-MLIR-NOT: "generic_apply"
-- CHECK-MLIR-NOT: "segmentation_unknown"
-- CHECK-MLIR: "eco.array.map"({{[^)]*}}) <{callee = @Elm_Kernel_Basics_sqrt_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.array.foldl"({{[^)]*}}) <{callee = @Elm_Kernel_Basics_add_$_{{[0-9]+}}
-- CHECK-MLIR: "eco.array.foldr"({{[^)]*}}) <{callee = @Elm_Kernel_List_cons_$_{{[0-9]+}}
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
