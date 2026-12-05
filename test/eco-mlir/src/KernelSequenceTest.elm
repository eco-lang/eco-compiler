module KernelSequenceTest exposing (main)

{-| The kernels plans/eco-span-06-eta-expand.md's extension moves into MLIR, where eco's result differs from
JavaScript's, so the values here were recorded from eco's C++ kernels before the change:

  - `compare` and `<` on pairs and lists of Floats holding NaN: eco orders Floats totally (CGEN_086), NaN
    equal to NaN and above every number, part by part as `Utils.cpp` does;
  - `String.toInt` on 17 to 20 characters, around the 64-bit limits, where JavaScript's own arithmetic is
    inexact: the inline sequence takes 1 to 18 units, the kernel the rest.

The MLIR checks: no `compare` reaches the `Utils` kernels (the pairs and lists are compared inline: Float's
total order tests NaN with `arith.cmpf uno`, and the sign becomes an `Order` through `eco.int.cmp_order`),
and the String sequences are there (`eco.string.shape` starts each, `eco.span.copy` is `String.cons`'s). `String.cons`
tests that UTF-8 Strings are enabled and allocates its short UTF-8 leaf inline (`eco.small_u8`,
plans/native-vs-js-gaps.md N6).

-}

-- CHECK-MLIR-NOT: Elm_Kernel_Utils_compare
-- CHECK-MLIR-NOT: Elm_Kernel_Utils_cmp3
-- CHECK-MLIR: arith.cmpf uno
-- CHECK-MLIR: eco.int.cmp_order
-- CHECK-MLIR: eco.string.shape
-- CHECK-MLIR: eco.string.utf8_enabled
-- CHECK-MLIR: eco.small_u8
-- CHECK-MLIR: eco.span.copy
-- CHECK: pairs: [GT,GT,GT,LT,EQ,LT,EQ]
-- CHECK: lists: [GT,GT,LT,EQ,LT]
-- CHECK: ops: [[False,False,True,True],[True,True,False,False],[False,True,False,True]]
-- CHECK: ints: [Just 123456789012345678,Just -12345678901234567,Just 12345678901234567,Just -123456789012345678,Just 1234567890123456789,Just 9223372036854775807,Nothing,Just -9223372036854775808,Nothing,Nothing,Just 1,Just 1]
-- CHECK: strings: ([True,False],["abc"],(["abc"],['A','Z']))


nan : Float
nan =
    0 / 0


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "pairs"
                            (List.map2 compare
                                [ ( nan, 1 ), ( 1, nan ), ( nan, nan ), ( 0, 1 ), ( nan, 0 ), ( 1, 1 ), ( -0, 0 ) ]
                                [ ( 1, 1 ), ( 1, 1 ), ( nan, 0 ), ( -0, 2 ), ( nan, 0 ), ( nan, 1 ), ( 0, -0 ) ]
                            )

                    _ =
                        Debug.log "lists"
                            (List.map2 compare
                                [ [ nan ], [ 1, nan ], [], [ nan, 1 ], [ 1 / 0 ] ]
                                [ [ 1 ], [ 1, 2 ], [ nan ], [ nan, 1 ], [ nan ] ]
                            )

                    _ =
                        Debug.log "ops"
                            (List.map2 (\x y -> [ x < y, x <= y, x > y, x >= y ])
                                [ ( nan, 0 ), ( 0, 0 ), ( nan, nan ) ]
                                [ ( 1, 0 ), ( nan, 0 ), ( nan, nan ) ]
                            )

                    _ =
                        Debug.log "ints"
                            (List.map String.toInt
                                [ "123456789012345678"
                                , "-12345678901234567"
                                , "+12345678901234567"
                                , "-123456789012345678"
                                , "1234567890123456789"
                                , "9223372036854775807"
                                , "9223372036854775808"
                                , "-9223372036854775808"
                                , "-9223372036854775809"
                                , "99999999999999999999"
                                , "000000000000000001"
                                , "0000000000000000001"
                                ]
                            )

                    _ =
                        Debug.log "strings"
                            ( List.map (String.startsWith "ab") [ "abc", "xbc" ]
                            , List.map String.toLower [ "AbC" ]
                            , ( List.map (\c -> String.cons c "bc") [ 'a' ], List.map Char.toUpper [ 'a', 'Z' ] )
                            )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
