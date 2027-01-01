module Compiler.PreMono.ModuleIdsTest exposing (suite)

{-| Each module draws its ids from supplies of its own
(`Compiler.PreMono.AssignMVarIds`), so that a build can assign the ids of one module
without the others, and those of a module's types without its bodies.

The tests establish:

  - What the stub of a module has (`Compiler.IR.Typed.Stub`) gets the same ids
    whatever the bodies of the module are: annotations, types of definitions, bodies of
    one leaf, and the types of the members of a cycle. An annotation without a node, which
    no stub has, changes none of them.
  - What a module draws does not depend on the bodies of another module.
  - A body begins in the scope of its definition's type, and a value of a cycle has in
    its own expression the type that the stub has.
  - In each program of `SourceIR.Suite.StandardTestSuites`, taken as two modules with the
    same definitions, each lambda has an id of its own module after the passes that run
    before the monomorphizer, no two lambdas have one id, and both modules number theirs
    alike. The same holds with the inliner of these passes on.
  - One program makes the passes add lambdas in both modules, so that the
    check on the programs is not one of ids that `assignIds` gave alone.

-}

import Compiler.AST.SourceBuilder exposing (callExpr, intExpr, listExpr, makeModule, qualVarExpr, tupleExpr)
import Compiler.Config as Config
import Compiler.Core.Annotation as A
import Compiler.Core.Id as Id
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Source as Src
import Compiler.IR.Typed.FreeLocals as FreeLocals
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.Pipeline.Steps as Steps
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Compiler.PreMono.AssignMVarIdsHelpers as Helpers
import Data.Map as DMap
import Data.Set as EverySet
import Dict exposing (Dict)
import Expect exposing (Expectation)
import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Set
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The tests the module docstring lists.
-}
suite : Test
suite =
    Test.describe "Each module has ids of its own (MONO_075)"
        [ bodies
        , passes
        , StandardTestSuites.expectSuite (expectOwnLambdas Pipeline.productionConfig) "each module numbers its lambdas alike and apart"
        , StandardTestSuites.expectSuite (expectOwnLambdas withInliner) "the same with the inliner before the monomorphizer"
        ]


withInliner : Config.EcoConfig
withInliner =
    let
        config =
            Pipeline.productionConfig

        inline =
            config.inline
    in
    { config | inline = { inline | preMono = True, preMonoThreshold = 60 } }



-- ====== THE ORDER WITHIN A MODULE ======


bodies : Test
bodies =
    let
        small =
            assigned [ unit "b" ] []

        large =
            assigned [ lambdas "b" ] []

        other =
            assigned [ unit "b" ] [ ( ( "A", "a" ), Can.Forall Dict.empty arrows ) ]
    in
    Test.describe "what the stub has gets its ids first"
        [ Test.test "it has the same ids with other bodies" <|
            \_ -> stubPart large |> Expect.equal (stubPart small)
        , Test.test "the bodies did draw ids" <|
            \_ -> Expect.notEqual (AssignMVarIds.drawn small.state) (AssignMVarIds.drawn large.state)
        , Test.test "an annotation without a node changes none of them" <|
            \_ -> stubPart other |> Expect.equal (stubPart small)
        , Test.test "another module's nodes stay as they are" <|
            \_ -> nodeOf "B" "own" large |> Expect.equal (nodeOf "B" "own" small)
        , Test.test "a value of a cycle has the type that the stub has" <|
            \_ ->
                -- The type is drawn once, so the arrows of the next member follow it directly.
                case nodeOf "A" "z" small of
                    Just (TOpt.Cycle _ [ ( _, value ) ] [ TOpt.Def _ _ _ function ] _) ->
                        Expect.equal ( arrowIds (TOpt.typeOf value) |> List.map (\i -> i + 2 * 2), 2 )
                            ( arrowIds function, List.length (arrowIds function) )

                    _ ->
                        Expect.fail "the cycle has another form"
        , Test.test "a body is in the scope of its definition's type" <|
            \_ ->
                case nodeOf "A" "scope" small of
                    Just (TOpt.Define (TOpt.Unit body) _ own) ->
                        body.tipe |> Expect.equal own.tipe

                    _ ->
                        Expect.fail "the definition has another form"
        , Test.test "the body of a member of a cycle is in the scope of the member's type" <|
            \_ ->
                case nodeOf "A" "y" small of
                    Just (TOpt.Cycle _ [] [ TOpt.Def _ _ (TOpt.Unit body) tipe ] _) ->
                        body.tipe |> Expect.equal tipe

                    _ ->
                        Expect.fail "the cycle has another form"
        ]


type alias Assigned =
    { graph : TOpt.GlobalGraph TypeIds.MVarId, state : AssignMVarIds.GlobalMVarState }


