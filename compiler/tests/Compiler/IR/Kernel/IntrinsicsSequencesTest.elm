module Compiler.IR.Kernel.IntrinsicsSequencesTest exposing (suite)

{-| Some kernel calls are compiled to a sequence of inline ops, which can still call the kernel for
inputs that they do not handle. A call that wrongly got none would only be slower, and one that
wrongly got one could read values in the wrong form. These tests check for which calls
`KernelIntrinsics.kernelIntrinsicOn` gives `CompositeCompare`, `StringAffix`, `CharCase`,
`StringCase`, `StringToInt` and `StringCons`, and that `mayCallKernel` is True for these six and
False for three single operations. They also check that `Char.toLocaleUpper` stays a kernel call.

`CompositeCompare` is an ordering or `compare` on two tuples or lists. It is for types whose
leaves are Int, Float, Char or String, with at most 8 leaves and lists nested at most 2 deep. A
type with a type variable in it is declined, because a `List a` may hold unboxed elements, which
code made for a boxed element would misread. The tests check both limits, a type variable, a Bool
and a unit leaf, and operands of two different types. They also check that Ints keep their own
intrinsics and that `==` on a pair is a `ValueEq`. A declined call stays a kernel call.

The operands are `()`, since the choice is made by types alone. `Compiler.GenerateMlir.Expr` then
admits `CompositeCompare` only for operands that are already `!eco.value`, which is not exercised
here.

-}

import Compiler.Core.TypeIds as TypeIds
import Compiler.IR.Kernel.Intrinsics as KernelIntrinsics
import Compiler.IR.Mono as Mono
import Expect
import Test exposing (Test, describe, test)


{-| Returns the type `( a, b )`.
-}
pair : Mono.MonoType -> Mono.MonoType -> Mono.MonoType
pair a b =
    Mono.mTuple (Mono.T2 a b)


{-| Returns the type `( a, b, c )`.
-}
triple : Mono.MonoType -> Mono.MonoType -> Mono.MonoType -> Mono.MonoType
triple a b c =
    Mono.mTuple (Mono.T3 a b c)


{-| Returns the operation that a call of the `Utils` kernel function `name` on values of types `x`
and `y` becomes, or `Nothing`.
-}
utils : String -> Mono.MonoType -> Mono.MonoType -> Maybe (KernelIntrinsics.Operation ())
utils name x y =
    case KernelIntrinsics.kernelIntrinsicOn "Utils" name [ ( (), x ), ( (), y ) ] Mono.MBool of
        Just (KernelIntrinsics.Operation op) ->
            Just op

        _ ->
            Nothing


{-| The answer expected for `op` (`"compare"`, `"lt"`, `"le"`, `"gt"` or `"ge"`) on two values of
type `ty`.
-}
composite : String -> Mono.MonoType -> Maybe (KernelIntrinsics.Operation ())
composite op ty =
    Just (KernelIntrinsics.CompositeCompare { op = op, ty = ty } () ())


