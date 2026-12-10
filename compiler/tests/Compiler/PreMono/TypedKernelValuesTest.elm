module Compiler.PreMono.TypedKernelValuesTest exposing (suite)

{-| Tests for `Compiler.PreMono.TypedKernelValues`
(plans/eco-span-02-canonical-kinds.md, G2), on source compiled through the
pipeline. The test environment has no `Json.Decode` or `Task` module, so the
programs refer to kernels directly, which the pass matches as it matches a
reference to a kernel alias; the E2E tests `KernelValueCallbackTest` and
`HashValueCallbackTest` cover aliases (`Json.Decode.succeed`, `Hash.value`).

  - `List.map2 JsArray.unsafeGet`: a kernel whose result is a bare type
    variable, used as a value, rewritten;
  - `List.map (String.foldl f 0)`: an under-applied kernel whose accumulator is
    a bare type variable, rewritten;
  - a saturated `JsArray.unsafeGet 0 empty`: left alone;
  - `List.map2 Basics.add`: a kernel whose ABI is fixed (it selects a typed
    variant by name), left alone;
  - every node the pass builds has fresh ids (`Fresh.assertMinted`), with one
    rewrite and with two kernel values in one program;
  - a partial kernel whose supplied argument is let-bound outside the lambda
    (`String.foldl f 0`, `f` a lambda) gives that binding and its use arrow
    ids of their own, not the argument's;
  - run after `TypedDebugValues` on the state it returns, as the pipeline runs
    it, the lambdas the pass builds take ids the `Debug` lambdas did not;
  - with `inline.etaKernels` (plans/eco-span-06 D7), an under-applied kernel
    of a pure value module whose ABI is fixed (`Basics.add 1`) is rewritten too,
    as is a kernel value no alias names (none does in the test environment); a
    saturated kernel call, and a kernel of another module (`JsArray.push 1`),
    are left alone;
  - compiled to MLIR, under the solver engine and the substitution engine, the
    value use builds no closure naming the kernel itself, and compiles at all:
    the REP_CLOSURE_003 check in both engines would crash on a kernel value
    whose ABI boxes an `Int` its type has.

-}

import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , callExpr
        , intExpr
        , lambdaExpr
        , listExpr
        , makeModuleWithTypedDefsUnionsAliases
        , pVar
        , qualVarExpr
        , strExpr
        , tType
        , tupleExpr
        , varExpr
        )
import Compiler.IR.Source as Src
import Compiler.PreMono.Fresh as Fresh
import Compiler.PreMono.TypedDebugValues as TypedDebugValues
import Compiler.PreMono.TypedKernelValues as TypedKernelValues
import Expect
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