{-| Two modules. `A` has the given definitions before those whose ids are compared: a
definition, one leaf, one with a type variable, and a cycle. `B` has one definition. No arrow has a solver root, so
each is an id of its own.
-}
assigned : List ( Name, TOpt.Node Name ) -> List ( ( String, Name ), Can.Annotation Name ) -> Assigned
assigned first more =
    let
        nodes : List ( ( String, Name ), TOpt.Node Name )
        nodes =
            List.map (Tuple.mapFirst (Tuple.pair "A"))
                (first
                    ++ [ unit "m"
                       , ( "n", TOpt.Define (TOpt.VarGlobal A.zero (globalOf ( "A", "m" )) (meta arrows)) EverySet.empty (meta arrows) )
                       , ( "scope", TOpt.Define (TOpt.Unit (meta (Can.TVar "t"))) EverySet.empty (meta (Can.TVar "t")) )
                       , ( "y", TOpt.Cycle [ "s" ] [] [ TOpt.Def A.zero "s" (TOpt.Unit (meta (Can.TVar "t"))) (Can.TVar "t") ] EverySet.empty )
                       , ( "z"
                         , TOpt.Cycle [ "v", "w" ]
                            [ ( "v", TOpt.Unit (meta arrows) ) ]
                            [ TOpt.Def A.zero "w" (TOpt.Unit (meta arrows)) arrows ]
                            EverySet.empty
                         )
                       ]
                )
                ++ [ ( ( "B", "own" ), Tuple.second (lambdas "own") ) ]

        annotations =
            List.map (\( at, _ ) -> ( at, Can.Forall Dict.empty arrows )) nodes ++ more

        toMap entries =
            List.foldl (\( at, x ) -> DMap.insert TOpt.toComparableGlobal (globalOf at) x) DMap.empty entries

        ( graph, state ) =
            TOpt.GlobalGraph (toMap nodes) Dict.empty (toMap annotations) DMap.empty
                |> Helpers.decodedGraph
                |> AssignMVarIds.assignIds True False
    in
    { graph = graph, state = state }


globalOf : ( String, Name ) -> TOpt.Global
globalOf ( home, name ) =
    TOpt.Global (ModuleName.Canonical ( "author", "project" ) home) name


meta : Can.Type Name -> TOpt.Meta Name
meta tipe =
    { tipe = tipe, tvar = Nothing }


{-| `() -> () -> ()`, whose arrows have no solver root.
-}
arrows : Can.Type Name
arrows =
    Can.tLambda Can.TUnit (Can.tLambda Can.TUnit Can.TUnit)


unit : Name -> ( Name, TOpt.Node Name )
unit name =
    ( name, TOpt.Define (TOpt.Unit (meta arrows)) EverySet.empty (meta arrows) )


{-| A definition whose body draws ids of each kind.
-}
lambdas : Name -> ( Name, TOpt.Node Name )
lambdas name =
    let
        lambda body =
            TOpt.Function Nothing [ ( "x", Can.TVar "inner" ) ] body (meta arrows)
    in
    ( name, TOpt.Define (lambda (lambda (TOpt.Unit (meta arrows)))) EverySet.empty (meta arrows) )


nodeOf : String -> Name -> Assigned -> Maybe (TOpt.Node TypeIds.MVarId)
nodeOf home name { graph } =
    let
        (TOpt.GlobalGraph nodes _ _ _) =
            graph
    in
    DMap.get TOpt.toComparableGlobal (globalOf ( home, name )) nodes


{-| The types that a stub would have, by the definition: annotation, node type, leaf and members.
-}
stubPart : Assigned -> List ( String, List (Can.Type TypeIds.MVarId) )
stubPart { graph } =
    let
        (TOpt.GlobalGraph nodes _ annotations _) =
            graph

        typesOf node =
            case node of
                TOpt.Define (TOpt.VarGlobal _ _ leaf) _ own ->
                    [ own.tipe, leaf.tipe ]

                TOpt.Define _ _ own ->
                    [ own.tipe ]

                TOpt.Cycle _ values functions _ ->
                    List.map (Tuple.second >> TOpt.typeOf) values
                        ++ List.concatMap
                            (\def ->
                                case def of
                                    TOpt.Def _ _ _ tipe ->
                                        [ tipe ]

                                    TOpt.TailDef _ _ _ _ tipe _ ->
                                        [ tipe ]
                            )
                            functions

                _ ->
                    []
    in
    List.map (\( g, node ) -> ( TOpt.toComparableGlobal g, typesOf node )) (DMap.toList nodes)
        ++ (DMap.toList annotations
                |> List.filter (\( g, _ ) -> g /= globalOf ( "A", "a" ))
                |> List.map (\( g, Can.Forall _ tipe ) -> ( TOpt.toComparableGlobal g, [ tipe ] ))
           )


arrowIds : Can.Type TypeIds.MVarId -> List Int
arrowIds tipe =
    case tipe of
        Can.TLambda (TypeIds.Arrow arrow) from to ->
            Id.toComparable arrow :: arrowIds from ++ arrowIds to

        _ ->
            []



