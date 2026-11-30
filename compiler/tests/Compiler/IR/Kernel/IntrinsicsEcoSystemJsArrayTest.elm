module Compiler.IR.Kernel.IntrinsicsEcoSystemJsArrayTest exposing (suite)

{-| Tests that a call of the `JsArray` kernel on eco/system's own array type (`system-kernel-cpp/src/JsArray.elm`,
which calls `Elm.Kernel.JsArray`, plans/retire-jsarray2.md) gets the same array operations as one on elm/core's
`Elm.JsArray.JsArray`, with the element type read from eco/system's `JsArray` type: `unsafeGet`, `unsafeSet`,
`length`, `push`, `singleton`, `slice` and `appendN`. `unsafeInsert` and `removeIndex`, eco's additions to the
kernel, stay kernel calls.
-}

import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Kernel.Intrinsics as KernelIntrinsics
import Compiler.IR.Mono as Mono
import Expect
import Mlir.Mlir exposing (MlirType(..))
import Test exposing (Test, describe, test)


jsArrayOf : Mono.MonoType -> Mono.MonoType
jsArrayOf elt =
    Mono.mCustom (ModuleName.Canonical Pkg.ecoSystem "JsArray") "JsArray" [ elt ]


slotType : Mono.MonoType
slotType =
    Mono.mCustom (ModuleName.Canonical Pkg.ecoSystem "SeqDict") "Slot" [ Mono.MInt, Mono.MInt ]


callOf : String -> List Mono.MonoType -> Mono.MonoType -> Maybe (KernelIntrinsics.Intrinsic ())
callOf name argTypes resultType =
    KernelIntrinsics.kernelIntrinsicOn "JsArray" name (List.map (Tuple.pair ()) argTypes) resultType


suite : Test
suite =
    describe "Generate.MLIR.Intrinsics — JsArray on eco/system's array type"
        [ test "unsafeGet of a boxed element -> ArrayGet !eco.value" <|
            \_ ->
                callOf "unsafeGet" [ Mono.MInt, jsArrayOf slotType ] slotType
                    |> Expect.equal (Just (KernelIntrinsics.Operation (KernelIntrinsics.ArrayGet { elementMlirType = Types.ecoValue } () ())))
        , test "unsafeGet of an Int element -> ArrayGet i64" <|
            \_ ->
                callOf "unsafeGet" [ Mono.MInt, jsArrayOf Mono.MInt ] Mono.MInt
                    |> Expect.equal (Just (KernelIntrinsics.Operation (KernelIntrinsics.ArrayGet { elementMlirType = I64 } () ())))
        , test "unsafeSet -> ArraySet" <|
            \_ ->
                callOf "unsafeSet" [ Mono.MInt, slotType, jsArrayOf slotType ] (jsArrayOf slotType)
                    |> Expect.equal (Just (KernelIntrinsics.Operation (KernelIntrinsics.ArraySet { elementMlirType = Types.ecoValue } () () ())))
        , test "length -> ArrayLength" <|
            \_ ->
                callOf "length" [ jsArrayOf slotType ] Mono.MInt
                    |> Expect.equal (Just (KernelIntrinsics.Operation (KernelIntrinsics.ArrayLength ())))
        , test "push -> ArrayPush" <|
            \_ ->
                callOf "push" [ slotType, jsArrayOf slotType ] (jsArrayOf slotType)
                    |> Expect.equal (Just (KernelIntrinsics.Operation (KernelIntrinsics.ArrayPush { elementMlirType = Types.ecoValue } () ())))
        , test "slice -> ArraySlice" <|
            \_ ->
                callOf "slice" [ Mono.MInt, Mono.MInt, jsArrayOf slotType ] (jsArrayOf slotType)
                    |> Expect.equal (Just (KernelIntrinsics.Operation (KernelIntrinsics.ArraySlice () () ())))
        , test "unsafeInsert stays a kernel call" <|
            \_ -> callOf "unsafeInsert" [ Mono.MInt, slotType, jsArrayOf slotType ] (jsArrayOf slotType) |> Expect.equal Nothing
        , test "removeIndex stays a kernel call" <|
            \_ -> callOf "removeIndex" [ Mono.MInt, jsArrayOf slotType ] (jsArrayOf slotType) |> Expect.equal Nothing
        ]
