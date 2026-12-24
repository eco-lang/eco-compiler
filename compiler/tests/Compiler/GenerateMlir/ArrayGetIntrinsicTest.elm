module Compiler.GenerateMlir.ArrayGetIntrinsicTest exposing (suite)

{-| Tests that reading an element of a `JsArray Int` through `Elm.JsArray.unsafeGet`
is emitted as an inline load. That function is an alias of the kernel function of
the same name, and the intrinsics are listed under the kernel's module, `JsArray`.
If `Compiler.GenerateMlir.Expr.coreIntrinsicHome` did not map the alias's module to
it, the program would still be correct, but the read would be a call.

The program reads element 1 of `JsArray.push 5 (JsArray.push 4 JsArray.empty)`. It is
compiled with the post-monomorphization inliner off, so that the inliner cannot
replace the call of the alias by a call of the kernel, which needs no such mapping.

The one test checks that the MLIR text has an `eco.span.load` and the cursor type
`eco.span.cursor<array, int>`, and does not mention `Elm_Kernel_JsArray_unsafeGet_Int`,
the kernel's variant for an Int index.

-}

import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , callExpr
        , intExpr
        , makeModuleWithTypedDefsUnionsAliases
        , qualVarExpr
        , tType
        )
import Compiler.Config as Config
import Expect
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| The test that the read is inline.
-}
suite : Test
suite =
    describe "Compiler.GenerateMlir: Elm.JsArray alias calls reach the JsArray intrinsics"
        [ test "JsArray.unsafeGet on a JsArray Int is an inline eco.span.load" <|
            \_ ->
                case Pipeline.runToMlirWith noPostMonoInline program of
                    Err msg ->
                        Expect.fail ("Compilation failed: " ++ msg)

                    Ok { mlirOutput } ->
                        Expect.all
                            [ \out -> String.contains "eco.span.load" out |> Expect.equal True
                            , \out -> String.contains "eco.span.cursor<array, int>" out |> Expect.equal True
                            , \out -> String.contains "Elm_Kernel_JsArray_unsafeGet_Int" out |> Expect.equal False
                            ]
                            mlirOutput
        ]


{-| The production configuration with the post-monomorphization inliner off.
-}
noPostMonoInline : Config.EcoConfig
noPostMonoInline =
    let
        cfg =
            Pipeline.productionConfig

        inline =
            cfg.inline
    in
    { cfg | inline = { inline | postMono = False } }


{-| The module `TestMod`, whose one definition is
`testValue = JsArray.unsafeGet 1 (JsArray.push 5 (JsArray.push 4 JsArray.empty))`.
-}
program =
    let
        testValue : TypedDef
        testValue =
            { name = "testValue"
            , args = []
            , tipe = tType "Int" []
            , body =
                callExpr (qualVarExpr "JsArray" "unsafeGet")
                    [ intExpr 1
                    , callExpr (qualVarExpr "JsArray" "push")
                        [ intExpr 5
                        , callExpr (qualVarExpr "JsArray" "push") [ intExpr 4, qualVarExpr "JsArray" "empty" ]
                        ]
                    ]
            }
    in
    makeModuleWithTypedDefsUnionsAliases "TestMod" [ testValue ] [] []
