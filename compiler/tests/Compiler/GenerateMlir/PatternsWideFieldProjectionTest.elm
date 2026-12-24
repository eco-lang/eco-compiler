module Compiler.GenerateMlir.PatternsWideFieldProjectionTest exposing (suite)

{-| A pattern match reads a field of an object with a projection op, whose result
type must agree with how the field is stored: an Int is stored raw and a String as a
boxed value. If the two disagreed for fields far into a wide object, a program would
take a pointer for a number or a number for a pointer. These tests pin the result
type for such fields.

The rule under test is that every Int field of a constructor or record is stored raw,
whatever its index (`Compiler.GenerateMlir.Types.computeCtorLayout`,
`computeRecordLayout`). A constructor's object records how its first 24 fields are
stored in one bitmap, and how later ones are in extra words at its end, so field 24,
counted from 0, is the first of the later ones.

Each program is compiled with `TestLogic.TestPipeline.runToMlir`, and the tests
establish:

  - in `type Wide = Wide Int ... Int Int` (25 `Int` fields), field 24, read by
    `lastField` with a `case`, is projected by an `eco.project.custom` as
    `i64`;
  - field 24 of the same type with a `String` in that place is projected as
    `!eco.value`;
  - field 24 of `type Wide a = Wide Int ... Int a`, read by a function
    polymorphic in `a` and used at `Int`, is projected as `i64`;
  - in `viaPat { f27, f25 } = f27 * 1000 + f25` on a record of 28 `Int`
    fields, an `eco.project.record` reads field 27 as `i64`. The test also makes
    the check of `checkRecordFieldProjection`, that no field stored boxed is read
    as a primitive, which has nothing to look at while the layout stores every
    field of this record raw.

A test fails with a message of its own when the MLIR has no projection op of the
kind it looks for, as when the match was optimised away.

`SourceIR.WideObjectCases` has the same four programs, and
`TestLogic.Generate.CodeGen.DestructorTypeProjectionTest` checks there that no
constructor field is projected boxed and then unboxed.

Among what is not tested: `Float` and `Char` fields, and record fields read by
field access rather than by a pattern.

-}

import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , UnionDef
        , binopsExpr
        , callExpr
        , caseExpr
        , ctorExpr
        , intExpr
        , makeModuleWithTypedDefsUnionsAliases
        , pCtor
        , pRecord
        , pVar
        , recordExpr
        , strExpr
        , tLambda
        , tRecord
        , tType
        , tVar
        , varExpr
        )
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Mono as Mono
import Compiler.IR.Source as Src
import Dict
import Expect exposing (Expectation)
import Mlir.Mlir exposing (MlirType(..))
import Test exposing (Test)
import TestLogic.Generate.CodeGen.DestructorTypeProjection
    exposing
        ( checkRecordFieldProjection
        , countCustomProjections
        , countRecordProjections
        , hasProjectionOf
        , hasRecordProjectionOf
        )
import TestLogic.Generate.CodeGen.Invariants exposing (violationsToExpectation)
import TestLogic.TestPipeline exposing (runToMlir)


{-| Three tests of field 24 of a constructor and one of field 27 of a record.
-}
suite : Test
suite =
    Test.describe "Wide field projection types"
        [ Test.test "Int field at index 24 is projected unboxed (i64)" <|
            \_ -> expectProjectedAt 24 I64 (wideCtorModule (tType "Int" []) (intExpr 24))
        , Test.test "boxed field at index 24 is projected as !eco.value" <|
            \_ -> expectProjectedAt 24 (NamedStruct "eco.value") (wideCtorModule (tType "String" []) (strExpr "x"))
        , Test.test "polymorphic field at index 24 used at Int is projected unboxed (i64)" <|
            \_ -> expectProjectedAt 24 I64 polyWideCtor
        , Test.test "record field 27 of a 28-Int record is projected unboxed (i64)" <|
            \_ -> expectRecordField27
        ]


{-| Compiles `modul` and passes when it holds an `eco.project.custom` of field
`index` whose result type is `ty`.
-}
expectProjectedAt : Int -> MlirType -> Src.Module -> Expectation
expectProjectedAt index ty modul =
    case runToMlir modul of
        Err err ->
            Expect.fail ("Compilation failed: " ++ err)

        Ok { mlirModule } ->
            if countCustomProjections mlirModule == 0 then
                Expect.fail "No eco.project.custom was generated, so the match under test was not exercised"

            else
                hasProjectionOf index ty mlirModule
                    |> Expect.equal True
                    |> Expect.onFail ("expected an eco.project.custom of field " ++ String.fromInt index ++ " with the expected result type")


