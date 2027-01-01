module Compiler.Pipeline.RepresentationBesideTest exposing (suite)

{-| Tests of `Steps.representationBeside` and `Steps.twoFormsBeside`: which meets a build compares that makes some specializations itself and has
rows of an earlier build for the others.

The program has a wrapper `P`, which the passes erase to an `Int`. A node `loop` is added whose parameters are recorded with the types given, as in
`Compiler.Monomorphize.RepresentationMeetsTest`: a `P` that meets a type variable is one value in two forms.

  - A fault inside a node is found when the node is the build's own, and not when it is another's. `twoFormsBeside` finds it either way.
  - A use of a node at a type that does not fit its own is found when the user is the build's own, and when the node used is. It is not found when
    both are others', nor when some third node is the build's own. `twoFormsBeside` finds it.
  - With no fault, both find nothing.
  - What `Assemble.sameForms` compares: a type that is said something else of, one that comes and one that goes are each seen, before the wrappers are erased
    and after that.

Not tested here: that a round calls `twoFormsBeside` when `sameForms` does not hold (`Compiler.Facts.PartialRun`). The runner of the corpus of small edits
compares the two indexes of each build and requires that step exactly then (`forms_problem` in `test/scripts/small_edits_common.py`).

-}

import Array exposing (Array)
import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , binopsExpr
        , callExpr
        , ctorExpr
        , intExpr
        , listExpr
        , makeModuleWithTypedDefsUnionsAliases
        , qualVarExpr
        , tType
        )
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Facts.Assemble as Assemble
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Source as Src
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.MonoOpt.RepresentationChoice as RepresentationChoice
import Compiler.Pipeline.Steps as Steps
import Dict
import Expect
import Set
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


suite : Test
suite =
    describe "Steps.representationBeside"
        [ test "a fault inside a node is found when the node is the build's own" <|
            \_ ->
                answers (inside wrapperP var) [ Loop ]
                    |> Expect.equal (Ok { beside = True, all = True })
        , test "a fault inside a node of another is left to the comparison of all meets" <|
            \_ ->
                [ answers (inside wrapperP var) [], answers (inside wrapperP var) [ User ] ]
                    |> Expect.equal [ Ok { beside = False, all = True }, Ok { beside = False, all = True } ]
        , test "a use that does not fit is found when the user is the build's own, and when the node used is" <|
            \_ ->
                [ answers used [ User ], answers used [ Loop ], answers used [ User, Loop ] ]
                    |> Expect.equal [ Ok { beside = True, all = True }, Ok { beside = True, all = True }, Ok { beside = True, all = True } ]
        , test "a use by another of another that does not fit is left to the comparison of all meets" <|
            \_ ->
                [ answers used [], answers used [ Third ] ]
                    |> Expect.equal [ Ok { beside = False, all = True }, Ok { beside = False, all = True } ]
        , test "with no fault nothing is found" <|
            \_ ->
                [ answers (inside wrapperP wrapperP) [], answers (inside wrapperP wrapperP) [ User, Loop, Third ] ]
                    |> Expect.equal [ Ok { beside = False, all = False }, Ok { beside = False, all = False } ]
        , test "a build that says the same of every type chose the same forms, in whatever order it says it" <|
            \_ ->
                [ said table table, said (List.reverse table) table, said table (List.reverse table) ]
                    |> Expect.equal [ True, True, True ]
        , test "something else said of a type is seen before the erasure and after it" <|
            \_ ->
                [ said otherSaid table, said table otherSaid ]
                    |> Expect.equal [ False, False ]
        , test "a type more and a type less are seen before the erasure and after it" <|
            \_ ->
                [ said (List.drop 1 table) table
                , said table (List.drop 1 table)
                , said (( ( 9, 9 ), ( 1, 1 ) ) :: table) table
                , said table (( ( 9, 9 ), ( 1, 1 ) ) :: table)
                ]
                    |> Expect.equal [ False, False, False, False ]
        ]


{-| Whether an index with `table` for the types and for their layouts says the same as a build with these two.
-}
said : List ( ( Int, Int ), ( Int, Int ) ) -> List ( ( Int, Int ), ( Int, Int ) ) -> Bool
said types layouts =
    Assemble.sameForms { types = table, layouts = table }
        { types = types
        , layouts = layouts
        , erased = []
        , origins = Dict.empty
        , blocked = []
        , lambdaModules = Dict.empty
        , homeTypes = []
        , roots = []
        }


{-| Three types by the hashes of their keys, in the order of these, with a hash of what is said of each.
-}
table : List ( ( Int, Int ), ( Int, Int ) )
table =
    [ ( ( 1, 5 ), ( 7, 7 ) ), ( ( 2, 1 ), ( 7, 8 ) ), ( ( 2, 3 ), ( 6, 7 ) ) ]


{-| The table with the second half of what is said of its last type changed.
-}
otherSaid : List ( ( Int, Int ), ( Int, Int ) )
otherSaid =
    [ ( ( 1, 5 ), ( 7, 7 ) ), ( ( 2, 1 ), ( 7, 8 ) ), ( ( 2, 3 ), ( 6, 8 ) ) ]


{-| The specializations that a test says are the build's own: the node that is added, one that uses it in `used`, and one more.
-}
type Which
    = Loop
    | User
    | Third