suite : Test
suite =
    describe "Compiler.PreMono.TypedKernelValues"
        [ test "a kernel with a type-variable result, used as a value, is rewritten" <|
            \_ -> expectMetrics unsafeGetAsValue { values = 1, partials = 0 }
        , test "an under-applied kernel with a type-variable argument is rewritten" <|
            \_ -> expectMetrics foldlPartial { values = 0, partials = 1 }
        , test "a saturated kernel call is left alone" <|
            \_ ->
                expectMetrics
                    (callExpr (qualVarExpr "Elm.Kernel.JsArray" "unsafeGet") [ intExpr 0, callExpr (qualVarExpr "Elm.Kernel.JsArray" "empty") [] ])
                    { values = 0, partials = 0 }
        , test "a kernel whose ABI is fixed is left alone" <|
            \_ ->
                expectMetrics
                    (callExpr (qualVarExpr "List" "map2") [ qualVarExpr "Elm.Kernel.Basics" "add", listExpr [ intExpr 1 ], listExpr [ intExpr 2 ] ])
                    { values = 0, partials = 0 }
        , test "with etaKernels, an under-applied fixed-ABI kernel is rewritten" <|
            \_ ->
                expectMetricsWith True
                    (callExpr (qualVarExpr "List" "map") [ callExpr (qualVarExpr "Elm.Kernel.Basics" "add") [ intExpr 1 ], listExpr [ intExpr 2 ] ])
                    { values = 0, partials = 1 }
        , test "with etaKernels, a kernel value no alias names is rewritten" <|
            \_ ->
                expectMetricsWith True
                    (callExpr (qualVarExpr "List" "map2") [ qualVarExpr "Elm.Kernel.Basics" "add", listExpr [ intExpr 1 ], listExpr [ intExpr 2 ] ])
                    { values = 1, partials = 0 }
        , test "with etaKernels, a saturated kernel call is left alone" <|
            \_ ->
                expectMetricsWith True
                    (callExpr (qualVarExpr "Elm.Kernel.Basics" "add") [ intExpr 1, intExpr 2 ])
                    { values = 0, partials = 0 }
        , test "with etaKernels, a kernel outside the pure value modules is left alone" <|
            \_ ->
                expectMetricsWith True
                    (callExpr (qualVarExpr "List" "map") [ callExpr (qualVarExpr "Elm.Kernel.JsArray" "push") [ intExpr 1 ], listExpr [ callExpr (qualVarExpr "Elm.Kernel.JsArray" "empty") [] ] ])
                    { values = 0, partials = 0 }
        , test "the rewritten graph has fresh ids" <|
            \_ ->
                case Pipeline.runToAssigned (programOf unsafeGetAsValue) of
                    Err msg ->
                        Expect.fail ("Compilation failed: " ++ msg)

                    Ok assigned ->
                        let
                            ( graph, _, _ ) =
                                TypedKernelValues.run False assigned.mvarState assigned.graph
                        in
                        Fresh.assertMinted graph |> Expect.equal (Ok ())
        , test "two kernel values mint distinct lambda and arrow ids" <|
            \_ ->
                case Pipeline.runToAssigned (programOf (listExpr [ unsafeGetAsValue, unsafeGetAsValue ])) of
                    Err msg ->
                        Expect.fail ("Compilation failed: " ++ msg)

                    Ok assigned ->
                        let
                            ( graph, _, metrics ) =
                                TypedKernelValues.run False assigned.mvarState assigned.graph
                        in
                        Expect.all
                            [ \_ -> metrics |> Expect.equal { values = 2, partials = 0 }
                            , \_ -> Fresh.assertMinted graph |> Expect.equal (Ok ())
                            ]
                            ()
        , test "a partial kernel's let-bound function argument gets arrow ids of its own" <|
            \_ ->
                case Pipeline.runToAssigned (programOf foldlPartial) of
                    Err msg ->
                        Expect.fail ("Compilation failed: " ++ msg)

                    Ok assigned ->
                        let
                            ( graph, _, metrics ) =
                                TypedKernelValues.run False assigned.mvarState assigned.graph
                        in
                        Expect.all
                            [ \_ -> metrics |> Expect.equal { values = 0, partials = 1 }
                            , \_ -> Fresh.assertMinted graph |> Expect.equal (Ok ())
                            ]
                            ()
        , test "kernel rewrites after the Debug pass mint ids the Debug lambdas did not take" <|
            \_ ->
                let
                    kernelAndDebug =
                        tupleExpr unsafeGetAsValue
                            (callExpr (qualVarExpr "List" "map") [ qualVarExpr "Elm.Kernel.Debug" "toString", listExpr [ intExpr 1 ] ])
                in
                case Pipeline.runToAssigned (programOf kernelAndDebug) of
                    Err msg ->
                        Expect.fail ("Compilation failed: " ++ msg)

                    Ok assigned ->
                        let
                            ( debugGraph, debugState, debugMetrics ) =
                                TypedDebugValues.run assigned.mvarState assigned.graph

                            ( graph, _, metrics ) =
                                TypedKernelValues.run False debugState debugGraph
                        in
                        Expect.all
                            [ \_ -> debugMetrics.rewritten |> Expect.equal 1
                            , \_ -> metrics |> Expect.equal { values = 1, partials = 0 }
                            , \_ -> Fresh.assertMinted graph |> Expect.equal (Ok ())
                            ]
                            ()
        , test "a kernel value builds no closure over the kernel (solver engine)" <|
            \_ -> expectNoKernelClosure (Pipeline.runToMlir (programOf unsafeGetAsValue))
        , test "a kernel value builds no closure over the kernel (substitution engine)" <|
            \_ -> expectNoKernelClosure (Pipeline.runToMlirStage5 (programOf unsafeGetAsValue))
        , test "a partial kernel builds no closure over the kernel (solver engine)" <|
            \_ -> expectNoKernelClosure (Pipeline.runToMlir (programOf foldlPartial))
        ]


unsafeGetAsValue : Src.Expr
unsafeGetAsValue =
    callExpr (qualVarExpr "List" "map2")
        [ qualVarExpr "Elm.Kernel.JsArray" "unsafeGet"
        , listExpr [ intExpr 0 ]
        , listExpr [ callExpr (qualVarExpr "Elm.Kernel.JsArray" "push") [ intExpr 7, callExpr (qualVarExpr "Elm.Kernel.JsArray" "empty") [] ] ]
        ]


foldlPartial : Src.Expr
foldlPartial =
    callExpr (qualVarExpr "List" "map")
        [ callExpr (qualVarExpr "Elm.Kernel.String" "foldl")
            [ lambdaExpr [ pVar "c", pVar "n" ] (callExpr (qualVarExpr "Elm.Kernel.Basics" "add") [ varExpr "n", intExpr 1 ])
            , intExpr 0
            ]
        , listExpr [ strExpr "ab" ]
        ]


expectMetrics : Src.Expr -> TypedKernelValues.Metrics -> Expect.Expectation
expectMetrics =
    expectMetricsWith False


expectMetricsWith : Bool -> Src.Expr -> TypedKernelValues.Metrics -> Expect.Expectation
expectMetricsWith etaKernels body expected =
    case Pipeline.runToAssigned (programOf body) of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok assigned ->
            let
                ( _, _, metrics ) =
                    TypedKernelValues.run etaKernels assigned.mvarState assigned.graph
            in
            metrics |> Expect.equal expected


expectNoKernelClosure : Result String { a | mlirOutput : String } -> Expect.Expectation
expectNoKernelClosure result =
    case result of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok { mlirOutput } ->
            List.length (String.indexes "function = @Elm_Kernel_" mlirOutput)
                |> Expect.equal 0


{-| A module whose `testValue` is `Debug.toString body`, so that `testValue` is
a `String` whatever `body`'s type.
-}
programOf : Src.Expr -> Src.Module
programOf body =
    let
        testValue : TypedDef
        testValue =
            { name = "testValue", args = [], tipe = tType "String" [], body = callExpr (qualVarExpr "Elm.Kernel.Debug" "toString") [ body ] }
    in
    makeModuleWithTypedDefsUnionsAliases "TestMod" [ testValue ] [] []
