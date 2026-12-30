module Compiler.PreMono.TypedKernelValuesTest exposing (suite)

{-| Tests for `Compiler.PreMono.TypedKernelValues`, the pass that turns a
polymorphic kernel used as a function value into a lambda around a full call. A
closure over the kernel itself would take and return its type variables boxed,
even where the closure's Elm type says `Int`, `Float` or `Char`.

The programs are compiled from source through the pipeline. The test environment
has no `Json.Decode` functions and no `Task` module, so they refer to kernels
directly, which the pass matches as it matches a reference to a kernel alias. The
E2E programs `KernelValueCallbackTest` and `HashValueCallbackTest` cover aliases
(`Json.Decode.succeed`, `Hash.value`).

What the pass does is read from its counts, `values` and `partials`:

  - `List.map2 JsArray.unsafeGet`: a kernel whose result is a bare type
    variable, used as a value, is rewritten.
  - `List.map (String.foldl f 0)`: an under-applied kernel whose accumulator is
    a bare type variable is rewritten.
  - `JsArray.unsafeGet 0 JsArray.empty`: a full call is left alone.
  - `List.map2 Basics.add`: a kernel whose ABI is fixed, because a typed variant
    of it is selected by name, is left alone.

With the option `inline.etaKernels`, which adds the kernels of the pure value
modules (`Basics`, `Bitwise`, `Char`, `String` and `Utils`) even where their ABI
is fixed:

  - `List.map (Basics.add 1)` is rewritten.
  - `List.map2 Basics.add` is rewritten. The option covers a kernel used as a
    value only when no alias names the kernel, and none does in the test
    environment.
  - `Basics.add 1 2`, a full call, is left alone.
  - `List.map (JsArray.push 1)`, a kernel of another module, is left alone.

`Fresh.assertMinted` checks that no lambda or arrow of the rewritten graph lacks
an id or shares one:

  - after one rewrite, and after two kernel values in one program;
  - after the rewrite of `String.foldl f 0`, `f` a lambda. The pass binds `f` with
    a `let` outside the new lambda, and the binding and its use need arrow ids of
    their own, not the argument's;
  - after this pass runs on the graph and id state that `TypedDebugValues`
    returns, as the pipeline runs it. The lambdas built here must not take ids
    that the `Debug` lambdas took.

Compiled to MLIR, `List.map2 JsArray.unsafeGet`, under the solver engine and
under the substitution engine, and `List.map (String.foldl f 0)`, under the
solver engine, build no closure that names a kernel. For the first program, that
it compiles at all is meant to be part of the check: outside a kernel alias's own
definition, both engines crash on a kernel used as a function value whose ABI boxes
an `Int` that its type has.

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


{-| The tests the module docstring lists, one or more for each entry.
-}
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


{-| `List.map2 JsArray.unsafeGet [ 0 ] [ JsArray.push 7 JsArray.empty ]`, with the
kernels named directly: a kernel used as a value whose result is an `Int`.
-}
unsafeGetAsValue : Src.Expr
unsafeGetAsValue =
    callExpr (qualVarExpr "List" "map2")
        [ qualVarExpr "Elm.Kernel.JsArray" "unsafeGet"
        , listExpr [ intExpr 0 ]
        , listExpr [ callExpr (qualVarExpr "Elm.Kernel.JsArray" "push") [ intExpr 7, callExpr (qualVarExpr "Elm.Kernel.JsArray" "empty") [] ] ]
        ]


{-| `List.map (String.foldl (\c n -> n + 1) 0) [ "ab" ]`, with the kernels named
directly and `+` as `Basics.add`: a kernel given two of its three arguments, the
first of them a lambda.
-}
foldlPartial : Src.Expr
foldlPartial =
    callExpr (qualVarExpr "List" "map")
        [ callExpr (qualVarExpr "Elm.Kernel.String" "foldl")
            [ lambdaExpr [ pVar "c", pVar "n" ] (callExpr (qualVarExpr "Elm.Kernel.Basics" "add") [ varExpr "n", intExpr 1 ])
            , intExpr 0
            ]
        , listExpr [ strExpr "ab" ]
        ]


{-| Checks that the pass, run on `programOf body` with `etaKernels` off, reports
the given counts.
-}
expectMetrics : Src.Expr -> TypedKernelValues.Metrics -> Expect.Expectation
expectMetrics =
    expectMetricsWith False


{-| Checks that the pass, run on `programOf body` with the option `etaKernels` as
given, reports the counts `expected`.
-}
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


{-| Checks that no operation in the MLIR text builds a closure over a function whose
name starts with `Elm_Kernel_`.
-}
expectNoKernelClosure : Result String { a | mlirOutput : String } -> Expect.Expectation
expectNoKernelClosure result =
    case result of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok { mlirOutput } ->
            List.length (String.indexes "function = @Elm_Kernel_" mlirOutput)
                |> Expect.equal 0


{-| Builds a module whose `testValue` is `Debug.toString body`, so that `testValue` is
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
