module TestLogic.Generate.CodeGen.TypeTableMetaTest exposing (suite)

{-| Runs the checks on the type table's metadata and record layouts on every program
in the standard catalogue. By default the compiler describes types by descriptors
instead of a table, so a suite that compiles with the defaults does not see the
table.

The fixture is the catalogue of source programs that
`SourceIR.Suite.StandardTestSuites` gathers. What is checked of each is listed in
`TestLogic.Generate.CodeGen.TypeTableMeta`.

-}

import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.Generate.CodeGen.TypeTableMeta exposing (expectTypeTableMeta)


{-| A test group that checks each program of the standard catalogue with
`expectTypeTableMeta`.
-}
suite : Test
suite =
    Test.describe "Type table metadata and record layout"
        [ StandardTestSuites.expectSuite expectTypeTableMeta "passes the type table metadata checks"
        ]
