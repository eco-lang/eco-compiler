module TestLogic.Generate.CodeGen.TypeTableMetaTest exposing (suite)

{-| The type table's metadata and record layouts (plans/dynamic.md step 1),
checked by `TestLogic.Generate.CodeGen.TypeTableMeta.expectTypeTableMeta` on
every program of the standard `SourceIR` catalogue
(`SourceIR.Suite.StandardTestSuites.expectSuite`).
-}

import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.Generate.CodeGen.TypeTableMeta exposing (expectTypeTableMeta)


{-| The standard catalogue run through `expectTypeTableMeta`.
-}
suite : Test
suite =
    Test.describe "Type table metadata and record layout"
        [ StandardTestSuites.expectSuite expectTypeTableMeta "passes the type table metadata checks"
        ]
