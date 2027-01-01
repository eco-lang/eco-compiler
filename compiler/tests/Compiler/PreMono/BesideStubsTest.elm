module Compiler.PreMono.BesideStubsTest exposing (suite)

{-| A build can assign the ids of a program of which some modules are there as stubs only
(`Compiler.IR.Typed.Stub`): every node and every type that it then has gets the ids that
it gets when all bodies are loaded.

Each program of `SourceIR.Suite.StandardTestSuites` is taken as two modules with the same
definitions, and one of the two is given as its stub, in turn. The tests establish:

  - The nodes of the loaded module, the nodes without a body of the other, and the
    annotations are those of the whole program.
  - The types of the definitions whose bodies are not loaded are those that the stub of the
    whole program's nodes has.
  - After the passes that run before the monomorphizer the nodes of the loaded module are
    those of the whole program, what these passes read of any global of the program is the
    same, and so are the definitions whose body is a reference.
  - Only a definition that declares more parameters than its body writes needs an answer
    that the stub does not have (`EtaExpand.besideOf`). A program in which that answer is
    wrong comes out otherwise.

-}

import Compiler.AST.SourceBuilder exposing (callExpr, define, intExpr, lambdaExpr, letExpr, makeModuleWithTypedDefsUnionsAliases, pVar, tLambda, tType, varExpr)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Source as Src
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.Stub as Stub
import Compiler.Monomorphize.Solver.LssInfer as LssInfer
import Compiler.Pipeline.Steps as Steps
import Compiler.PreMono.AliasForward as AliasForward
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Compiler.PreMono.AssignMVarIdsHelpers as Helpers
import Compiler.PreMono.EntryPrep as EntryPrep
import Compiler.PreMono.EtaExpand as EtaExpand
import Data.Map as DMap
import Dict exposing (Dict)
import Expect exposing (Expectation)
import Kv exposing (Kv)
import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The tests the module docstring lists.
-}
suite : Test
suite =
    Test.describe "Ids beside stubs (MONO_075)"
        [ StandardTestSuites.expectSuite (expectSameIds identity) "gives what is loaded and what the stubs have the ids of the whole program"
        , StandardTestSuites.expectSuite (expectSameIds onlyNodes) "the same without annotations and scheme roots"
        , StandardTestSuites.expectSuite expectSamePasses "the passes make the same of what is loaded"
        , askedFor
        ]


{-| A program as two modules, the second with the definitions of the first.
-}
twoModules : Src.Module -> Result String { first : ModuleName.Canonical, second : ModuleName.Canonical, program : TOpt.GlobalGraph SharedType.Var }
twoModules srcModule =
    Pipeline.runToTypedOpt srcModule
        |> Result.map
            (\{ canonical, localGraph } ->
                let
                    (Can.Module { name }) =
                        canonical

                    second : ModuleName.Canonical
                    second =
                        case name of
                            ModuleName.Canonical pkg home ->
                                ModuleName.Canonical pkg (home ++ "Second")
                in
                { first = name, second = second, program = Pipeline.localGraphToGlobalGraph localGraph |> twice name second |> Helpers.decodedGraph }
            )


assignedOf : TOpt.GlobalGraph TypeIds.MVarId -> AssignMVarIds.GlobalMVarState -> EntryPrep.Assigned
assignedOf graph state =
    { graph = graph, flags = EntryPrep.NoFlags, mvarState = state, entryHome = ModuleName.Canonical ( "author", "project" ) "None" }


