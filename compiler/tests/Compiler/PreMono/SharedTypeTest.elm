module Compiler.PreMono.SharedTypeTest exposing (suite)

{-| Tests of how `Compiler.PreMono.AssignMVarIds` gives back a type it has
already rewritten when the type occurs again.

A program cannot see that two equal types are one object, so the tests are about
what the sharing must not change. The main one compares `assignIds` with
`assignIdsUnshared`, which rewrites every occurrence, over the standard catalogue
of test programs: the graphs, the id supplies and the super table must be equal.
The others build a graph of a few annotations by hand and check where a type must
get the ids it had before and where it must not:

  - in one scope, a type with a variable has the same variable at each occurrence,
    and in another scope a variable of its own;
  - arrows stamped with one solver root have one `ArrowId` within a module, arrows
    of different roots have different ones, and so do those of one root index in
    two modules;
  - an arrow without a root has a different `ArrowId` at each occurrence, also deep
    inside a type that occurs twice;
  - a type that holds one given back from its scope is not given back in the next
    scope;
  - more types of one name than are remembered are still told apart.

-}

import Compiler.Core.Id as Id
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Source as Src
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Data.Map as DMap
import Dict
import Expect
import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The group "types met again in AssignMVarIds", with its tests.
-}
suite : Test
suite =
    Test.describe "types met again in AssignMVarIds"
        [ StandardTestSuites.expectSuite expectSameUnshared "gets the ids it gets without sharing"
        , Test.test "one variable in a scope, another in the next" <|
            \_ ->
                case assignAll [ ( home1, "a", twice (page (Can.TVar "a")) ), ( home1, "b", page (Can.TVar "a") ) ] of
                    [ Can.TTuple first second Nothing, third ] ->
                        Expect.all
                            [ \_ -> Expect.equal first second
                            , \_ -> Expect.equal [ 1, 1 ] (List.map (List.length << unique << variables) [ first, third ])
                            , \_ -> Expect.notEqual (variables first) (variables third)
                            ]
                            ()

                    _ ->
                        Expect.fail "unexpected types"
        , Test.test "an extensible record keeps its extension variable" <|
            \_ ->
                case assignAll [ ( home1, "a", twice (Can.TRecord (Dict.singleton "x" (Can.FieldType 0 int)) (Just "r")) ) ] of
                    [ Can.TTuple first second Nothing ] ->
                        Expect.all [ \_ -> Expect.equal first second, \_ -> Expect.equal 1 (List.length (variables first)) ] ()

                    _ ->
                        Expect.fail "unexpected types"
        , Test.test "arrows of one root share an id, and those of another don't" <|
            \_ ->
                case List.map arrows (assignAll [ ( home1, "a", twice (config 5) ), ( home1, "b", config 5 ), ( home1, "c", config 6 ) ]) of
                    [ [ first, second ], [ third ], [ other ] ] ->
                        Expect.all [ \_ -> Expect.equal [ first, first ] [ second, third ], \_ -> Expect.notEqual first other ] ()

                    _ ->
                        Expect.fail "unexpected arrows"
        , Test.test "one root index in two modules is two arrows" <|
            \_ ->
                case List.map arrows (assignAll [ ( home1, "a", config 5 ), ( home2, "a", config 5 ), ( home1, "b", config 5 ) ]) of
                    [ [ inFirst ], [ inFirstToo ], [ inSecond ] ] ->
                        Expect.all [ \_ -> Expect.equal inFirst inFirstToo, \_ -> Expect.notEqual inFirst inSecond ] ()

                    _ ->
                        Expect.fail "unexpected arrows"
        , Test.test "an arrow without a root is its own at each occurrence" <|
            \_ ->
                case assignAll [ ( home1, "a", twice (page (record (Can.tLambda int int))) ) ] of
                    [ t ] ->
                        -- The alias holds the arrow twice: in its argument and in its body.
                        Expect.equal 4 (List.length (unique (arrows t)))

                    _ ->
                        Expect.fail "unexpected types"
        , Test.test "a type around one given back belongs to the same scope" <|
            \_ ->
                let
                    inner =
                        page (Can.TVar "a")

                    outer =
                        Can.TAlias home1 "Outer" [ ( "o", int ) ] (Can.Filled (record inner))
                in
                case assignAll [ ( home1, "a", Can.TTuple inner outer Nothing ), ( home1, "b", outer ) ] of
                    [ Can.TTuple first second Nothing, third ] ->
                        Expect.all
                            [ \_ -> Expect.equal (unique (variables first)) (List.filter (\v -> List.member v (variables first)) (unique (variables second)))
                            , \_ -> Expect.equal [] (List.filter (\v -> List.member v (variables second)) (variables third))
                            ]
                            ()

                    _ ->
                        Expect.fail "unexpected types"
        , Test.test "ten types of one name are told apart" <|
            \_ ->
                let
                    nth i =
                        Can.TAlias home1 "Page" [ ( "msg", int ) ] (Can.Filled (Can.TRecord (Dict.singleton ("f" ++ String.fromInt i) (Can.FieldType 0 int)) Nothing))

                    names t =
                        case t of
                            Can.TType _ _ args ->
                                List.concatMap names args

                            Can.TAlias _ _ _ (Can.Filled (Can.TRecord fields _)) ->
                                Dict.keys fields

                            _ ->
                                []

                    order =
                        List.range 1 10 ++ List.range 1 10
                in
                assignAll [ ( home1, "a", Can.TType home1 "T" (List.map nth order) ) ]
                    |> List.concatMap names
                    |> Expect.equal (List.map (\i -> "f" ++ String.fromInt i) order)
        ]


