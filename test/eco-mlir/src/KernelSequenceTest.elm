module KernelSequenceTest exposing (main)

{-| Comparisons and String functions that the compiler emits as inline op sequences instead of
kernel calls must give the kernel's results, also at the edges where a sequence could differ
unnoticed. Some of the results are eco's and not those of Elm on JavaScript:

  - `pairs`, `lists`, `ops`: `compare`, `<`, `<=`, `>` and `>=` on pairs and lists of Floats that
    hold NaN. eco orders Floats totally: NaN equals NaN and is above every number, and -0 equals 0.
  - `ints`: `String.toInt` on Strings of 18 to 20 characters, around the 64-bit limits, where
    JavaScript's own arithmetic is inexact. The inline sequence reads at most 18 units, and a longer
    String goes to the kernel.
  - `strings`: `String.startsWith`, `String.toLower`, `String.cons` and `Char.toUpper`.

The MLIR lines check that no `Utils` comparison kernel is named, that the module has the NaN test
(`arith.cmpf uno`) and the op that turns a sign into an `Order` (`eco.int.cmp_order`), and that it
has ops of the String sequences: the test of a String's form, the test that UTF-8 Strings are
enabled, the inline allocation of a short UTF-8 String, and the copy of a range of units.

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


{-| NaN, written as a division.
-}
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