-- ====== THE PASSES ======


{-| One module's lambdas, each as its number within the module and its name without the module.
-}
type alias Numbered =
    List ( Int, String )


{-| Runs the passes on the program as two modules, and returns the number of modules, the lambdas
of each after the passes, and how many there were before.
-}
runTwice : Config.EcoConfig -> Src.Module -> Result String { before : Int, after : Int, modules : ( List Int, List Int ), first : Numbered, second : Numbered }
runTwice config srcModule =
    Pipeline.runToTypedOpt srcModule
        |> Result.map
            (\{ canonical, localGraph } ->
                let
                    (Can.Module { name }) =
                        canonical

                    first : String
                    first =
                        holderHome name

                    -- Its bodies name the definitions of the first module, which the inliner copies into both. The name sorts after the first.
                    second : ModuleName.Canonical
                    second =
                        case name of
                            ModuleName.Canonical pkg home ->
                                ModuleName.Canonical pkg (home ++ "Second")

                    (TOpt.GlobalGraph nodes fields annotations roots) =
                        Pipeline.localGraphToGlobalGraph localGraph

                    twice : DMap.Dict String TOpt.Global a -> DMap.Dict String TOpt.Global a
                    twice table =
                        DMap.foldl
                            (\(TOpt.Global home definition) x acc ->
                                if home == name then
                                    DMap.insert TOpt.toComparableGlobal (TOpt.Global second definition) x acc

                                else
                                    acc
                            )
                            table
                            table

                    prepared =
                        TOpt.GlobalGraph (twice nodes) fields (twice annotations) (twice roots)
                            |> Helpers.decodedGraph
                            |> Steps.prepareRoot config (ModuleName.Canonical ( "author", "project" ) "None")

                    done =
                        (Steps.preMono config prepared).assigned

                    holders : TOpt.GlobalGraph TypeIds.MVarId -> Dict Int String
                    holders (TOpt.GlobalGraph all _ _ _) =
                        FreeLocals.lambdaHolders all

                    after =
                        holders done.graph

                    step : Int
                    step =
                        prepared.mvarState.step

                    lambdasOf : String -> List ( Int, String )
                    lambdasOf home =
                        Dict.toList after |> List.filter (\( _, holder ) -> String.startsWith (home ++ ".") holder)

                    numbered : String -> Numbered
                    numbered home =
                        List.map (\( id, holder ) -> ( id // step, String.dropLeft (String.length home) holder )) (lambdasOf home)

                    -- The numbers of the modules that the lambdas of one module have ids of.
                    modules : String -> List Int
                    modules home =
                        List.map (Tuple.first >> modBy step) (lambdasOf home) |> Set.fromList |> Set.toList
                in
                { before = Dict.size (holders prepared.graph)
                , after = Dict.size after
                , modules = ( modules first, modules (holderHome second) )
                , first = numbered first
                , second = numbered (holderHome second)
                }
            )


{-| Returns a module as the name of a lambda's holder begins with it (`FreeLocals.lambdaHolders`).
-}
holderHome : ModuleName.Canonical -> String
holderHome (ModuleName.Canonical ( author, project ) home) =
    author ++ "/" ++ project ++ "/" ++ home


expectOwnLambdas : Config.EcoConfig -> Src.Module -> Expectation
expectOwnLambdas config srcModule =
    case runTwice config srcModule of
        Err e ->
            Expect.fail e

        Ok run ->
            Expect.all
                [ \_ ->
                    case run.modules of
                        ( [ one ], [ other ] ) ->
                            Expect.notEqual one other

                        ( [], [] ) ->
                            -- The program has no lambda.
                            Expect.pass

                        _ ->
                            Expect.fail ("the lambdas of a module have ids of several: " ++ Debug.toString run.modules)
                , \_ -> run.second |> Expect.equal run.first
                , \_ -> List.length run.first + List.length run.second |> Expect.equal run.after
                ]
                ()


passes : Test
passes =
    Test.test "the passes add lambdas in both modules" <|
        \_ ->
            makeModule "testValue"
                (tupleExpr
                    (callExpr (qualVarExpr "List" "map") [ callExpr (qualVarExpr "Elm.Kernel.Basics" "add") [ intExpr 1 ], listExpr [ intExpr 2 ] ])
                    (callExpr (qualVarExpr "List" "map") [ qualVarExpr "Elm.Kernel.Debug" "toString", listExpr [ intExpr 1 ] ])
                )
                |> expectMore Pipeline.productionConfig


expectMore : Config.EcoConfig -> Src.Module -> Expectation
expectMore config program =
    case runTwice config program of
        Err e ->
            Expect.fail e

        Ok run ->
            Expect.all
                [ \_ -> run.after - run.before |> Expect.greaterThan 1
                , \_ -> List.length run.first |> Expect.greaterThan 0
                , \_ -> run.second |> Expect.equal run.first
                , \_ -> expectOwnLambdas config program
                ]
                ()
