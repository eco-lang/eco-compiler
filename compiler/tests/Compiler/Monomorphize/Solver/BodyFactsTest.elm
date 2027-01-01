module Compiler.Monomorphize.Solver.BodyFactsTest exposing (suite)

{-| The definitions file (`Compiler.Monomorphize.Solver.DefFacts`) says of each module what follows
from its bodies after the passes that run before the monomorphizer: the parameters of the
definitions whose stub does not say them, and the place and the free locals of each lambda.

The tests run each program of `SourceIR.Suite.StandardTestSuites` with `test.stubCheck`, under
which a build stops when the file says something else than the bodies do. They establish:

  - What a build without a file writes is what the bodies say.
  - What it wrote is still what they say when the program gets another module, by which every
    lambda gets another id. The modules that did not change are taken from the file.

-}

import Bytes exposing (Bytes)
import Compiler.Config as Config
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Source as Src
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.Monomorphize.Solver.LssInfer as LssInfer
import Compiler.Monomorphize.Solver.SpecState as SpecState
import Compiler.Pipeline.Steps as Steps
import Data.Map as DMap
import Dict
import Expect exposing (Expectation)
import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The tests the module docstring lists.
-}
suite : Test
suite =
    Test.describe "What the definitions file says of bodies"
        [ StandardTestSuites.expectSuite expectSaid "is what the bodies say"
        ]


expectSaid : Src.Module -> Expectation
expectSaid srcModule =
    case Result.map2 Tuple.pair (build identity Nothing srcModule) (namesKernel srcModule) of
        Err e ->
            Expect.fail e

        Ok ( first, kernelNamed ) ->
            case Pipeline.runToTypedOpt srcModule |> Result.andThen (\{ canonical } -> build (\program -> { program | graph = withAnother canonical program.graph }) first.definitions srcModule) of
                Err e ->
                    Expect.fail e

                Ok second ->
                    -- Every module is taken from the file but the new one, and none when the new one has another
                    -- name of a kernel function, since the header of the file has these names.
                    ( count "modules" second, count "computed" second )
                        |> Expect.equal
                            ( count "modules" first + 1
                            , if kernelNamed then
                                count "modules" second

                              else
                                1
                            )


{-| Tells whether a definition of the program's own module is another name of a kernel function after
the passes.
-}
namesKernel : Src.Module -> Result String Bool
namesKernel srcModule =
    Result.map2
        (\{ canonical } prepared ->
            let
                (Can.Module { name }) =
                    canonical

                (TOpt.GlobalGraph nodes _ _ _) =
                    (Steps.preMono checked prepared).assigned.graph
            in
            DMap.toList nodes
                |> List.filter (\( TOpt.Global home _, _ ) -> home == name)
                |> LssInfer.kernelAliasArities
                |> Dict.isEmpty
                |> not
        )
        (Pipeline.runToTypedOpt srcModule)
        (Pipeline.runToAssigned srcModule)


{-| Runs the solver on the program that `change` makes of a module's, with the definitions file of an earlier run.
-}
build : (Pipeline.Rooted -> Pipeline.Rooted) -> Maybe Bytes -> Src.Module -> Result String SpecState.Output
build change definitions srcModule =
    Pipeline.runSolverWithStateOf change checked { mode = Config.CacheOn, bytes = Nothing, artefact = "one", definitions = definitions } srcModule
        |> Result.map Tuple.second


{-| The configuration of a build, with `test.stubCheck`.
-}
checked : Config.EcoConfig
checked =
    let
        production : Config.EcoConfig
        production =
            Pipeline.productionConfig

        test : Config.TestConfig
        test =
            production.test
    in
    { production | test = { test | stubCheck = True } }


{-| The program with a second module that has the definitions of the first, with a name that puts it before it.
-}
withAnother : Can.Module -> TOpt.GlobalGraph id -> TOpt.GlobalGraph id
withAnother (Can.Module { name }) =
    case name of
        ModuleName.Canonical pkg home ->
            twice name (ModuleName.Canonical pkg ("A" ++ home))


count : String -> SpecState.Output -> Int
count name out =
    List.filter (Tuple.first >> (==) name) out.counts |> List.map Tuple.second |> List.sum


{-| Adds to a program a second module with the definitions of the first.
-}
twice : ModuleName.Canonical -> ModuleName.Canonical -> TOpt.GlobalGraph id -> TOpt.GlobalGraph id
twice name second (TOpt.GlobalGraph nodes fields annotations roots) =
    let
        both : DMap.Dict String TOpt.Global a -> DMap.Dict String TOpt.Global a
        both table =
            DMap.foldl
                (\(TOpt.Global home definition) x acc ->
                    if home == name then
                        DMap.insert TOpt.toComparableGlobal (TOpt.Global second definition) x acc

                    else
                        acc
                )
                table
                table
    in
    TOpt.GlobalGraph (both nodes) fields (both annotations) (both roots)
