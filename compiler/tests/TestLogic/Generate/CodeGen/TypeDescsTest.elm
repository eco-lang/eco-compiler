module TestLogic.Generate.CodeGen.TypeDescsTest exposing (suite)

{-| Runs the type descriptor checks on every program in the standard catalogue, so
that a compiler change which leaves a descriptor out, names it wrongly or describes
its type differently from the type table fails a test on many programs rather than
on a hand-picked few.

The fixture is the catalogue of source programs that
`SourceIR.Suite.StandardTestSuites` gathers. What is checked of each is listed in
`TestLogic.Generate.CodeGen.TypeDescs`: the descriptors' names and order, the
references to them, their metadata, and their agreement with the type table of the
same program.

These are one suite, not one for each group of checks, so that a program is compiled
only twice, once with `names.typeDescs` on and once with it off.

-}

import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.Generate.CodeGen.TypeDescs exposing (expectTypeDescs)


{-| A test group that checks each program of the standard catalogue with
`expectTypeDescs`.
-}
suite : Test
suite =
    Test.describe "CGEN_114: type descriptors (names.typeDescs)"
        [ StandardTestSuites.expectSuite expectTypeDescs "passes the type descriptor checks and equals the type table"
        ]
