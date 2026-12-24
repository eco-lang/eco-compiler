module Compiler.Monomorphize.Solver.LoopCheckTest exposing (suite)

{-| The checks of the solver's work loop (`Compiler.Monomorphize.Solver.LoopCheck`,
`test.loopCheck`; plans/incremental-front-end-05-skip-global-phase.md, R1 to R3 and S1).

On every program of the standard catalogue:

  - the specs marked from the roots along the logged demands are the live ones;
  - every spec translated again on its own, from its filing key, gives what the
    loop gave, and reads nothing of the program that its record does not name
    (`Compiler.Monomorphize.Solver.ReadSet`; such a read stops the compiler);
  - every table the steps after the loop read is the union of what each live
    spec contributes, also after specs are taken out and put back;
  - the checks change nothing: the spec symbols are those of a run without them.

`test/scripts/check-loop.sh` asks the same of the E2E programs and the compiler,
in several work orders.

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


suite : Test
suite =
    Test.describe "work-loop checks (test.loopCheck, plans/incremental-front-end-05 R1-R3)"
        [ StandardTestSuites.expectSuite expectNoDifference "edges, translated alone and contributions agree with the loop"
        ]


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


{-| The counts that are no differences.
-}
measures : List String
measures =
    [ "lcAlone", "lcTraced", "lcEdgeSpecs", "lcEdgeLive", "lcEdges", "lcNeverScheduled", "lcEdgeDropped", "lcEdgeDiscarded", "lcMarkAll", "lcRemoved", "lcExprs", "lcFacts", "lcFactsDistinct", "lcFactChars" ]


isDifference : String -> Int -> Bool
isDifference key n =
    String.startsWith "lc" key
        && (n /= 0)
        && not (List.member key measures)
        && not (String.startsWith "lcFacts_" key)
        && (not (String.startsWith "lcTable" key) || String.endsWith "Bad" key)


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
            -- A program the pipeline rejects is rejected with the checks on.
            Expect.pass

        ( Err e, Ok _ ) ->
            Expect.fail ("failed without the checks: " ++ e)

        ( Ok _, Err e ) ->
            Expect.fail ("failed with the checks: " ++ e)


census : Mono.MonoGraph -> Dict String Int
census (Mono.MonoGraph g) =
    g.nameCensus


symbols : Mono.MonoGraph -> List String
symbols (Mono.MonoGraph g) =
    List.sort (Array.toList g.registry.symbols)