{-| A program for the tests: the graph, with the node `loop` at `loopId`, the facts of its nodes, and two more specializations that have a node.
-}
type alias Fixture =
    { graph : Mono.MonoGraph
    , env : TypeEnv.GlobalTypeEnv
    , facts : Array (Maybe RepresentationChoice.Facts)
    , loopId : Mono.SpecId
    , userId : Mono.SpecId
    , thirdId : Mono.SpecId
    }


{-| Whether `representationBeside` finds a value in two forms when the build's own are `own`, and whether `twoFormsBeside` does.
-}
answers : Result String Fixture -> List Which -> Result String { beside : Bool, all : Bool }
answers made own =
    made
        |> Result.map
            (\fixture ->
                let
                    ids : List Mono.SpecId
                    ids =
                        List.map
                            (\which ->
                                case which of
                                    Loop ->
                                        fixture.loopId

                                    User ->
                                        fixture.userId

                                    Third ->
                                        fixture.thirdId
                            )
                            own

                    (Mono.MonoGraph g) =
                        fixture.graph

                    rows : Steps.SourceRows
                    rows =
                        { nodes = fixture.facts, homeTypes = g.lambdaFacts.homeTypes, incomplete = Set.empty }
                in
                { beside =
                    case Steps.representationBeside (\specId -> List.member specId ids) rows Pipeline.productionConfig fixture.env fixture.graph of
                        Ok _ ->
                            False

                        Err message ->
                            String.contains "one value in two forms in" message
                , all = List.any (String.contains "one value in two forms in") (Steps.twoFormsBeside rows Pipeline.productionConfig fixture.env fixture.graph)
                }
            )


{-| The program with the node `loop`, which passes its argument of type `argument` to its parameter of type `parameter`.
-}
inside : Mono.MonoType -> Mono.MonoType -> Result String Fixture
inside parameter argument =
    Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) program
        |> Result.andThen
            (\{ globalTypeEnv, monoGraph } ->
                let
                    (Mono.MonoGraph g) =
                        monoGraph

                    loop : Mono.MonoNode
                    loop =
                        Mono.MonoTailFunc [ ( "m", parameter ), ( "x", argument ) ]
                            (Mono.MonoTailCall "loop" [ ( "m", Mono.MonoVarLocal "x" argument ) ] Mono.MInt)
                            (Mono.mFunction Mono.topLegacy [ parameter, argument ] Mono.MInt)

                    -- Every node has an entry in the registry (MONO_005). The new one gets the next SpecId, its place in `nodes`.
                    ( loopId, registry ) =
                        Registry.getOrCreateSpecId (Mono.Global home "loop") (Mono.mFunction Mono.topLegacy [ parameter, argument ] Mono.MInt) g.registry

                    nodes : Array (Maybe Mono.MonoNode)
                    nodes =
                        Array.push (Just loop) g.nodes

                    others : List Mono.SpecId
                    others =
                        List.filter (\specId -> specId /= loopId && (Array.get specId nodes |> Maybe.andThen identity) /= Nothing) (List.range 0 (Array.length nodes - 1))
                in
                case others of
                    userId :: thirdId :: _ ->
                        if loopId == Array.length g.nodes then
                            Ok
                                { graph = Mono.MonoGraph { g | nodes = nodes, registry = registry }
                                , env = globalTypeEnv
                                , facts = Array.map (Maybe.map RepresentationChoice.factsOfNode) nodes
                                , loopId = loopId
                                , userId = userId
                                , thirdId = thirdId
                                }

                        else
                            Err "the node added has another number than its place"

                    _ ->
                        Err "the program has fewer than two nodes"
            )


{-| The program with a `loop` that has no fault, and a use of it by another node at a type with a variable where `loop` has the wrapper.
-}
used : Result String Fixture
used =
    inside wrapperP wrapperP
        |> Result.map
            (\fixture ->
                { fixture
                    | facts =
                        Array.indexedMap
                            (\specId maybeFacts ->
                                if specId == fixture.userId then
                                    Maybe.map
                                        (\facts ->
                                            let
                                                meets =
                                                    facts.meets
                                            in
                                            { facts | meets = { meets | uses = ( fixture.loopId, Mono.mFunction Mono.topLegacy [ var, var ] Mono.MInt ) :: meets.uses } }
                                        )
                                        maybeFacts

                                else
                                    maybeFacts
                            )
                            fixture.facts
                }
            )


home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "eco", "example" ) "TestMod"


{-| The type `P` of the program, which the passes erase to an `Int`.
-}
wrapperP : Mono.MonoType
wrapperP =
    Mono.mCustom home "P" []


{-| A type variable that stands for a boxed value.
-}
var : Mono.MonoType
var =
    Mono.MVar TypeIds.firstMVarId Mono.CEcoValue


{-| `testValue = List.length ([ P 4 ] ++ [ P 5 ])` with `type P = P Int`.
-}
program : Src.Module
program =
    let
        testValue : TypedDef
        testValue =
            { name = "testValue"
            , args = []
            , tipe = tType "Int" []
            , body =
                callExpr (qualVarExpr "List" "length")
                    [ binopsExpr [ ( listExpr [ callExpr (ctorExpr "P") [ intExpr 4 ] ], "++" ) ] (listExpr [ callExpr (ctorExpr "P") [ intExpr 5 ] ]) ]
            }
    in
    makeModuleWithTypedDefsUnionsAliases "TestMod"
        [ testValue ]
        [ { name = "P", args = [], ctors = [ { name = "P", args = [ tType "Int" [] ] } ] } ]
        []