{-| Returns the operation that a call of the kernel function `home`.`name` on arguments of `types`
becomes, or `Nothing`.
-}
kernel : String -> String -> List Mono.MonoType -> Maybe (KernelIntrinsics.Operation ())
kernel home name types =
    case KernelIntrinsics.kernelIntrinsicOn home name (List.map (\t -> ( (), t )) types) Mono.MBool of
        Just (KernelIntrinsics.Operation op) ->
            Just op

        _ ->
            Nothing


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "KernelIntrinsics sequences (plans/eco-span-06 extension)"
        [ describe "CompositeCompare"
            [ test "compare on a pair of Ints" <|
                \_ ->
                    utils "compare" (pair Mono.MInt Mono.MInt) (pair Mono.MInt Mono.MInt)
                        |> Expect.equal (composite "compare" (pair Mono.MInt Mono.MInt))
            , test "each ordering on a list of Strings" <|
                \_ ->
                    List.map (\n -> utils n (Mono.mList Mono.MString) (Mono.mList Mono.MString)) [ "lt", "le", "gt", "ge" ]
                        |> Expect.equal (List.map (\n -> composite n (Mono.mList Mono.MString)) [ "lt", "le", "gt", "ge" ])
            , test "a triple of every leaf kind, nested in a list" <|
                \_ ->
                    let
                        ty =
                            Mono.mList (triple Mono.MFloat Mono.MChar (pair Mono.MString Mono.MInt))
                    in
                    utils "compare" ty ty |> Expect.equal (composite "compare" ty)
            , test "lists nested two deep are admitted, three deep declined" <|
                \_ ->
                    let
                        two =
                            Mono.mList (Mono.mList Mono.MInt)

                        three =
                            Mono.mList two
                    in
                    ( utils "compare" two two, utils "compare" three three )
                        |> Expect.equal ( composite "compare" two, Nothing )
            , test "8 leaves are admitted, 9 declined" <|
                \_ ->
                    let
                        four =
                            pair (pair Mono.MInt Mono.MInt) (pair Mono.MInt Mono.MInt)

                        eight =
                            pair four four

                        nine =
                            triple four four Mono.MInt
                    in
                    ( utils "compare" eight eight, utils "compare" nine nine )
                        |> Expect.equal ( composite "compare" eight, Nothing )
            , test "a type variable anywhere is declined" <|
                \_ ->
                    let
                        ty =
                            Mono.mList (pair Mono.MInt (Mono.MVar TypeIds.firstMVarId Mono.CEcoValue))
                    in
                    utils "compare" ty ty |> Expect.equal Nothing
            , test "a non-comparable leaf (Bool, unit) is declined" <|
                \_ ->
                    ( utils "compare" (pair Mono.MInt Mono.MBool) (pair Mono.MInt Mono.MBool)
                    , utils "lt" (Mono.mList Mono.MUnit) (Mono.mList Mono.MUnit)
                    )
                        |> Expect.equal ( Nothing, Nothing )
            , test "two different types are declined" <|
                \_ ->
                    utils "compare" (pair Mono.MInt Mono.MInt) (pair Mono.MInt Mono.MFloat)
                        |> Expect.equal Nothing
            , test "scalars keep their own intrinsics" <|
                \_ ->
                    ( utils "compare" Mono.MInt Mono.MInt, utils "lt" Mono.MInt Mono.MInt )
                        |> Expect.equal
                            ( Just (KernelIntrinsics.CompareToOrder { kind = KernelIntrinsics.CompareIntKind } () ())
                            , Just (KernelIntrinsics.IntComparison { op = "eco.int.lt" } () ())
                            )
            , test "equality is not a composite compare" <|
                \_ ->
                    utils "equal" (pair Mono.MInt Mono.MInt) (pair Mono.MInt Mono.MInt)
                        |> Expect.equal (Just (KernelIntrinsics.ValueEq { negate = False } () ()))
            ]
        , describe "String and Char sequences"
            [ test "startsWith and endsWith on two Strings" <|
                \_ ->
                    ( kernel "String" "startsWith" [ Mono.MString, Mono.MString ], kernel "String" "endsWith" [ Mono.MString, Mono.MString ] )
                        |> Expect.equal
                            ( Just (KernelIntrinsics.StringAffix { suffix = False } () ())
                            , Just (KernelIntrinsics.StringAffix { suffix = True } () ())
                            )
            , test "toUpper and toLower on a String and on a Char" <|
                \_ ->
                    [ kernel "String" "toUpper" [ Mono.MString ]
                    , kernel "String" "toLower" [ Mono.MString ]
                    , kernel "Char" "toUpper" [ Mono.MChar ]
                    , kernel "Char" "toLower" [ Mono.MChar ]
                    ]
                        |> Expect.equal
                            [ Just (KernelIntrinsics.StringCase { upper = True } ())
                            , Just (KernelIntrinsics.StringCase { upper = False } ())
                            , Just (KernelIntrinsics.CharCase { upper = True } ())
                            , Just (KernelIntrinsics.CharCase { upper = False } ())
                            ]
            , test "toInt on a String and cons of a Char on a String" <|
                \_ ->
                    ( kernel "String" "toInt" [ Mono.MString ], kernel "String" "cons" [ Mono.MChar, Mono.MString ] )
                        |> Expect.equal ( Just (KernelIntrinsics.StringToInt ()), Just (KernelIntrinsics.StringCons () ()) )
            , test "Char.toLocaleUpper stays a kernel call" <|
                \_ ->
                    kernel "Char" "toLocaleUpper" [ Mono.MChar ] |> Expect.equal Nothing
            ]
        , describe "mayCallKernel"
            [ test "is True for the sequences and False for the single operations" <|
                \_ ->
                    ( List.map KernelIntrinsics.mayCallKernel
                        [ KernelIntrinsics.CompositeCompare { op = "lt", ty = Mono.mList Mono.MInt } () ()
                        , KernelIntrinsics.StringAffix { suffix = False } () ()
                        , KernelIntrinsics.CharCase { upper = True } ()
                        , KernelIntrinsics.StringCase { upper = False } ()
                        , KernelIntrinsics.StringToInt ()
                        , KernelIntrinsics.StringCons () ()
                        ]
                    , List.map KernelIntrinsics.mayCallKernel
                        [ KernelIntrinsics.CompareToOrder { kind = KernelIntrinsics.CompareIntKind } () ()
                        , KernelIntrinsics.StringLength ()
                        , KernelIntrinsics.CharToInt ()
                        ]
                    )
                        |> Expect.equal ( List.repeat 6 True, List.repeat 3 False )
            ]
        ]
