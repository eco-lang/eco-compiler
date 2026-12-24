module Compiler.GenerateMlir.IfResultTypeTest exposing (suite)

{-| Tests that an `if` of type Int, Float or Char with a crash in its then branch
boxes no value of that type. A needless box does not change what a program computes,
only what it allocates.

Each program has `f x = if x > k then Elm.Kernel.Debug.todo "x" else x` at Int, Float or
Char, and a `testValue` that applies it. It is compiled to MLIR under the solver engine
and under the substitution engine, and the tests check that the MLIR text has no
`eco.box` of an `i64`, `f64` or `i32` respectively.

`Compiler.GenerateMlir.Expr.generateIf` gives such an `if` the primitive type as its
result type, so that a then branch of type `!eco.value` would be unboxed, and not the
else branch boxed. These programs do not exercise that rule by itself: `Debug.todo` at a
primitive type is called through a variant that returns the primitive, so neither
branch is an `!eco.value`. They would pass without it. The rule is meant as a safety net
for a kernel that has no such variant and returns a boxed value at a primitive type; the
author found no such kernel that a program in this test environment can call.

-}

import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , binopsExpr
        , callExpr
        , chrExpr
        , floatExpr
        , ifExpr
        , intExpr
        , makeModuleWithTypedDefsUnionsAliases
        , pVar
        , qualVarExpr
        , strExpr
        , tLambda
        , tType
        , varExpr
        )
import Compiler.IR.Source as Src
import Expect
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| The tests, one for each of the three types under each engine.
-}
suite : Test
suite =
    describe "Compiler.GenerateMlir.Expr.generateIf result type (step 2b)"
        [ test "an Int if with a type-variable then branch boxes nothing (solver engine)" <|
            \_ -> expectNoPrimitiveBox "i64" (Pipeline.runToMlir (programAt "Int" (intExpr 3)))
        , test "an Int if with a type-variable then branch boxes nothing (substitution engine)" <|
            \_ -> expectNoPrimitiveBox "i64" (Pipeline.runToMlirStage5 (programAt "Int" (intExpr 3)))
        , test "a Float if with a type-variable then branch boxes nothing (solver engine)" <|
            \_ -> expectNoPrimitiveBox "f64" (Pipeline.runToMlir (programAt "Float" (floatExpr 3.5)))
        , test "a Float if with a type-variable then branch boxes nothing (substitution engine)" <|
            \_ -> expectNoPrimitiveBox "f64" (Pipeline.runToMlirStage5 (programAt "Float" (floatExpr 3.5)))
        , test "a Char if with a type-variable then branch boxes nothing (solver engine)" <|
            \_ -> expectNoPrimitiveBox "i32" (Pipeline.runToMlir (programAt "Char" (chrExpr "m")))
        , test "a Char if with a type-variable then branch boxes nothing (substitution engine)" <|
            \_ -> expectNoPrimitiveBox "i32" (Pipeline.runToMlirStage5 (programAt "Char" (chrExpr "m")))
        ]


{-| Passes when compilation succeeds and no `eco.box` takes an operand of MLIR
type `ty`.
-}
expectNoPrimitiveBox : String -> Result String { a | mlirOutput : String } -> Expect.Expectation
expectNoPrimitiveBox ty result =
    case result of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok { mlirOutput } ->
            mlirOutput
                |> String.lines
                |> List.filter (\l -> String.contains "eco.box" l && String.contains (": " ++ ty ++ " ->") l)
                |> Expect.equal []


{-| Returns the module that defines, for the type `T` named `typeName`, `f : T -> T`,
`f x = if x > k then Elm.Kernel.Debug.todo "x" else x`, and
`testValue : T -> T`, which applies `f` to its argument.
-}
programAt : String -> Src.Expr -> Src.Module
programAt typeName k =
    let
        t =
            tType typeName []

        f : TypedDef
        f =
            { name = "f"
            , args = [ pVar "x" ]
            , tipe = tLambda t t
            , body =
                ifExpr (binopsExpr [ ( varExpr "x", ">" ) ] k)
                    (callExpr (qualVarExpr "Elm.Kernel.Debug" "todo") [ strExpr "x" ])
                    (varExpr "x")
            }

        testValue : TypedDef
        testValue =
            { name = "testValue", args = [ pVar "y" ], tipe = tLambda t t, body = callExpr (varExpr "f") [ varExpr "y" ] }
    in
    makeModuleWithTypedDefsUnionsAliases "TestMod" [ f, testValue ] [] []
