module Compiler.IR.Kernel.IntrinsicsEcoSystemJsArrayTest exposing (suite)

{-| elm/core and eco/system each have a type `JsArray`, and both use the kernel
`Elm.Kernel.JsArray`. Most inline array operations have to know the element type, which decides
whether a slot is unboxed, and it is read from the array's type. These tests check that
`KernelIntrinsics.kernelIntrinsicOn` reads it from eco/system's type
(`system-kernel/src/JsArray.elm`) too. If it did not, calls could be left to the kernel, or an
element be stored in the wrong form.

What the tests establish:

  - `unsafeGet`, `unsafeSet`, `length`, `push` and `slice` on an array of a custom type become array
    operations with boxed elements, or, for `length`, without an element type.
  - `unsafeGet` on an array of Int has `i64` elements, and `appendN` on arrays of Float `f64`.
  - `push` takes the element type from the array: a boxed value pushed onto an array of Int gives
    `i64`.
  - `push`, `singleton` and `slice` at a type variable are declined, which leaves a kernel call,
    because the element's kind is known only at run time.
  - `singleton` at a `number` type variable has `i64` elements.
  - `unsafeInsert` and `removeIndex` are declined.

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


{-| Returns eco/system's `JsArray` type with elements of type `elt`.
-}
jsArrayOf : Mono.MonoType -> Mono.MonoType
jsArrayOf elt =
    Mono.mCustom (ModuleName.Canonical Pkg.ecoSystem "JsArray") "JsArray" [ elt ]


{-| A custom type, whose values are boxed.
-}
slotType : Mono.MonoType
slotType =
    Mono.mCustom (ModuleName.Canonical Pkg.ecoSystem "SeqDict") "Slot" [ Mono.MInt, Mono.MInt ]


{-| A type variable that is not a `number`.
-}
typeVar : Mono.MonoType
typeVar =
    Mono.MVar (Id.succ TypeIds.firstMVarId) Mono.CEcoValue


{-| A `number` type variable.
-}
numberVar : Mono.MonoType
numberVar =
    Mono.MVar (Id.succ TypeIds.firstMVarId) Mono.CNumber


{-| Asks for the intrinsic of a call of the `JsArray` kernel function `name`, with `()` for each
operand.
-}
callOf : String -> List Mono.MonoType -> Mono.MonoType -> Maybe (KernelIntrinsics.Intrinsic ())
callOf name argTypes resultType =
    KernelIntrinsics.kernelIntrinsicOn "JsArray" name (List.map (Tuple.pair ()) argTypes) resultType


{-| The tests listed in the module docstring.
-}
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