expectSamePasses : Src.Module -> Expectation
expectSamePasses srcModule =
    case twoModules srcModule of
        Err e ->
            Expect.fail e

        Ok { first, second, program } ->
            let
                whole : Steps.PreMono
                whole =
                    passesOf program

                wholeNodes =
                    nodesIn whole.assigned.graph

                factsOf : Steps.PreMono -> TOpt.Global -> List Int
                factsOf pre =
                    Maybe.withDefault (\_ -> []) pre.etaFacts

                without : ModuleName.Canonical -> () -> Expectation
                without left _ =
                    case passesWithout left (factsOf whole >> afterPasses) program of
                        Err g ->
                            Expect.fail ("no number of parameters for " ++ TOpt.toComparableGlobal g)

                        Ok part ->
                            let
                                partNodes =
                                    nodesIn part.assigned.graph
                            in
                            Expect.all
                                [ \_ -> differing (DMap.filter (\(TOpt.Global home _) _ -> home /= left) partNodes) wholeNodes |> Expect.equal []
                                , \_ ->
                                    DMap.toList wholeNodes
                                        |> List.filter (\( g, _ ) -> factsOf part g /= factsOf whole g)
                                        |> List.map (Tuple.first >> TOpt.toComparableGlobal)
                                        |> Expect.equal []
                                , \_ -> AliasForward.aliasMap part.assigned.graph |> aliases |> Expect.equal (aliases (AliasForward.aliasMap whole.assigned.graph))
                                , \_ ->
                                    LssInfer.kernelAliasArities (DMap.toList partNodes)
                                        |> Expect.equal (LssInfer.kernelAliasArities (DMap.toList wholeNodes))
                                ]
                                ()
            in
            Expect.all [ without first, without second ] ()


aliases : ( Kv TOpt.Global AliasForward.Target, Int, Int ) -> ( Dict String AliasForward.Target, Int, Int )
aliases ( table, longest, cycles ) =
    ( Kv.foldUnordered (\g target -> Dict.insert (TOpt.toComparableGlobal g) target) Dict.empty table, longest, cycles )


nodesIn : TOpt.GlobalGraph id -> DMap.Dict String TOpt.Global (TOpt.Node id)
nodesIn (TOpt.GlobalGraph nodes _ _ _) =
    nodes


{-| The number of parameters after the passes, out of what these read of a global.
-}
afterPasses : List Int -> Maybe Int
afterPasses facts =
    List.head (List.drop 1 facts)


passesOf : TOpt.GlobalGraph SharedType.Var -> Steps.PreMono
passesOf program =
    AssignMVarIds.assignIds True False program
        |> (\( graph, state ) -> Steps.preMono Pipeline.productionConfig (assignedOf graph state))


passesWithout : ModuleName.Canonical -> (TOpt.Global -> Maybe Int) -> TOpt.GlobalGraph SharedType.Var -> Result TOpt.Global Steps.PreMono
passesWithout left after program =
    let
        ( outside, loaded ) =
            leavingOut left program

        assigned =
            AssignMVarIds.assignBeside True False outside loaded
    in
    EtaExpand.besideOf after assigned.outside
        |> Result.map (\beside -> Steps.preMonoBeside beside Pipeline.productionConfig (assignedOf assigned.graph assigned.state))


{-| `make` declares two parameters and writes one. Its module is not loaded, and the other
module, which names it, is.
-}
askedFor : Test
askedFor =
    Test.test "asks only for the definitions with fewer parameters than they declare" <|
        \_ ->
            let
                int =
                    tType "Int" []

                source : Src.Module
                source =
                    makeModuleWithTypedDefsUnionsAliases "Test"
                        [ { name = "make"
                          , args = [ pVar "x" ]
                          , tipe = tLambda int (tLambda int int)
                          , body = lambdaExpr [ pVar "y" ] (varExpr "x") |> (\f -> letExpr [ define "f" [] f ] (varExpr "f"))
                          }
                        , { name = "full", args = [ pVar "x", pVar "y" ], tipe = tLambda int (tLambda int int), body = varExpr "y" }
                        , { name = "testValue", args = [], tipe = int, body = callExpr (varExpr "make") [ intExpr 1, callExpr (varExpr "full") [ intExpr 2, intExpr 3 ] ] }
                        ]
                        []
                        []
            in
            case twoModules source of
                Err e ->
                    Expect.fail e

                Ok { first, program } ->
                    let
                        makeAfter : Int -> TOpt.Global -> Maybe Int
                        makeAfter count (TOpt.Global _ name) =
                            if name == "make" then
                                Just count

                            else
                                Nothing

                        arityOf : (TOpt.Global -> Maybe Int) -> Result String (Maybe Int)
                        arityOf after =
                            passesWithout first after program
                                |> Result.map (\part -> Maybe.andThen (\facts -> afterPasses (facts (TOpt.Global first "make"))) part.etaFacts)
                                |> Result.mapError TOpt.toComparableGlobal
                    in
                    Expect.all
                        [ \_ -> arityOf (\_ -> Nothing) |> Expect.equal (Err (TOpt.toComparableGlobal (TOpt.Global first "make")))
                        , \_ -> arityOf (makeAfter 2) |> Expect.equal (Ok (Just 2))
                        , \_ -> arityOf (makeAfter 1) |> Expect.equal (Ok (Just 1))
                        , \_ ->
                            (passesOf program).etaFacts
                                |> Maybe.andThen (\facts -> afterPasses (facts (TOpt.Global first "make")))
                                |> Expect.equal (Just 2)
                        ]
                        ()


