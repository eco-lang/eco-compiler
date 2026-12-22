module Compiler.GenerateMlir.StringSwitchesTest exposing (suite)

{-| Pins what the phase-5 compiler switches emit
(plans/jvm-phase5-05-compiler-switches.md, H12, H13, H14):

  - String `++` (`Elm.Kernel.Utils.append` on two Strings) is the span
    sequence of `StringSpan.append` under the default configuration, and the
    plain `eco.string.append` op, never an `Elm_Kernel_Utils_append` call,
    with `spanIntrinsics` off.
  - `Elm.Kernel.String.foldl` is the `eco.string.foldl` template op under the
    default configuration, an `Elm_Kernel_String_foldl` call with
    `spanIntrinsics` off, and the template op again, with no span op, with
    `spanIntrinsics` off and `stringTemplates` on.
  - `==` on two Lists is an `eco.value.eq` without a `type_id` attribute
    unless `valueEqTypes` is on, and with one when it is. So is the test of a
    String-literal pattern.

Each program maps a lambda over a list literal, so that the operands are not
constants (`TestLogic.TestPipeline.runToMlirWith`, `SB.makeKernelModule`).

-}

import Compiler.AST.SourceBuilder as SB
import Compiler.Config as Config
import Compiler.IR.Source as Src
import Expect
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| The switch tests.
-}
suite : Test
suite =
    describe "Compiler.GenerateMlir: the stringTemplates, String ++ and valueEqTypes switches"
        [ describe "String ++"
            [ test "default: the span sequence around eco.string.append" <|
                \_ ->
                    expectMlir Pipeline.productionConfig
                        appendProgram
                        [ ( "eco.string.append", True ), ( "eco.string.shape", True ), ( "Elm_Kernel_Utils_append", False ) ]
            , test "spans off: the plain eco.string.append" <|
                \_ ->
                    expectMlir spansOff
                        appendProgram
                        [ ( "eco.string.append", True ), ( "eco.string.shape", False ), ( "eco.span.", False ), ( "Elm_Kernel_Utils_append", False ) ]
            ]
        , describe "String.foldl"
            [ test "default: the eco.string.foldl template op" <|
                \_ ->
                    expectMlir Pipeline.productionConfig
                        foldlProgram
                        [ ( "eco.string.foldl", True ), ( "Elm_Kernel_String_foldl", False ) ]
            , test "spans off: the kernel call" <|
                \_ ->
                    expectMlir spansOff
                        foldlProgram
                        [ ( "eco.string.foldl", False ), ( "Elm_Kernel_String_foldl", True ) ]
            , test "spans off, stringTemplates on: the template op and no span op" <|
                \_ ->
                    expectMlir { spansOff | stringTemplates = Just True }
                        foldlProgram
                        [ ( "eco.string.foldl", True ), ( "Elm_Kernel_String_foldl", False ), ( "eco.span.", False ), ( "eco.string.shape", False ) ]
            , test "spans on, stringTemplates off: the kernel call" <|
                \_ ->
                    expectMlir { productionConfig | stringTemplates = Just False }
                        foldlProgram
                        [ ( "eco.string.foldl", False ), ( "Elm_Kernel_String_foldl", True ) ]
            ]
        , describe "valueEqTypes"
            [ test "off: eco.value.eq has no type_id" <|
                \_ ->
                    expectValueEqLines Pipeline.productionConfig listEqProgram False
            , test "on: eco.value.eq has a type_id" <|
                \_ ->
                    expectValueEqLines { productionConfig | valueEqTypes = True } listEqProgram True
            , test "off: a String-literal pattern test has no type_id" <|
                \_ ->
                    expectValueEqLines Pipeline.productionConfig stringCaseProgram False
            , test "on: a String-literal pattern test has a type_id" <|
                \_ ->
                    expectValueEqLines { productionConfig | valueEqTypes = True } stringCaseProgram True
            ]
        ]


productionConfig : Config.EcoConfig
productionConfig =
    Pipeline.productionConfig


spansOff : Config.EcoConfig
spansOff =
    { productionConfig | spanIntrinsics = False }


