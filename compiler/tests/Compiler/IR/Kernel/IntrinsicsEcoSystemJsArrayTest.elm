module Compiler.IR.Kernel.IntrinsicsEcoSystemJsArrayTest exposing (suite)

{-| Tests that a call of the `JsArray` kernel on eco/system's own array type (`system-kernel-cpp/src/JsArray.elm`,
which calls `Elm.Kernel.JsArray`, plans/retire-jsarray2.md) gets the same array operations as one on elm/core's
`Elm.JsArray.JsArray`, with the element type read from eco/system's `JsArray` type: `unsafeGet`, `unsafeSet`,
`length`, `push`, `singleton`, `slice` and `appendN`. `unsafeInsert` and `removeIndex`, eco's additions to the
kernel, stay kernel calls.

The ones that build an array take its element type from an array argument or the result, `push` falling back on
its value, and decline for a type variable other than `number`, whose kind only the kernel can bind at run time
(plans/eco-span-03 follow-up 2).
-}

import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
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


typeVar : Mono.MonoType
typeVar =
    Mono.MVar (Id.succ TypeIds.firstMVarId) Mono.CEcoValue


numberVar : Mono.MonoType
numberVar =
    Mono.MVar (Id.succ TypeIds.firstMVarId) Mono.CNumber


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
                    |> Expect.equal (Just (KernelIntrinsics.Operation (KernelIntrinsics.ArraySlice { elementMlirType = Types.ecoValue } () () ())))
        , test "push takes the element type from the array, not the boxed value" <|
            \_ ->
                callOf "push" [ slotType, jsArrayOf Mono.MInt ] (jsArrayOf Mono.MInt)
                    |> Expect.equal (Just (KernelIntrinsics.Operation (KernelIntrinsics.ArrayPush { elementMlirType = I64 } () ())))
        , test "appendN of Floats -> ArrayAppendN f64" <|
            \_ ->
                callOf "appendN" [ Mono.MInt, jsArrayOf Mono.MFloat, jsArrayOf Mono.MFloat ] (jsArrayOf Mono.MFloat)
                    |> Expect.equal (Just (KernelIntrinsics.Operation (KernelIntrinsics.ArrayAppendN { elementMlirType = F64 } () () ())))
        , test "push onto an array of a type variable stays a kernel call (the kind is bound at run time)" <|
            \_ ->
                callOf "push" [ typeVar, jsArrayOf typeVar ] (jsArrayOf typeVar) |> Expect.equal Nothing
        , test "singleton of a type variable stays a kernel call" <|
            \_ ->
                callOf "singleton" [ typeVar ] (jsArrayOf typeVar) |> Expect.equal Nothing
        , test "slice of an array of a type variable stays a kernel call" <|
            \_ ->
                callOf "slice" [ Mono.MInt, Mono.MInt, jsArrayOf typeVar ] (jsArrayOf typeVar) |> Expect.equal Nothing
        , test "singleton of a number variable is an Int singleton" <|
            \_ ->
                callOf "singleton" [ numberVar ] (jsArrayOf numberVar)
                    |> Expect.equal (Just (KernelIntrinsics.Operation (KernelIntrinsics.ArraySingleton { elementMlirType = I64 } ())))
        , test "unsafeInsert stays a kernel call" <|
            \_ -> callOf "unsafeInsert" [ Mono.MInt, slotType, jsArrayOf slotType ] (jsArrayOf slotType) |> Expect.equal Nothing
        , test "removeIndex stays a kernel call" <|
            \_ -> callOf "removeIndex" [ Mono.MInt, jsArrayOf slotType ] (jsArrayOf slotType) |> Expect.equal Nothing
        ]
