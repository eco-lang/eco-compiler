module Compiler.IR.Kernel.IntrinsicsListAppendTest exposing (suite)

{-| `++` on two lists is the `AppendList` intrinsic, which carries the lists' element slot kind
(`MonoAbi.slotKind`): code generation gives it to `eco.list.append` so the list template expands the append
instead of the C++ `ListOps::append` (plans/native-vs-js-gaps.md N1). Int and a `number` variable are 1,
Float 2, Char 3, and every other element type (String, a record, a list, a type variable) 0, as the list
templates' own `kindOf` gives them. `++` on Strings stays `AppendString`, and a String with a List is no
intrinsic.
-}

import Compiler.Core.TypeIds as TypeIds
import Compiler.IR.Kernel.Intrinsics as KernelIntrinsics
import Compiler.IR.Mono as Mono
import Expect
import Test exposing (Test, describe, test)


append : Mono.MonoType -> Mono.MonoType -> Maybe (KernelIntrinsics.Intrinsic ())
append x y =
    KernelIntrinsics.kernelIntrinsicOn "Utils" "append" [ ( (), x ), ( (), y ) ] x


listAppend : Int -> Maybe (KernelIntrinsics.Intrinsic ())
listAppend k =
    Just (KernelIntrinsics.Operation (KernelIntrinsics.AppendList { elemKind = k } () ()))


of_ : Mono.MonoType -> Maybe (KernelIntrinsics.Intrinsic ())
of_ elt =
    append (Mono.mList elt) (Mono.mList elt)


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
