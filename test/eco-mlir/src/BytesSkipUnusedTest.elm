module BytesSkipUnusedTest exposing (main)

{-| A fused decoder that reads `Bytes.Decode.bytes n` only to skip it, `D.bytes n |> D.andThen (\_ -> ...)`,
with a constant length (`skipConst`) and with a length read from the input (`skipRead`). Nothing reads
the bytes, so the fused code moves the cursor with `eco.span.advance` instead of copying them out with
`eco.span.extract` (PR #54 part 2; plans/fused-encoder-item-bindings.md). The preceding bounds check
still fails a short input. The results are checked too.

-}

-- CHECK: const: Just 513
-- CHECK: read: Just 513
-- CHECK: short: Nothing
-- CHECK-MLIR: eco.span.advance
-- CHECK-MLIR-NOT: eco.span.extract

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E


skipConst : Bytes -> Maybe Int
skipConst bytes =
    D.decode (D.bytes 4 |> D.andThen (\_ -> D.unsignedInt16 BE)) bytes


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
