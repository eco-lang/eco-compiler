module BytesFusedCalleeTest exposing (main)

{-| A fused decoder calls the function given to `Bytes.Decode.map` directly when that function is
known, rather than by a generic application of a closure, which would be slower and give the same
result.

In `scaledBy` the function is a lambda with a capture, and a CHECK-MLIR line asserts that its
multiplication stands in place, on the value read and the captured argument. In `plusThree` it is a
partial application of `add3`, and a CHECK-MLIR line asserts that `add3` is named as the function to
call. The others assert that there is a fused read and no `generic_apply`. The CHECK lines give the
two results.

-}

-- CHECK: lambda: Just 6
-- CHECK: pap: Just 6
-- CHECK-MODE: optimized
-- CHECK-MLIR: eco.span.read
-- CHECK-MLIR: eco.int.mul %value, %arg0 : i64
-- CHECK-MLIR: _fast_evaluator = @BytesFusedCalleeTest_add3_$_{{[0-9]+}}
-- CHECK-MLIR-NOT: "generic_apply"

import Bytes exposing (Bytes)
import Bytes.Decode as D
import Bytes.Encode as E


{-| Returns `a + b + 3`; the function that `plusThree` applies partially.
-}
add3 : Int -> Int -> Int
add3 a b =
    a + b + 3


{-| Reads one byte and multiplies it by `k`, with a lambda that captures `k`.
-}
scaledBy : Int -> Bytes -> Maybe Int
scaledBy k bytes =
    D.decode (D.map (\x -> x * k) D.unsignedInt8) bytes


{-| Reads one byte and applies the partial application `add3 a` to it.
-}
plusThree : Int -> Bytes -> Maybe Int
plusThree a bytes =
    D.decode (D.map (add3 a) D.unsignedInt8) bytes


main : Program () () ()
main =
    Platform.worker
        { init =
            \_ ->
                let
                    bytes =
                        E.encode (E.sequence [ E.unsignedInt8 2, E.unsignedInt8 3 ])

                    _ =
                        Debug.log "lambda" (scaledBy 3 bytes)

                    _ =
                        Debug.log "pap" (plusThree 1 bytes)
                in
                ( (), Cmd.none )
        , update = \_ m -> ( m, Cmd.none )
        , subscriptions = \_ -> Sub.none
        }
