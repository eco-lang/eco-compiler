module StringToIntTest exposing (main)

{-| eco compiles `String.toInt` to inline code for a flat String of 1 to 18 units, which has to
accept and refuse the same texts as elm/core. This program checks signs (`+5`, `-5`, `+`, `-`,
`+-5`, `--5`), leading zeros, spaces, other characters, `""`, a digit that is not ASCII, a String
with an `é`, a hexadecimal literal, and values of up to 15 digits.

Longer values are left out because JavaScript's own result is inexact near 2^53. They are in
`test/eco-mlir`'s `KernelSequenceTest`. The expected output is what Elm gives on node.

-}

-- CHECK: ints: [Just 5,Just -5,Just 5,Nothing,Nothing,Nothing,Nothing,Just 7,Nothing,Nothing,Nothing,Just 0,Nothing,Nothing,Nothing,Nothing,Just 1234567890,Just -123456789012345,Just 999999999999999,Nothing]


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "ints"
                            (List.map String.toInt
                                [ "5"
                                , "-5"
                                , "+5"
                                , "+"
                                , "-"
                                , "+-5"
                                , "--5"
                                , "007"
                                , " 5"
                                , "5 "
                                , "5a"
                                , "-0"
                                , ""
                                , "٣"
                                , "5é"
                                , "1.5"
                                , "1234567890"
                                , "-123456789012345"
                                , "999999999999999"
                                , "0x1F"
                                ]
                            )
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
