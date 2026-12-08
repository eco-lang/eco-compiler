module Compiler.GenerateMlir.KernelVariantSelectionTest exposing (suite)

{-| Tests that a kernel call whose boxed type-variable parameter is given an Int
selects the kernel's `_Int` variant in code generation
(plans/primitive-boxing-elimination.md step 3,
`KernelAbi.callInstanceArgTypes`), under both engines.

The program passes an erased wrapper with a phantom type variable,
`MyVar n : MyVar a`, to `Elm.Kernel.JsArray.singleton`. At monomorphization
the argument's type is `MyVar a`, which is not fully monomorphic, so the kernel
may keep its boxed root ABI; after `EraseWrappers` the argument is an Int. The
call must then be `Elm_Kernel_JsArray_singleton_Int` with the Int raw, not the
root with the Int boxed into it. (The plan's shape is `Task.map MyVar` over
`Scheduler.succeed`; the test environment has no `Task`, and `JsArray.singleton`
is an argument-selected kernel of the same kind. `List.cons` is not usable: it
is an intrinsic, a list construction that stores the head raw.)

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


suite : Test
suite =
    describe "Compiler.GenerateMlir.KernelAbi.callInstanceArgTypes in a compiled program (step 3)"
        [ test "singleton of an erased phantom wrapper over Int calls singleton_Int (solver engine)" <|
            \_ -> expectSingletonInt (Pipeline.runToMlir program)
        , test "singleton of an erased phantom wrapper over Int calls singleton_Int (substitution engine)" <|
            \_ -> expectSingletonInt (Pipeline.runToMlirStage5 program)
        ]


expectSingletonInt : Result String { a | mlirOutput : String } -> Expect.Expectation
expectSingletonInt result =
    case result of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok { mlirOutput } ->
            Expect.all
                [ \_ -> String.contains "callee = @Elm_Kernel_JsArray_singleton_Int}" mlirOutput |> Expect.equal True
                , \_ -> String.contains "callee = @Elm_Kernel_JsArray_singleton}" mlirOutput |> Expect.equal False
                , \_ ->
                    mlirOutput
                        |> String.lines
                        |> List.filter (\l -> String.contains "eco.box" l && String.contains ": i64 ->" l)
                        |> Expect.equal []
                ]
                ()


{-| `type MyVar a = MyVar Int`; `testValue n = Elm.Kernel.JsArray.length
(Elm.Kernel.JsArray.singleton (MyVar n))`, in which `a` is never determined.
-}
program : Src.Module
program =
    let
        myVar : UnionDef
        myVar =
            { name = "MyVar", args = [ "a" ], ctors = [ { name = "MyVar", args = [ tType "Int" [] ] } ] }

        -- `mapS f x = Elm.Kernel.JsArray.length (Elm.Kernel.JsArray.singleton (f x))`: the kernel is called
        -- inside a polymorphic function, so its argument's type is the specialization's `b`.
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
