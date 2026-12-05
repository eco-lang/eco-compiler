module ParserSpanSequencesTest exposing (main)

{-| elm/parser's String kernels compile to span sequences and its `isSubChar` to the callback op
`eco.parser.is_sub_char` (plans/eco-span-04 P5): no call of those kernels is left.

-}

-- CHECK: parsed: Ok (42,255)
-- CHECK-MLIR: eco.span.read
-- CHECK-MLIR-NOT: @Elm_Kernel_Parser_isSubChar
-- CHECK-MLIR-NOT: @Elm_Kernel_Parser_isSubString
-- CHECK-MLIR-NOT: @Elm_Kernel_Parser_chompBase10
-- CHECK-MLIR-NOT: @Elm_Kernel_Parser_consumeBase16

import Parser exposing ((|.), (|=), Parser)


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
