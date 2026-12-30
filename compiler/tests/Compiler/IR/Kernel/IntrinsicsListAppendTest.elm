module Compiler.IR.Kernel.IntrinsicsListAppendTest exposing (suite)

{-| `++` on two lists becomes the intrinsic `AppendList`, which carries the slot kind of the
elements: how an element is stored in a list cell. A wrong kind could make compiled code read a
raw number as a boxed value, or the reverse. These tests check the kind that
`KernelIntrinsics.kernelIntrinsicOn` gives, which is that of `Compiler.IR.Mono.Abi.slotKind`.

The kind is 1 for Int and for a `number` type variable, 2 for Float and 3 for Char. It is 0,
boxed, for a String, a list, a tuple and any other type variable. `++` on two Strings is
`AppendString`, and a String with a List gives no intrinsic.

-}

import Compiler.Core.TypeIds as TypeIds
import Compiler.IR.Kernel.Intrinsics as KernelIntrinsics
import Compiler.IR.Mono as Mono
import Expect
import Test exposing (Test, describe, test)


{-| Asks for the intrinsic of `++` on operands of types `x` and `y`, with `()` for each operand.
-}
append : Mono.MonoType -> Mono.MonoType -> Maybe (KernelIntrinsics.Intrinsic ())
append x y =
    KernelIntrinsics.kernelIntrinsicOn "Utils" "append" [ ( (), x ), ( (), y ) ] x


{-| The answer expected for two lists whose elements have the slot kind `k`.
-}
listAppend : Int -> Maybe (KernelIntrinsics.Intrinsic ())
listAppend k =
    Just (KernelIntrinsics.Operation (KernelIntrinsics.AppendList { elemKind = k } () ()))


{-| Asks for the intrinsic of `++` on two lists with elements of type `elt`.
-}
of_ : Mono.MonoType -> Maybe (KernelIntrinsics.Intrinsic ())
of_ elt =
    append (Mono.mList elt) (Mono.mList elt)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "KernelIntrinsics: ++ on lists carries the element slot kind"
        [ test "Int, Float, Char" <|
            \_ ->
                [ of_ Mono.MInt, of_ Mono.MFloat, of_ Mono.MChar ]
                    |> Expect.equal [ listAppend 1, listAppend 2, listAppend 3 ]
        , test "a number variable is an Int" <|
            \_ ->
                of_ (Mono.MVar TypeIds.firstMVarId Mono.CNumber) |> Expect.equal (listAppend 1)
        , test "String, list, tuple and other type variables are boxed" <|
            \_ ->
                [ of_ Mono.MString
                , of_ (Mono.mList Mono.MInt)
                , of_ (Mono.mTuple (Mono.T2 Mono.MInt Mono.MInt))
                , of_ (Mono.MVar TypeIds.firstMVarId Mono.CEcoValue)
                ]
                    |> Expect.equal [ listAppend 0, listAppend 0, listAppend 0, listAppend 0 ]
        , test "Strings stay AppendString; a String with a List is no intrinsic" <|
            \_ ->
                ( append Mono.MString Mono.MString, append Mono.MString (Mono.mList Mono.MInt) )
                    |> Expect.equal ( Just (KernelIntrinsics.Operation (KernelIntrinsics.AppendString () ())), Nothing )
        ]
