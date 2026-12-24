module Compiler.Monomorphize.Solver.LoopCheckTest exposing (suite)

{-| Runs the solver's own checks of its work loop
(`Compiler.Monomorphize.Solver.LoopCheck`, turned on by `test.loopCheck`) on the
programs of the standard catalogue. Reusing a specialization (_spec_) from an
earlier build is sound only if its translation does not depend on the specs
translated before it, and a dependence of that kind would not show in the output
of a build that translates everything.

Each program is monomorphized twice under `Pipeline.productionConfig`, without
the checks and with them. When both runs succeed, the test requires that:

  - no count of a difference that the checks report is above 0. Among other
    things, they compare the specs marked from the roots along the recorded
    demands with the live ones, each spec translated again on its own from its
    key with what the loop gave, and tables that later steps read with the
    tables rebuilt from what each live spec contributes, also after a sample of
    the specs is taken out and put back;
  - at least one spec was translated again, and all of those were under the guard
    that stops the compiler at a guarded read of the program that the spec's read
    set (`Compiler.Monomorphize.Solver.ReadSet`) does not cover;
  - the sorted spec symbols are the same in both runs.

A program that both runs reject passes, and one that a single run rejects fails.

`test/scripts/check-loop.sh` runs the same checks on the E2E programs, and on
request on the compiler, in several work orders.

-}

import Array
import Compiler.Config as Config
import Compiler.IR.Mono as Mono
import Compiler.IR.Source as Src
import Dict exposing (Dict)
import Expect exposing (Expectation)
import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The catalogue under `expectNoDifference`.
-}
suite : Test
suite =
    Test.describe "work-loop checks (test.loopCheck, plans/incremental-front-end-05 R1-R3)"
        [ StandardTestSuites.expectSuite expectNoDifference "edges, translated alone and contributions agree with the loop"
        ]


{-| Returns the production configuration with `test.loopCheck` set to `mask`. A
mask of 0 runs no check. The tests use 23, which is the demand edges (1), specs
translated alone (2), contributions (4) and guarded reads (16).
-}
checked : Int -> Config.EcoConfig
checked mask =
    let
        d : Config.EcoConfig
        d =
            Pipeline.productionConfig

        t : Config.TestConfig
        t =
            d.test
    in
    { d | test = { t | loopCheck = mask } }


{-| The `lc` counts that do not report a fault, so that they may be above 0.
`isDifference` recognises some others by their names.
-}
measures : List String
measures =
    [ "lcAlone", "lcTraced", "lcEdgeSpecs", "lcEdgeLive", "lcEdges", "lcNeverScheduled", "lcEdgeDropped", "lcEdgeDiscarded", "lcMarkAll", "lcRemoved", "lcExprs", "lcFacts", "lcFactsDistinct", "lcFactChars" ]


{-| Tells whether the count `key`, with the value `n`, reports a difference: it
is a count of these checks, it is not 0, and it is not a measure. A count that
starts with `lcTable` is a measure unless its name ends in `Bad`.
-}
isDifference : String -> Int -> Bool
isDifference key n =
    String.startsWith "lc" key
        && (n /= 0)
        && not (List.member key measures)
        && not (String.startsWith "lcFacts_" key)
        && (not (String.startsWith "lcTable" key) || String.endsWith "Bad" key)


{-| Passes when `srcModule` gives no difference with the checks on and the same
spec symbols as without them, or is rejected both times. `lcTraced`, the specs
translated again under the read guard, must equal `lcAlone`, all those
translated again.
-}
expectNoDifference : Src.Module -> Expectation
expectNoDifference srcModule =
    case ( Pipeline.runToMonoWith (checked 0) srcModule, Pipeline.runToMonoWith (checked 23) srcModule ) of
        ( Ok plain, Ok a ) ->
            let
                counts : Dict String Int
                counts =
                    census a.monoGraph
            in
            Expect.equal
                ( [], ( True, Dict.get "lcAlone" counts ), symbols plain.monoGraph )
                ( Dict.toList (Dict.filter isDifference counts)
                , ( Maybe.withDefault 0 (Dict.get "lcAlone" counts) > 0, Dict.get "lcTraced" counts )
                , symbols a.monoGraph
                )

        ( Err _, Err _ ) ->
            -- Some programs may be rejected; the checks must not change that.
            Expect.pass

        ( Err e, Ok _ ) ->
            Expect.fail ("failed without the checks: " ++ e)

        ( Ok _, Err e ) ->
            Expect.fail ("failed with the checks: " ++ e)


{-| Returns the counts of the run by name, those of the checks among them.
-}
census : Mono.MonoGraph -> Dict String Int
census (Mono.MonoGraph g) =
    g.nameCensus


{-| Returns the symbols of the specs in the graph's registry, sorted.
-}
symbols : Mono.MonoGraph -> List String
symbols (Mono.MonoGraph g) =
    List.sort (Array.toList g.registry.symbols)
