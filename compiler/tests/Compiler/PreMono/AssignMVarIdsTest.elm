module Compiler.PreMono.AssignMVarIdsTest exposing (suite)

{-| Tests that id assignment gives the same graph and the same ids whether the
types that repeat are marked as shared or not (ECOT\_004).

`Compiler.PreMono.AssignMVarIds.assignIds` rewrites a type marked as `Shared` once in
a module and uses the result again. That may change nothing but the time it takes:
a different id would change the names and the code of the program. The reference is
the same graph decoded with nothing marked, which makes the walk rewrite every
occurrence.

The tests establish:

  - For each program of `SourceIR.Suite.StandardTestSuites`, the graph and the
    returned state are equal for the two decoded forms, with solver roots in use
    and without. The type table of each program has at least one shared row, so
    the comparison is not of two graphs that share nothing.
  - Two modules that have the same type in one type table, with an arrow of
    solver root 0, get different `ArrowId`s for it, since a root index has a
    meaning only within its module. Within one module the arrow has one id.
  - The returned state keeps none of the rewritten types.
  - A type variable of a definition has one id in the definition and in its `let`s.
  - A function of a recursive group has the type variables of its own annotation, found
    by its scheme roots, and one of the same name in another function of the group
    gets another id.

-}

import Array
import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Core.Annotation as A
import Compiler.Core.Name exposing (Name)
import Compiler.Core.StringTable as StringTable
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Source as Src
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.TypeTable as TypeTable
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Compiler.PreMono.AssignMVarIdsHelpers as Helpers
import Data.Map as DMap
import Data.Set as EverySet
import Dict
import Expect exposing (Expectation)
import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The tests the module docstring lists.
-}
suite : Test
suite =
    Test.describe "AssignMVarIds with shared types (ECOT_004)"
        [ StandardTestSuites.expectSuite expectSameIds "gets the same ids with and without shared types"
        , twoModules
        , typeVariables
        ]


{-| Expects `assignIds` to give equal graphs and states for the program's graph with and
without shared types, with solver roots on (and the census) and off, and the program's
type table to have a shared row.
-}
expectSameIds : Src.Module -> Expectation
expectSameIds srcModule =
    case Pipeline.runToTypedOpt srcModule of
        Err e ->
            Expect.fail e

        Ok artifacts ->
            let
                graph =
                    Pipeline.localGraphToGlobalGraph artifacts.localGraph
            in
            Expect.all
                [ \_ -> sameIds True True graph
                , \_ -> sameIds False False graph
                , \_ ->
                    if List.any isShared (tableTypes (BE.encode (TOpt.globalGraphEncoder graph))) then
                        Expect.pass

                    else
                        Expect.fail "no type of the program is shared"
                ]
                ()


{-| Expects `assignIds` with these flags to give the same for `graph` with and without
shared types.
-}
sameIds : Bool -> Bool -> TOpt.GlobalGraph Name -> Expectation
sameIds useSolverRoots census graph =
    if
        AssignMVarIds.assignIds useSolverRoots census (Helpers.decodedGraph graph)
            == AssignMVarIds.assignIds useSolverRoots census (Helpers.unsharedGraph graph)
    then
        Expect.pass

    else
        Expect.fail ("the graph or the state differs, with useSolverRoots " ++ Debug.toString useSolverRoots)


isShared : Can.Type SharedType.Var -> Bool
isShared t =
    case t of
        Can.TVar (SharedType.Shared _ _) ->
            True

        _ ->
            False


{-| Returns the rows of the type table of an encoded graph, or nothing when the table
does not decode.
-}
tableTypes : Bytes -> List (Can.Type SharedType.Var)
tableTypes bytes =
    BD.decode
        (BD.unsignedInt8
            |> BD.andThen (\_ -> StringTable.tableDecoder)
            |> BD.andThen TypeTable.sharedDecoder
            |> BD.map (TypeTable.decodedTypes >> Array.toList)
        )
        bytes
        |> Maybe.withDefault []


{-| The type `Int -> Int` whose arrow has solver root 0.
-}
rootedArrow : Can.Type Name
rootedArrow =
    Can.TLambda (TypeIds.SolverRoot 0) (Can.TType ModuleName.basics "Int" []) (Can.TType ModuleName.basics "Int" [])


{-| The definitions of `fixture`: two of module `A` and one of module `B`.
-}
aFirst : TOpt.Global
aFirst =
    TOpt.Global (ModuleName.Canonical ( "author", "project" ) "A") "first"


aLast : TOpt.Global
aLast =
    TOpt.Global (ModuleName.Canonical ( "author", "project" ) "A") "second"


bOnly : TOpt.Global
bOnly =
    TOpt.Global (ModuleName.Canonical ( "author", "project" ) "B") "first"


{-| A graph with two definitions in module `A` and one in `B`, each of type
`rootedArrow`.
-}
fixture : TOpt.GlobalGraph Name
fixture =
    let
        meta =
            { tipe = rootedArrow, tvar = Nothing }

        all f =
            List.foldl (\g -> DMap.insert TOpt.toComparableGlobal g f) DMap.empty [ aFirst, aLast, bOnly ]
    in
    TOpt.GlobalGraph
        (all (TOpt.Define (TOpt.Unit meta) EverySet.empty meta))
        Dict.empty
        (all (Can.Forall Dict.empty rootedArrow))
        DMap.empty


