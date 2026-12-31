module TestLogic.MonoOpt.NotLoadedReadsTest exposing (suite)

{-| Runs the checks of `TestLogic.MonoOpt.NotLoadedReads` over the SourceIR catalogue: on a part of the
program, the late passes that work on one specialization give out no result that was made with a guess about
what is not loaded.

The catalogue does not reach every question of the passes. The fixtures of
`Compiler.MonoOpt.NotLoadedFixturesTest` are for the others.

-}

import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.MonoOpt.NotLoadedReads as NotLoadedReads


{-| The passes over the catalogue.
-}
suite : Test
suite =
    Test.describe "What a late pass asks for and is not loaded"
        [ StandardTestSuites.expectSuite NotLoadedReads.expectNoGuessOfInliner "the inliner makes no result with a guess"
        , StandardTestSuites.expectSuite NotLoadedReads.expectNoGuessOfConstructors "the folding of known constructors makes no result with a guess"
        , StandardTestSuites.expectSuite NotLoadedReads.expectNoGuessOfErasure "the erasure of wrapper types makes no result with a guess"
        , StandardTestSuites.expectSuite NotLoadedReads.expectNoGuessOfCse "the merging of equal calls makes no result with a guess"
        , StandardTestSuites.expectSuite NotLoadedReads.expectNoGuessOfWrapping "the splitting of computed functions makes no result with a guess"
        , StandardTestSuites.expectSuite NotLoadedReads.expectNoGuessOfCalls "what is known at a call has no guess"
        , StandardTestSuites.expectSuite NotLoadedReads.expectNoGuessOfHoisting "the hoisting of closed expressions makes no result with a guess"
        , StandardTestSuites.expectSuite NotLoadedReads.expectNoGuessOfMerging "the references to merged constants have no guess"
        , StandardTestSuites.expectSuite NotLoadedReads.expectNoGuessOfHomes "the lambdas of a node have no guess"
        , StandardTestSuites.expectSuite NotLoadedReads.expectNoGuessOfStamps "the stamps of calls make no result with a guess"
        , StandardTestSuites.expectSuite NotLoadedReads.expectNoGuessOfClosures "what a node says of its closures has no guess"
        , StandardTestSuites.expectSuite NotLoadedReads.expectNoGuessOfUnitKeys "the keys of generated code have no guess"
        , StandardTestSuites.expectSuite NotLoadedReads.expectNoGuessOfTemplates "the templates of List functions have no guess"
        ]
