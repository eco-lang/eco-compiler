module StringToIntTest exposing (main)

{-| `String.toInt`, inline for flat Strings of 1 to 18 units since plans/eco-span-06-eta-expand.md E5:
signs (`+5`, `-5`, `+`, `-`, `+-5`, `--5`), leading zeros, spaces, other characters, `""`, non-ASCII
digits, a UTF-16 String, and 15-digit values (near 2^53 JavaScript's own result is inexact; longer values
are in `test/eco-mlir`'s `KernelSequenceTest`). Recorded from Elm on node.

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
