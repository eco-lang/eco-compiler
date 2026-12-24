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

The two tests make the same checks, one with the solver engine and one with the
substitution engine: the MLIR text calls `Elm_Kernel_JsArray_singleton_Int`, it does
not call `Elm_Kernel_JsArray_singleton`, and no line of it boxes an `i64` with
`eco.box`.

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
            \_ -> expectSingletonInt (Pipeline.runToMlir program)
        , test "singleton of an erased phantom wrapper over Int calls singleton_Int (substitution engine)" <|
            \_ -> expectSingletonInt (Pipeline.runToMlirStage5 program)
        ]


{-| Passes when `result` is a compiled program whose MLIR text calls the `_Int` variant
of `JsArray.singleton` and not the kernel without a suffix, and has no `eco.box` of an
`i64`.
-}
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
