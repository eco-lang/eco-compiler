module BytesSkipUnusedTest exposing (main)

{-| A decoder that reads `Bytes.Decode.bytes n` only to skip it, as in
`D.bytes n |> D.andThen (\_ -> ...)`, gives the value after the skipped bytes, and still fails when
there are too few bytes to skip.

`const` skips a constant 4 bytes, and `read` a length taken from the input. Both then read 513.
`short` has 2 bytes where 4 are to be skipped, and gives `Nothing`.


## eco

Nothing uses the skipped bytes, so the fused decoder need not copy them out. The CHECK-MLIR lines
assert that it moves the cursor with `eco.span.advance`, and that the program has no
`eco.span.extract`, which makes the copy.

-}

-- CHECK: const: Just 513
-- CHECK: read: Just 513
-- CHECK: short: Nothing
-- CHECK-MLIR: eco.span.advance
-- CHECK-MLIR-NOT: eco.span.extract

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E


{-| Skips 4 bytes and reads a big-endian 16-bit integer.
-}
skipConst : Bytes -> Maybe Int
skipConst bytes =
    D.decode (D.bytes 4 |> D.andThen (\_ -> D.unsignedInt16 BE)) bytes


{-| Reads a length from one byte, skips that many bytes and reads a big-endian 16-bit integer.
-}
skipRead : Bytes -> Maybe Int
skipRead bytes =
    D.decode (D.unsignedInt8 |> D.andThen (\n -> D.bytes n |> D.andThen (\_ -> D.unsignedInt16 BE))) bytes


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    bytes =
                        E.encode
                            (E.sequence
                                [ E.unsignedInt8 3
                                , E.unsignedInt8 9
                                , E.unsignedInt8 9
                                , E.unsignedInt8 9
                                , E.unsignedInt16 BE 513
                                ]
                            )

                    _ =
                        Debug.log "const" (skipConst bytes)

                    _ =
                        Debug.log "read" (skipRead bytes)

                    _ =
                        Debug.log "short" (skipConst (E.encode (E.unsignedInt16 BE 7)))
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
