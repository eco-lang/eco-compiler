module Compiler.GenerateMlir.IfResultTypeTest exposing (suite)

{-| Tests that an `if` whose Elm type is Int, Float or Char declares that
primitive as its `eco.case` result type, as a `case` does, so that a then
branch of `!eco.value` is unboxed rather than the else branch boxed
(plans/primitive-boxing-elimination.md step 2b, `Expr.generateIf`).

Each program is `f x = if x > k then Elm.Kernel.Debug.todo "x" else x` at Int,
Float or Char, compiled to MLIR under the solver engine and the substitution
engine, and the tests check that the MLIR boxes no `i64`, `f64` or `i32` at all
(`testValue` only applies `f`).

These tests pin the outcome; they do not isolate step 2b. They pass with 2b's
rule disabled too (checked 2026-12-08), because a direct `Debug.todo` call is
already declared with the concrete result (`(!eco.value) -> i64`), so its then
branch is never `!eco.value`. No kernel reachable in the test environment keeps
a boxed type-variable result at an Int call without a variant; 2b is a safety
net for such kernels (and for `Eco.Crash.crash` before step 2's variants), and
the self-build census is its measure.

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


{-| `f : T -> T`, `f x = if x > k then Elm.Kernel.Debug.todo "x" else x`, and
`testValue : T -> T` applying it.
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
