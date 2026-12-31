module TestLogic.Generate.CodeGen.SliceAsks exposing (expectSlicesAskForAll, expectSlicesAskForAllWith, expectAsksForAll)

{-| The check of CGEN\_124 over single programs: while it makes the code of a unit, code generation reads only what the slice of the
unit asks for.

Each specialization of the program is a unit of its own here, which leaves the least to be asked for by a neighbour. Its slice is
computed as `Compiler.GenerateMlir.Slices.asksOf` does for a build that has loaded nothing. Then its code, with the closures that
it queues, is generated from tables that have only what was asked for. A read of anything else crashes, which fails the test and
names the table and the specialization. The code must be the code that the whole tables give. And the key of the unit must be the same
with what the rounds of asking have kept (`Slices.Memo`) as without it, so nothing is kept that was made with a guess. The main entry is made in the
same way (`Slices.linkAsks`).

The value 512 of `test.loopCheck` does the same in a build, with the units of the build.

@docs expectSlicesAskForAll, expectSlicesAskForAllWith, expectAsksForAll

-}

import Array
import Compiler.Config as Config
import Compiler.GenerateMlir.Backend as Backend
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Functions as Functions
import Compiler.GenerateMlir.Lambdas as Lambdas
import Compiler.GenerateMlir.Slices as Slices
import Compiler.GenerateMlir.Units as Units
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Source as Src
import Dict
import Expect
import Mlir.Mlir exposing (MlirOp)
import Set
import TestLogic.TestPipeline as Pipeline


{-| `expectSlicesAskForAllWith` with the production configuration.
-}
expectSlicesAskForAll : Src.Module -> Expect.Expectation
expectSlicesAskForAll =
    expectSlicesAskForAllWith Pipeline.productionConfig


{-| Compiles the module with the configuration and passes when `expectAsksForAll` does for the program after all
optimizations.
-}
expectSlicesAskForAllWith : Config.EcoConfig -> Src.Module -> Expect.Expectation
expectSlicesAskForAllWith config srcModule =
    case Pipeline.runToGlobalOptWith config srcModule of
        Err msg ->
            Expect.fail ("Failed to optimize: " ++ msg)

        Ok { optimizedMonoGraph } ->
            expectAsksForAll (Backend.buildContext config optimizedMonoGraph) optimizedMonoGraph


{-| Passes when each node of the graph, and the main entry, gives the same code with only what its slice asks for. `ctx` has
the whole tables.
-}
expectAsksForAll : Ctx.Context -> Mono.MonoGraph -> Expect.Expectation
expectAsksForAll ctx (Mono.MonoGraph g) =
    let
        ofNode : Int -> Maybe Mono.MonoNode -> List String
        ofNode specId maybeNode =
            case maybeNode of
                Nothing ->
                    []

                Just node ->
                    let
                        ( { asks }, kept ) =
                            Slices.asksOf ctx Units.sharedUnit [ ( specId, node ) ] Slices.emptyMemo

                        label : String
                        label =
                            "of " ++ Ctx.symbolOf specId ctx

                        keyWith : Slices.Memo -> String
                        keyWith memo =
                            (Reads.everythingLoaded (Tuple.first (Slices.unitSlices False "" ctx Units.sharedUnit [ ( specId, node ) ] memo))).key
                    in
                    if keyWith kept /= keyWith Slices.emptyMemo then
                        [ label ++ ": the key is not the same" ]

                    else if codeOf (Ctx.onlyAsked label asks ctx.tables) specId node == codeOf ctx.tables specId node then
                        []

                    else
                        [ label ++ ": the code is not the same" ]

        codeOf : Ctx.Tables -> Int -> Mono.MonoNode -> List MlirOp
        codeOf tables specId node =
            let
                ( ops, after ) =
                    Backend.generateNodeOps { ctx | tables = tables } specId node
            in
            ops ++ (Lambdas.processLambdasUnit Dict.empty after).ops

        entryOf : Ctx.Tables -> List MlirOp
        entryOf tables =
            let
                ( typeIds, typed ) =
                    Functions.registerRuntimeTypes g.ports g.flagsType { ctx | tables = tables }
            in
            Tuple.first (Functions.generateMainEntry typed typeIds g.ports g.flagsDecoder Set.empty g.main)

        ofEntry : List String
        ofEntry =
            if entryOf (Ctx.onlyAsked "of the main entry" (Slices.linkAsks ctx g.main g.flagsDecoder).asks ctx.tables) == entryOf ctx.tables then
                []

            else
                [ "the main entry is not the same" ]
    in
    Array.toList (Array.indexedMap ofNode g.nodes)
        |> List.concat
        |> (++) ofEntry
        |> Expect.equal []
