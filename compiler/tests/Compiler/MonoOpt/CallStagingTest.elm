module Compiler.MonoOpt.CallStagingTest exposing (suite)

{-| Tests of `Compiler.MonoOpt.CallStaging.annotateNode` on expressions in which a name is bound twice, one binding inside the scope of
the other.

What the pass knows of a local is kept by its name, and is about the innermost binding. In each test the outer `f` is
something that the pass knows much of and the inner `f` is something else. The test establishes that a call of `f` in the
scope of the inner one is annotated with what is known of the inner one, and with nothing of the outer.

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.CallStaging as CallStaging
import Dict
import Expect
import Test exposing (Test, describe, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.MonoOpt.CallStaging: a name bound again"
        [ describe "the outer binding alone"
            [ test "a kernel function" <|
                \_ -> def "f" kernel callF |> calls |> Expect.equal [ flat ]
            , test "a function of two parameters" <|
                \_ -> def "f" (function [ "x", "y" ]) callF |> calls |> Expect.equal [ known 2 ]
            , test "a value from a call whose result is a type variable" <|
                \_ -> def "f" anyResult callF |> calls |> Expect.equal [ generic ]
            ]
        , describe "by a let whose value shows nothing"
            [ test "around it a function of two parameters" <|
                \_ -> def "f" (function [ "x", "y" ]) (def "f" (var "other") callF) |> calls |> Expect.equal [ unknown ]
            , test "around it a kernel function" <|
                \_ -> def "f" kernel (def "f" (var "other") callF) |> calls |> Expect.equal [ unknown ]
            ]
        , describe "by a let of a function"
            [ test "around it a value from a call whose result is a type variable" <|
                \_ -> def "f" anyResult (def "f" (function [ "x" ]) callF) |> calls |> Expect.equal [ known 1 ]
            , test "around it a function-typed parameter of a tail function" <|
                \_ -> def "f" (function [ "x" ]) callF |> callsInTailFunction |> Expect.equal [ known 1 ]
            ]
        , describe "by a capture of another variable"
            [ test "around it a kernel function" <|
                \_ -> def "f" kernel (closure [ ( "f", var "other", False ) ] [ "p" ] callF) |> calls |> Expect.equal [ unknown ]
            , test "around it a value from a call whose result is a type variable" <|
                \_ -> def "f" anyResult (closure [ ( "f", function [ "x" ], False ) ] [ "p" ] callF) |> calls |> Expect.equal [ known 1 ]
            , test "a capture of the variable itself is not another binding" <|
                \_ -> def "f" (function [ "x", "y" ]) (closure [ ( "f", var "f", False ) ] [ "p" ] callF) |> calls |> Expect.equal [ known 2 ]
            ]
        , test "by a destructuring" <|
            \_ ->
                def "f" (function [ "x", "y" ]) (Mono.MonoDestruct (Mono.MonoDestructor "f" (Mono.MonoRoot "pair" oneArgument) oneArgument) callF Mono.MInt)
                    |> calls
                    |> Expect.equal [ unknown ]
        , test "by a parameter of a lambda" <|
            \_ -> def "f" (function [ "x", "y" ]) (closure [] [ "f" ] callF) |> calls |> Expect.equal [ unknown ]
        , describe "by a local tail function"
            [ test "its own name, in its body and after it" <|
                \_ -> def "f" kernel (Mono.MonoLet (Mono.MonoTailDef "f" [ ( "x", Mono.MInt ) ] callF) callF Mono.MInt) |> calls |> Expect.equal [ known 1, known 1 ]
            , test "its parameter, in its body only" <|
                \_ ->
                    def "f" (function [ "x", "y" ]) (Mono.MonoLet (Mono.MonoTailDef "go" [ ( "f", oneArgument ) ] callF) callF Mono.MInt)
                        |> calls
                        |> List.sortBy .counted
                        |> Expect.equal [ unknown, known 2 ]
            ]
        ]


{-| What a test looks at of a call: how it is made, and how many arguments it counts on.
-}
type alias Seen =
    { kind : Mono.CallKind, counted : Int }


flat : Seen
flat =
    { kind = Mono.CallDirectFlat, counted = 0 }


known : Int -> Seen
known count =
    { kind = Mono.CallDirectKnownSegmentation, counted = count }


generic : Seen
generic =
    { kind = Mono.CallGenericApply, counted = 0 }


unknown : Seen
unknown =
    { kind = Mono.CallSegmentationUnknown, counted = 0 }


{-| Annotates the expression as a definition, and returns what the calls of `f` in it look like.
-}
calls : Mono.MonoExpr -> List Seen
calls expr =
    callsIn (Mono.MonoDefine expr Mono.MInt)


{-| As `calls`, with the expression as the body of a tail function with a parameter `f`.
-}
callsInTailFunction : Mono.MonoExpr -> List Seen
callsInTailFunction expr =
    callsIn (Mono.MonoTailFunc [ ( "f", oneArgument ) ] expr (Mono.mFunction (Mono.LTop 0) [ oneArgument ] Mono.MInt))


callsIn : Mono.MonoNode -> List Seen
callsIn node =
    let
        nothing : Reads.Loaded
        nothing =
            Reads.everything 0

        seen : Mono.MonoExpr -> List Seen
        seen =
            Traverse.foldExpr
                (\e acc ->
                    case e of
                        Mono.MonoCall _ (Mono.MonoVarLocal "f" _) _ _ info ->
                            { kind = info.callKind, counted = info.initialRemaining } :: acc

                        _ ->
                            acc
                )
                []
    in
    CallStaging.annotateNode (Reads.fromAll nothing "callee" Array.empty) (Reads.membersFromAll nothing "arity" Dict.empty) node
        |> Reads.andNotes Reads.noNotes
            (\annotated _ ->
                case annotated of
                    Mono.MonoDefine e _ ->
                        seen e

                    Mono.MonoTailFunc _ e _ ->
                        seen e

                    _ ->
                        []
            )


oneArgument : Mono.MonoType
oneArgument =
    Mono.mFunction (Mono.LTop 0) [ Mono.MInt ] Mono.MInt


var : Name -> Mono.MonoExpr
var name =
    Mono.MonoVarLocal name oneArgument


{-| A call of `f` with one argument.
-}
callF : Mono.MonoExpr
callF =
    Mono.MonoCall A.zero (var "f") [ Mono.MonoLiteral (Mono.LInt 1) Mono.MInt ] Mono.MInt Mono.defaultCallInfo


kernel : Mono.MonoExpr
kernel =
    Mono.MonoVarKernel A.zero "Elm" "Basics" "negate" oneArgument


def : Name -> Mono.MonoExpr -> Mono.MonoExpr -> Mono.MonoExpr
def name bound body =
    Mono.MonoLet (Mono.MonoDef name bound) body Mono.MInt


{-| A call that returns a value of a type variable, whose representation is a boxed value.
-}
anyResult : Mono.MonoExpr
anyResult =
    Mono.MonoCall A.zero
        (Mono.MonoVarLocal "choose" (Mono.mFunction (Mono.LTop 0) [ Mono.MInt ] (Mono.MVar TypeIds.boxedMVarId Mono.CEcoValue)))
        [ Mono.MonoLiteral (Mono.LInt 1) Mono.MInt ]
        oneArgument
        Mono.defaultCallInfo


function : List Name -> Mono.MonoExpr
function params =
    closure [] params (Mono.MonoLiteral (Mono.LInt 0) Mono.MInt)


closure : List ( Name, Mono.MonoExpr, Bool ) -> List Name -> Mono.MonoExpr -> Mono.MonoExpr
closure captures params body =
    Mono.MonoClosure
        { lambdaId = Mono.AnonymousLambda ModuleName.list 0
        , srcLambda = Nothing
        , lssMember = Nothing
        , captures = captures
        , params = List.map (\p -> ( p, Mono.MInt )) params
        , closureKind = Nothing
        , captureAbi = Nothing
        }
        body
        (Mono.mFunction (Mono.LTop 0) (List.map (\_ -> Mono.MInt) params) Mono.MInt)
