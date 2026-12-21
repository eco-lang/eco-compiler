module TestLogic.Generate.CodeGen.TypeDescsTest exposing (suite)

{-| The `names.typeDescs` variants of the type-table uniqueness (CGEN\_035), dbg
type id (CGEN\_036) and type-table metadata checks, with the descriptor-to-table
oracle (CGEN\_109), on every program of the standard `SourceIR` catalogue
(`SourceIR.Suite.StandardTestSuites.expectSuite`), as
`TestLogic.Generate.CodeGen.TypeDescs.expectTypeDescs` lists them. One suite
compiles each program once with the switch on and once with it off, rather than
three suites compiling it three times.
-}

import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.Generate.CodeGen.TypeDescs exposing (expectTypeDescs)


{-| The standard catalogue run through `expectTypeDescs`.
-}
suite : Test
suite =
    Test.describe "CGEN_109: type descriptors (names.typeDescs)"
        [ StandardTestSuites.expectSuite expectTypeDescs "passes the type descriptor checks and equals the type table"
        ]
