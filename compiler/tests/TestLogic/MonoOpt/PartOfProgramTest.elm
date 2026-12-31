module TestLogic.MonoOpt.PartOfProgramTest exposing (suite)

{-| Runs `TestLogic.MonoOpt.PartOfProgram` over the SourceIR catalogue.
-}

import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.MonoOpt.PartOfProgram as PartOfProgram


{-| The check over the catalogue.
-}
suite : Test
suite =
    Test.describe "Tables made from a part of a program"
        [ StandardTestSuites.expectSuite PartOfProgram.expectNoFalseAnswers "tables of a part of the program give no false answer" ]