{-| Compiles `program` under `cfg` and expects each text to occur in the MLIR
or not, as given.
-}
expectMlir : Config.EcoConfig -> Src.Module -> List ( String, Bool ) -> Expect.Expectation
expectMlir cfg program expectations =
    case Pipeline.runToMlirWith cfg program of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok { mlirOutput } ->
            List.map (\( text, present ) -> ( text, String.contains text mlirOutput )) expectations
                |> Expect.equal expectations


{-| Compiles `program` under `cfg` and expects at least one `eco.value.eq`
line, every one of them naming its type when `typed` and none otherwise: a
`type_id` attribute, or with `names.typeDescs` (the default) a `type`
attribute naming a type descriptor (CGEN\_109).
-}
expectValueEqLines : Config.EcoConfig -> Src.Module -> Bool -> Expect.Expectation
expectValueEqLines cfg program typed =
    case Pipeline.runToMlirWith cfg program of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok { mlirOutput } ->
            let
                eqLines =
                    String.lines mlirOutput |> List.filter (String.contains "eco.value.eq")
            in
            ( List.isEmpty eqLines
            , List.map (\l -> String.contains "type_id" l || String.contains "type = @__eco_type_" l) eqLines
                |> List.all ((==) typed)
            )
                |> Expect.equal ( False, True )


{-| `testValue = List.map (\s -> Elm.Kernel.Utils.append s "!") [ "a", "b" ]`.
-}
appendProgram : Src.Module
appendProgram =
    mapOver
        (SB.lambdaExpr [ SB.pVar "s" ] (SB.callExpr (SB.qualVarExpr "Elm.Kernel.Utils" "append") [ SB.varExpr "s", SB.strExpr "!" ]))
        [ SB.strExpr "a", SB.strExpr "b" ]


{-| `testValue = List.map (\s -> Elm.Kernel.String.foldl (\c n -> n + Elm.Kernel.Char.toCode c) 0 s) [ "ab", "c" ]`.
-}
foldlProgram : Src.Module
foldlProgram =
    let
        step =
            SB.lambdaExpr [ SB.pVar "c", SB.pVar "n" ]
                (SB.binopsExpr [ ( SB.varExpr "n", "+" ) ] (SB.callExpr (SB.qualVarExpr "Elm.Kernel.Char" "toCode") [ SB.varExpr "c" ]))
    in
    mapOver
        (SB.lambdaExpr [ SB.pVar "s" ] (SB.callExpr (SB.qualVarExpr "Elm.Kernel.String" "foldl") [ step, SB.intExpr 0, SB.varExpr "s" ]))
        [ SB.strExpr "ab", SB.strExpr "c" ]


{-| `testValue = List.map (\l -> Elm.Kernel.Utils.equal l [ 1 ]) [ [ 1 ], [ 2 ] ]`.
-}
listEqProgram : Src.Module
listEqProgram =
    mapOver
        (SB.lambdaExpr [ SB.pVar "l" ] (SB.callExpr (SB.qualVarExpr "Elm.Kernel.Utils" "equal") [ SB.varExpr "l", SB.listExpr [ SB.intExpr 1 ] ]))
        [ SB.listExpr [ SB.intExpr 1 ], SB.listExpr [ SB.intExpr 2 ] ]


{-| `testValue = List.map (\s -> case s of "a" -> 1; _ -> 0) [ "a", "b" ]`.
-}
stringCaseProgram : Src.Module
stringCaseProgram =
    mapOver
        (SB.lambdaExpr [ SB.pVar "s" ]
            (SB.caseExpr (SB.varExpr "s") [ ( SB.pStr "a", SB.intExpr 1 ), ( SB.pAnything, SB.intExpr 0 ) ])
        )
        [ SB.strExpr "a", SB.strExpr "b" ]


{-| A kernel module whose `testValue` is `List.map fn items`.
-}
mapOver : Src.Expr -> List Src.Expr -> Src.Module
mapOver fn items =
    SB.makeKernelModule "testValue"
        (SB.callExpr (SB.qualVarExpr "List" "map") [ fn, SB.listExpr items ])
