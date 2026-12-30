module Compiler.IR.Kernel.IntrinsicsBitmapTest exposing (suite)

{-| A call of eco/system's `Bitmap` kernel (`system-kernel/src/Bitmap.elm`) gives the same result
whether it is compiled to an integer operation or to a kernel call, so a change that lost the
operations would not show in what a program computes. These tests check the part of
`KernelIntrinsics.kernelIntrinsicOn` that chooses them.

`index` of two Ints becomes `eco.int.bitmap_index`, and `popCount32` of an Int becomes
`eco.int.popcount32`. Declined, which leaves a kernel call, are `index` with one argument, `index`
of a Float, `popCount32` of a `number` type variable, and a name the kernel does not have.

-}

import Compiler.Core.TypeIds as TypeIds
import Compiler.IR.Kernel.Intrinsics as KernelIntrinsics
import Compiler.IR.Mono as Mono
import Expect
import Test exposing (Test, describe, test)


{-| Asks for the intrinsic of a call of the `Bitmap` kernel function `name` that returns an Int,
with `()` for each operand.
-}
callOf : String -> List Mono.MonoType -> Maybe (KernelIntrinsics.Intrinsic ())
callOf name argTypes =
    KernelIntrinsics.kernelIntrinsicOn "Bitmap" name (List.map (Tuple.pair ()) argTypes) Mono.MInt


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Generate.MLIR.Intrinsics — Bitmap"
        [ test "index of two Ints -> eco.int.bitmap_index" <|
            \_ ->
                callOf "index" [ Mono.MInt, Mono.MInt ]
                    |> Expect.equal (Just (KernelIntrinsics.Operation (KernelIntrinsics.BinaryInt { op = "eco.int.bitmap_index" } () ())))
        , test "popCount32 of an Int -> eco.int.popcount32" <|
            \_ ->
                callOf "popCount32" [ Mono.MInt ]
                    |> Expect.equal (Just (KernelIntrinsics.Operation (KernelIntrinsics.UnaryInt { op = "eco.int.popcount32" } ())))
        , test "index with one argument is declined" <|
            \_ -> callOf "index" [ Mono.MInt ] |> Expect.equal Nothing
        , test "index of a Float is declined" <|
            \_ -> callOf "index" [ Mono.MFloat, Mono.MInt ] |> Expect.equal Nothing
        , test "popCount32 of a number type variable is declined" <|
            \_ -> callOf "popCount32" [ Mono.MVar TypeIds.firstMVarId Mono.CNumber ] |> Expect.equal Nothing
        , test "an unknown Bitmap function is declined" <|
            \_ -> callOf "count" [ Mono.MInt ] |> Expect.equal Nothing
        ]
