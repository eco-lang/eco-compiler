module ParserSpanSequencesTest exposing (main)

{-| The compiler emits several of elm/parser's String kernels as span operations in place of kernel
calls, and `isSubChar` as the callback op `eco.parser.is_sub_char`. A parser gives the same result
either way, so a return to the calls would go unnoticed.

The program parses one text that needs a symbol, a decimal and a hexadecimal number and
`chompWhile`, and logs the result. The compiled code must read a span and hold no reference to the
kernels `isSubChar`, `isSubString`, `chompBase10` and `consumeBase16`.

-}

-- CHECK: parsed: Ok (42,255)
-- CHECK-MLIR: eco.span.read
-- CHECK-MLIR-NOT: @Elm_Kernel_Parser_isSubChar
-- CHECK-MLIR-NOT: @Elm_Kernel_Parser_isSubString
-- CHECK-MLIR-NOT: @Elm_Kernel_Parser_chompBase10
-- CHECK-MLIR-NOT: @Elm_Kernel_Parser_consumeBase16

import Parser exposing ((|.), (|=), Parser)


{-| A parser for two numbers in parentheses, the second of which may be hexadecimal.
-}
pair : Parser ( Int, Int )
pair =
    Parser.succeed Tuple.pair
        |. Parser.symbol "("
        |= Parser.int
        |. Parser.symbol ","
        |. Parser.chompWhile (\c -> c == ' ')
        |= Parser.number { int = Just identity, hex = Just identity, octal = Nothing, binary = Nothing, float = Nothing }
        |. Parser.symbol ")"


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    _ =
                        Debug.log "parsed" (Parser.run pair "(42,  0xFF)")
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