{-| A module `Test` declaring `type Wide = Wide Int ... Int T24` (24 `Int`
fields, then one of type `field24Type`), `lastField : Wide -> T24` returning
field 24 by a `case`, and `testValue = lastField (Wide 0 1 ... 23 last)`, where
`last` is `lastArg`.
-}
wideCtorModule : Src.Type -> Src.Expr -> Src.Module
wideCtorModule field24Type lastArg =
    let
        fieldNames =
            List.map (\i -> "f" ++ String.fromInt i) (List.range 0 24)

        wideUnion : UnionDef
        wideUnion =
            { name = "Wide"
            , args = []
            , ctors = [ { name = "Wide", args = List.repeat 24 (tType "Int" []) ++ [ field24Type ] } ]
            }

        lastFieldDef : TypedDef
        lastFieldDef =
            { name = "lastField"
            , args = [ pVar "w" ]
            , tipe = tLambda (tType "Wide" []) field24Type
            , body =
                caseExpr (varExpr "w")
                    [ ( pCtor "Wide" (List.map pVar fieldNames), varExpr "f24" ) ]
            }

        testValueDef : TypedDef
        testValueDef =
            { name = "testValue"
            , args = []
            , tipe = field24Type
            , body =
                callExpr (varExpr "lastField")
                    [ callExpr (ctorExpr "Wide") (List.map intExpr (List.range 0 23) ++ [ lastArg ]) ]
            }
    in
    makeModuleWithTypedDefsUnionsAliases "Test"
        [ lastFieldDef, testValueDef ]
        [ wideUnion ]
        []


{-| `type Wide a = Wide Int ... Int a` (24 `Int` fields, then `a`),
`lastField : Wide a -> a` returning field 24, and
`testValue : Int = lastField (Wide 0 1 ... 24)`.
-}
polyWideCtor : Src.Module
polyWideCtor =
    let
        fieldNames =
            List.map (\i -> "f" ++ String.fromInt i) (List.range 0 24)

        wideUnion : UnionDef
        wideUnion =
            { name = "Wide"
            , args = [ "a" ]
            , ctors = [ { name = "Wide", args = List.repeat 24 (tType "Int" []) ++ [ tVar "a" ] } ]
            }

        lastFieldDef : TypedDef
        lastFieldDef =
            { name = "lastField"
            , args = [ pVar "w" ]
            , tipe = tLambda (tType "Wide" [ tVar "a" ]) (tVar "a")
            , body =
                caseExpr (varExpr "w")
                    [ ( pCtor "Wide" (List.map pVar fieldNames), varExpr "f24" ) ]
            }

        testValueDef : TypedDef
        testValueDef =
            { name = "testValue"
            , args = []
            , tipe = tType "Int" []
            , body =
                callExpr (varExpr "lastField")
                    [ callExpr (ctorExpr "Wide") (List.map intExpr (List.range 0 24)) ]
            }
    in
    makeModuleWithTypedDefsUnionsAliases "Test"
        [ lastFieldDef, testValueDef ]
        [ wideUnion ]
        []


{-| Compiles `viaPat { f27, f25 } = f27 * 1000 + f25` on a record of 28 `Int`
fields `f00`..`f27`, with `testValue = viaPat { f00 = 0, ..., f27 = 27 }`, and
passes when it holds an `eco.project.record` of field 27 at `i64` and
`checkRecordFieldProjection` finds no violation.
-}
expectRecordField27 : Expectation
expectRecordField27 =
    let
        fieldNames =
            List.map (\i -> "f" ++ String.padLeft 2 '0' (String.fromInt i)) (List.range 0 27)

        layout : Types.RecordLayout
        layout =
            Types.computeRecordLayout
                (Dict.fromList (List.map (\name -> ( name, Mono.hashChild Mono.MInt )) fieldNames))

        viaPatDef : TypedDef
        viaPatDef =
            { name = "viaPat"
            , args = [ pRecord [ "f27", "f25" ] ]
            , tipe =
                tLambda (tRecord (List.map (\name -> ( name, tType "Int" [] )) fieldNames))
                    (tType "Int" [])
            , body =
                binopsExpr [ ( varExpr "f27", "*" ), ( intExpr 1000, "+" ) ] (varExpr "f25")
            }

        testValueDef : TypedDef
        testValueDef =
            { name = "testValue"
            , args = []
            , tipe = tType "Int" []
            , body =
                callExpr (varExpr "viaPat")
                    [ recordExpr (List.indexedMap (\i name -> ( name, intExpr i )) fieldNames) ]
            }

        modul =
            makeModuleWithTypedDefsUnionsAliases "Test"
                [ viaPatDef, testValueDef ]
                []
                []
    in
    case runToMlir modul of
        Err err ->
            Expect.fail ("Compilation failed: " ++ err)

        Ok { mlirModule } ->
            if countRecordProjections mlirModule == 0 then
                Expect.fail "No eco.project.record was generated, so the record pattern under test was not exercised"

            else
                Expect.all
                    [ \m -> violationsToExpectation (checkRecordFieldProjection layout m)
                    , \m ->
                        hasRecordProjectionOf 27 I64 m
                            |> Expect.equal True
                            |> Expect.onFail "expected an eco.project.record of field 27 with result type i64"
                    ]
                    mlirModule