{-| The program without its annotations and the solver's roots of its type variables, which
then are told apart by their names in each scope alone, and its modules by their nodes.
-}
onlyNodes : TOpt.GlobalGraph id -> TOpt.GlobalGraph id
onlyNodes (TOpt.GlobalGraph nodes fields _ _) =
    TOpt.GlobalGraph nodes fields DMap.empty DMap.empty


expectSameIds : (TOpt.GlobalGraph SharedType.Var -> TOpt.GlobalGraph SharedType.Var) -> Src.Module -> Expectation
expectSameIds change srcModule =
    case twoModules srcModule |> Result.map (\two -> ( two.first, two.second, change two.program )) of
        Err e ->
            Expect.fail e

        Ok ( name, second, program ) ->
            let
                ( TOpt.GlobalGraph nodes _ annotations _, _ ) =
                    AssignMVarIds.assignIds True False program

                -- The program with the bodies of one module left out, which has to have what the whole program has of it.
                without : ModuleName.Canonical -> () -> Expectation
                without left _ =
                    let
                        ( outside, loaded ) =
                            leavingOut left program

                        part =
                            AssignMVarIds.assignBeside True False outside loaded

                        (TOpt.GlobalGraph partNodes _ partAnnotations _) =
                            part.graph

                        wholeOutside : AssignMVarIds.Outside TypeIds.MVarId
                        wholeOutside =
                            DMap.filter (\g _ -> DMap.member TOpt.toComparableGlobal g outside) nodes
                                |> DMap.map (\(TOpt.Global home _) node -> Stub.shapeOf home node)
                    in
                    Expect.all
                        [ \_ -> DMap.size part.outside |> Expect.equal (DMap.size outside)
                        , \_ -> DMap.size partNodes + DMap.size part.outside |> Expect.equal (DMap.size nodes)
                        , \_ -> differing part.outside wholeOutside |> Expect.equal []
                        , \_ -> differing partNodes nodes |> Expect.equal []
                        , \_ ->
                            differing partAnnotations annotations
                                -- An annotation without a node is numbered after the bodies, and no stub has it.
                                |> List.filter (\g -> DMap.member identity g (DMap.foldl (\global _ -> DMap.insert identity (TOpt.toComparableGlobal global) ()) DMap.empty nodes))
                                |> Expect.equal []
                        ]
                        ()
            in
            Expect.all [ without name, without second ] ()


{-| The names of the entries of the first table that are not in the second with the same value.
-}
differing : DMap.Dict String TOpt.Global a -> DMap.Dict String TOpt.Global a -> List String
differing some all =
    DMap.toList some
        |> List.filterMap
            (\( g, x ) ->
                if DMap.get TOpt.toComparableGlobal g all == Just x then
                    Nothing

                else
                    Just (TOpt.toComparableGlobal g)
            )


{-| Takes the definitions with a body of one module out of the graph, as its stub has them.
-}
leavingOut : ModuleName.Canonical -> TOpt.GlobalGraph SharedType.Var -> ( AssignMVarIds.Outside SharedType.Var, TOpt.GlobalGraph SharedType.Var )
leavingOut left (TOpt.GlobalGraph nodes fields annotations roots) =
    DMap.foldl
        (\((TOpt.Global home _) as g) node ( out, kept ) ->
            case ( home == left, Stub.shapeOf home node ) of
                ( False, _ ) ->
                    ( out, DMap.insert TOpt.toComparableGlobal g node kept )

                ( True, Stub.Whole whole ) ->
                    ( out, DMap.insert TOpt.toComparableGlobal g whole kept )

                ( True, shape ) ->
                    ( DMap.insert TOpt.toComparableGlobal g shape out, kept )
        )
        ( DMap.empty, DMap.empty )
        nodes
        |> Tuple.mapSecond (\kept -> TOpt.GlobalGraph kept fields annotations roots)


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
