module Compiler.IR.Mono.ClosureTest exposing (suite)

{-| Tests of `Compiler.IR.Mono.Closure.findFreeLocals` and `computeClosureCaptures` on closures inside an expression.

What a local function has to capture is worked out with it. A closure in that function can have a capture whose variable its
body has stopped using, when an optimization has removed the use. Building the closure reads the variable all the same, so it must be found.
Otherwise code generation meets a variable it does not know, and stops.

-}

import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Closure as Closure
import Expect
import Set
import Test exposing (Test, describe, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.IR.Mono.Closure"
        [ test "a capture that the body has stopped using" <|
            \_ -> closure [ "a", "b" ] "p" (var "a") |> free |> Expect.equal [ "a", "b" ]
        , test "a capture that the body uses is not found twice" <|
            \_ -> closure [ "a" ] "p" (var "a") |> Closure.findFreeLocals Set.empty |> Expect.equal [ "a" ]
        , test "a capture of a variable bound around the closure" <|
            \_ -> Mono.MonoLet (Mono.MonoDef "b" (var "c")) (closure [ "b" ] "p" (var "p")) Mono.MInt |> free |> Expect.equal [ "c" ]
        , test "a capture with the name of the parameter is a variable outside" <|
            \_ -> closure [ "p" ] "p" (var "p") |> free |> Expect.equal [ "p" ]
        , test "an unused capture of a closure in a closure" <|
            \_ -> closure [] "q" (closure [ "q", "b" ] "p" (var "p")) |> free |> Expect.equal [ "b" ]
        , test "a closure around one with a capture that the body has stopped using captures it too, with its type" <|
            \_ ->
                Closure.computeClosureCaptures [ ( "q", Mono.MInt ) ] (closure [ "b" ] "p" (var "p"))
                    |> Expect.equal [ ( "b", var "b", False ) ]
        ]


{-| The free locals of the expression in the order of their names.
-}
free : Mono.MonoExpr -> List String
free expr =
    Closure.findFreeLocals Set.empty expr |> Set.fromList |> Set.toList


var : String -> Mono.MonoExpr
var name =
    Mono.MonoVarLocal name Mono.MInt


{-| A closure with these captures, one parameter and the body.
-}
closure : List String -> String -> Mono.MonoExpr -> Mono.MonoExpr
closure captures param body =
    Mono.MonoClosure
        { lambdaId = Mono.AnonymousLambda ModuleName.list 0
        , srcLambda = Nothing
        , lssMember = Nothing
        , captures = List.map (\n -> ( n, var n, False )) captures
        , params = [ ( param, Mono.MInt ) ]
        , closureKind = Nothing
        , captureAbi = Nothing
        }
        body
        (Mono.mFunction (Mono.LTop 0) [ Mono.MInt ] Mono.MInt)