{-| Returns the type of the definition `global` in `graph`.
-}
typeIn : TOpt.GlobalGraph id -> TOpt.Global -> Maybe (Can.Type id)
typeIn (TOpt.GlobalGraph nodes _ _ _) global =
    case DMap.get TOpt.toComparableGlobal global nodes of
        Just (TOpt.Define _ _ meta) ->
            Just meta.tipe

        _ ->
            Nothing


{-| Returns the row a shared type is.
-}
rowOf : Can.Type SharedType.Var -> Maybe Int
rowOf t =
    case t of
        Can.TVar (SharedType.Shared n _) ->
            Just n

        _ ->
            Nothing


{-| The tests on `fixture`.
-}
twoModules : Test
twoModules =
    let
        decoded =
            Helpers.decodedGraph fixture

        ( assigned, state ) =
            AssignMVarIds.assignIds True False decoded

        row =
            typeIn decoded >> Maybe.andThen rowOf
    in
    Test.describe "one type in two modules of one type table"
        [ Test.test "the definitions of both modules have the same shared row" <|
            \_ ->
                Expect.all
                    [ \_ -> Expect.notEqual Nothing (row aFirst)
                    , \_ -> Expect.equal (row aFirst) (row bOnly)
                    ]
                    ()
        , Test.test "the arrows of the two modules get different ids" <|
            \_ -> Expect.notEqual (typeIn assigned aFirst) (typeIn assigned bOnly)
        , Test.test "the arrow has one id within a module" <|
            \_ -> Expect.equal (typeIn assigned aFirst) (typeIn assigned aLast)
        , Test.test "the ids are those without shared types" <|
            \_ -> sameIds True True fixture
        , Test.test "without solver roots every occurrence gets its own id" <|
            \_ ->
                let
                    ( unrooted, _ ) =
                        AssignMVarIds.assignIds False False decoded
                in
                Expect.all
                    [ \_ -> Expect.notEqual (typeIn unrooted aFirst) (typeIn unrooted aLast)
                    , \_ -> sameIds False False fixture
                    ]
                    ()
        , Test.test "the returned state keeps no rewritten type" <|
            \_ -> Expect.equal [ True, True, True ] (List.map Dict.isEmpty (state.sharedTypes :: List.map .sharedTypes (Dict.values state.others)))
        ]


{-| The tests of the ids of type variables in the parts of a definition.
-}
typeVariables : Test
typeVariables =
    let
        global name =
            TOpt.Global (ModuleName.Canonical ( "author", "project" ) "A") name

        meta name =
            { tipe = Can.TVar name, tvar = Nothing }

        def name typeVar =
            TOpt.Def A.zero name (TOpt.VarLocal "r" (meta typeVar)) (Can.TVar typeVar)

        assign nodes annotations schemeRoots =
            TOpt.GlobalGraph
                (toMap nodes)
                Dict.empty
                (toMap annotations)
                (toMap schemeRoots)
                |> Helpers.decodedGraph
                |> AssignMVarIds.assignIds True False
                |> Tuple.first

        toMap entries =
            List.foldl (\( name, x ) -> DMap.insert TOpt.toComparableGlobal (global name) x) DMap.empty entries
    in
    Test.describe "the ids of type variables"
        [ Test.test "a let keeps the ids of the definition it is in" <|
            \_ ->
                let
                    (TOpt.GlobalGraph nodes _ _ _) =
                        assign [ ( "f", TOpt.Define (TOpt.Let TOpt.Alone (def "x" "t") (TOpt.VarLocal "r" (meta "t")) (meta "t")) EverySet.empty (meta "t") ) ] [] []
                in
                case DMap.get TOpt.toComparableGlobal (global "f") nodes of
                    Just (TOpt.Define (TOpt.Let _ (TOpt.Def _ _ (TOpt.VarLocal _ value) defType) (TOpt.VarLocal _ body) _) _ whole) ->
                        [ value.tipe, defType, body.tipe ] |> Expect.equal [ whole.tipe, whole.tipe, whole.tipe ]

                    _ ->
                        Expect.fail "the definition has another form"
        , Test.test "each function of a group has the ids of its own annotation" <|
            \_ ->
                let
                    roots n =
                        Dict.singleton "t" { var = Vars.Pt n, super = Nothing }

                    annotation =
                        Can.Forall (Dict.singleton "t" ()) (Can.TVar "t")

                    (TOpt.GlobalGraph nodes _ annotations _) =
                        assign
                            [ ( "$group", TOpt.Cycle [ "f", "g" ] [] [ def "f" "t", def "g" "t" ] EverySet.empty ) ]
                            [ ( "f", annotation ), ( "g", annotation ) ]
                            [ ( "f", roots 1 ), ( "g", roots 2 ) ]

                    annotated name =
                        DMap.get TOpt.toComparableGlobal (global name) annotations
                            |> Maybe.map (\(Can.Forall _ t) -> t)
                in
                case DMap.get TOpt.toComparableGlobal (global "$group") nodes of
                    Just (TOpt.Cycle _ _ [ TOpt.Def _ _ _ f, TOpt.Def _ _ _ g ] _) ->
                        Expect.all
                            [ \_ -> Expect.equal [ annotated "f", annotated "g" ] [ Just f, Just g ]
                            , \_ -> Expect.notEqual f g
                            ]
                            ()

                    _ ->
                        Expect.fail "the group has another form"
        ]