{-| Expects `assignIds` and `assignIdsUnshared` to give a program the same graph,
supplies and super table, with solver roots used and not.
-}
expectSameUnshared : Src.Module -> Expect.Expectation
expectSameUnshared srcModule =
    case Pipeline.runToTypedOpt srcModule of
        Err problem ->
            Expect.fail problem

        Ok { localGraph } ->
            let
                graph =
                    Pipeline.localGraphToGlobalGraph localGraph

                same useSolverRoots =
                    let
                        ( TOpt.GlobalGraph nodes _ annotations _, state ) =
                            AssignMVarIds.assignIds useSolverRoots True graph

                        ( TOpt.GlobalGraph nodes1 _ annotations1 _, state1 ) =
                            AssignMVarIds.assignIdsUnshared useSolverRoots True graph
                    in
                    (nodes == nodes1)
                        && (annotations == annotations1)
                        && (( state.nextId, state.nextLam, state.nextArrow ) == ( state1.nextId, state1.nextLam, state1.nextArrow ))
                        && (state.superVars == state1.superVars)
                        && (( state.typesAll, state.typesNone, state.typesPartial ) == ( state1.typesAll, state1.typesNone, state1.typesPartial ))
            in
            Expect.equal ( True, True ) ( same True, same False )


{-| Assigns ids to a graph of the given annotations, using solver roots, and
returns their types in the order the walk visits them: by module, then by name.
-}
assignAll : List ( ModuleName.Canonical, Name, Can.Type Name ) -> List (Can.Type TypeIds.MVarId)
assignAll types =
    let
        annotations =
            List.foldl
                (\( home, name, t ) -> DMap.insert TOpt.toComparableGlobal (TOpt.Global home name) (Can.Forall Dict.empty t))
                DMap.empty
                types

        ( TOpt.GlobalGraph _ _ assigned _, _ ) =
            AssignMVarIds.assignIds True False (TOpt.GlobalGraph DMap.empty Dict.empty annotations DMap.empty)
    in
    DMap.values assigned
        |> List.map (\(Can.Forall _ t) -> t)


{-| The ids of the type variables of a type, in the order they appear, a record
extension after its fields. The parameter ids of an alias are left out.
-}
variables : Can.Type TypeIds.MVarId -> List Int
variables t =
    case t of
        Can.TVar id ->
            [ Id.toComparable id ]

        Can.TRecord fields ext ->
            List.concatMap (\(Can.FieldType _ f) -> variables f) (Dict.values fields)
                ++ List.map Id.toComparable (Maybe.withDefault [] (Maybe.map List.singleton ext))

        _ ->
            List.concatMap variables (children t)


{-| The `ArrowId`s of a type, in the order they appear.
-}
arrows : Can.Type TypeIds.MVarId -> List Int
arrows t =
    (case t of
        Can.TLambda (TypeIds.Arrow id) _ _ ->
            [ Id.toComparable id ]

        _ ->
            []
    )
        ++ List.concatMap arrows (children t)


{-| The types a type is made of, an alias's arguments before its body.
-}
children : Can.Type id -> List (Can.Type id)
children t =
    case t of
        Can.TLambda _ a b ->
            [ a, b ]

        Can.TVar _ ->
            []

        Can.TType _ _ args ->
            args

        Can.TRecord fields _ ->
            List.map (\(Can.FieldType _ f) -> f) (Dict.values fields)

        Can.TUnit ->
            []

        Can.TTuple a b c ->
            a :: b :: Maybe.withDefault [] (Maybe.map List.singleton c)

        Can.TAlias _ _ args (Can.Holey body) ->
            List.map Tuple.second args ++ [ body ]

        Can.TAlias _ _ args (Can.Filled body) ->
            List.map Tuple.second args ++ [ body ]


{-| The list without repeats, keeping first occurrences.
-}
unique : List a -> List a
unique =
    List.foldr (\x acc -> x :: List.filter (\y -> y /= x) acc) []


{-| A pair of a type with itself.
-}
twice : Can.Type id -> Can.Type id
twice t =
    Can.TTuple t t Nothing


{-| A use of `type alias Page msg = { field : msg }`, as the type checker gives
it.
-}
page : Can.Type Name -> Can.Type Name
page msg =
    Can.TAlias home1 "Page" [ ( "msg", msg ) ] (Can.Filled (record msg))


{-| An alias without arguments of a record with one function, whose arrow is
stamped with the given solver root.
-}
config : Int -> Can.Type Name
config root =
    Can.TAlias home1 "Config" [] (Can.Filled (record (Can.TLambda (TypeIds.SolverRoot root) int int)))


{-| A record whose one field has the given type.
-}
record : Can.Type Name -> Can.Type Name
record t =
    Can.TRecord (Dict.singleton "field" (Can.FieldType 0 t)) Nothing


{-| The type `Int`.
-}
int : Can.Type id
int =
    Can.TType ModuleName.basics "Int" []


{-| The module most of the types are in, and another, which sorts after it.
-}
home1 : ModuleName.Canonical
home1 =
    ModuleName.Canonical ( "eco", "example" ) "A"


home2 : ModuleName.Canonical
home2 =
    ModuleName.Canonical ( "eco", "example" ) "B"
