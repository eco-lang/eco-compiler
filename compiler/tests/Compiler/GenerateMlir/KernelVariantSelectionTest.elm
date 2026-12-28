module Compiler.GenerateMlir.KernelVariantSelectionTest exposing (suite)

{-| A kernel's type can have a boxed type variable where a call passes an Int. Unless
code generation then selects the kernel's `_Int` variant, the Int is boxed only to be
passed. These tests check in a compiled program that the variant is called.
`Compiler.GenerateMlir.KernelAbi.callInstanceArgTypes` selects it where the kernel's
parameter is still a boxed type variable at code generation.

The program passes `MyVar n`, of type `MyVar a`, to `Elm.Kernel.JsArray.singleton`,
where `type MyVar a = MyVar Int` and nothing determines `a`. Monomorphization
therefore does not find a fully concrete type for the kernel's argument, and may keep
the kernel's parameter a boxed type variable. `Compiler.MonoOpt.EraseWrappers` then
represents `MyVar n` as the Int `n`.

The same shape arises in `Task.map MyVar`, which calls `Scheduler.succeed`. The
interfaces that test programs are compiled against have no `Task`, so the program uses
`JsArray.singleton`, whose variant is also chosen by its argument. `List.cons` would not
do: a call of it with an Int head becomes a list construction that stores the head raw,
and not a kernel call.

With the solver engine, the MLIR text calls `Elm_Kernel_JsArray_singleton_Int` and does not call
`Elm_Kernel_JsArray_singleton`. With the substitution engine it is the other way round: a
program of that engine has no erased wrappers (`Compiler.Pipeline.Steps.representation`), so
`MyVar n` is an object. In neither text does a line box an `i64` with `eco.box`.

-}

import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , UnionDef
        , callExpr
        , ctorExpr
        , makeModuleWithTypedDefsUnionsAliases
        , pVar
        , tVar
        , qualVarExpr
        , tLambda
        , tType
        , varExpr
        )
import Compiler.IR.Source as Src
import Expect
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| One test for each monomorphization engine, on the same program.
-}
suite : Test
suite =
    describe "Compiler.GenerateMlir.KernelAbi.callInstanceArgTypes in a compiled program (step 3)"
        [ test "singleton of an erased phantom wrapper over Int calls singleton_Int (solver engine)" <|
            \_ -> expectSingleton { called = "singleton_Int", notCalled = "singleton" } (Pipeline.runToMlir program)
        , test "singleton of a phantom wrapper over Int that is not erased calls singleton (substitution engine)" <|
            \_ -> expectSingleton { called = "singleton", notCalled = "singleton_Int" } (Pipeline.runToMlirStage5 program)
        ]


{-| Passes when `result` is a compiled program whose MLIR text calls the function `called` of the
kernel module `JsArray` and not `notCalled`, and has no `eco.box` of an `i64`.
-}
expectSingleton : { called : String, notCalled : String } -> Result String { a | mlirOutput : String } -> Expect.Expectation
expectSingleton { called, notCalled } result =
    case result of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok { mlirOutput } ->
            Expect.all
                [ \_ -> String.contains ("callee = @Elm_Kernel_JsArray_" ++ called ++ "}") mlirOutput |> Expect.equal True
                , \_ -> String.contains ("callee = @Elm_Kernel_JsArray_" ++ notCalled ++ "}") mlirOutput |> Expect.equal False
                , \_ ->
                    mlirOutput
                        |> String.lines
                        |> List.filter (\l -> String.contains "eco.box" l && String.contains ": i64 ->" l)
                        |> Expect.equal []
                ]
                ()


{-| A module with `type MyVar a = MyVar Int`,
`mapS f x = Elm.Kernel.JsArray.length (Elm.Kernel.JsArray.singleton (f x))` and
`testValue n = mapS MyVar n`.

`mapS` has the type `(a -> b) -> a -> Int`, so the kernel's argument has the type that
`b` stands for in the specialization: `MyVar` of a type variable that nothing
determines.

-}
program : Src.Module
program =
    let
        myVar : UnionDef
        myVar =
            { name = "MyVar", args = [ "a" ], ctors = [ { name = "MyVar", args = [ tType "Int" [] ] } ] }

        mapS : TypedDef
        mapS =
            { name = "mapS"
            , args = [ pVar "f", pVar "x" ]
            , tipe = tLambda (tLambda (tVar "a") (tVar "b")) (tLambda (tVar "a") (tType "Int" []))
            , body =
                callExpr (qualVarExpr "Elm.Kernel.JsArray" "length")
                    [ callExpr (qualVarExpr "Elm.Kernel.JsArray" "singleton") [ callExpr (varExpr "f") [ varExpr "x" ] ] ]
            }

        testValue : TypedDef
        testValue =
            { name = "testValue"
            , args = [ pVar "n" ]
            , tipe = tLambda (tType "Int" []) (tType "Int" [])
            , body = callExpr (varExpr "mapS") [ ctorExpr "MyVar", varExpr "n" ]
            }
    in
    makeModuleWithTypedDefsUnionsAliases "TestMod" [ mapS, testValue ] [ myVar ] []
