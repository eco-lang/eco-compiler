module BytesFusedCalleeTest exposing (main)

{-| A fused decoder applies a `Bytes.Decode.map` function that is a lambda or a partial application
without a generic apply (plans/eco-span-06-eta-expand.md D6): a lambda literal is applied in place, its
parameter bound to the value read and its captures to their values, and a partial application through the
call AbiCloning stamped. The decoders stay fused (they read with `eco.span.read`), and no function in the
program is applied generically (before plans/eco-span-06, both were `generic_apply`s of the closure). The
results are checked too.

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


add3 : Int -> Int -> Int
add3 a b =
    a + b + 3


scaledBy : Int -> Bytes -> Maybe Int
scaledBy k bytes =
    D.decode (D.map (\x -> x * k) D.unsignedInt8) bytes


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
