module Compiler.Monomorphize.NestedTypes exposing (Steps, steps, isGrowing)

{-| A custom type is _nested_ when following its fields leads back to it at ever larger type arguments, as in

    type Nested a
        = Flat a
        | Nest (Nested (List a))

`Nested Int` holds a `Nested (List Int)`, that holds a `Nested (List (List Int))`, and so on without end. This module
finds the steps from a type to that of a field that such a chain is made of, so that a walk over the types of fields can leave
them out and comes to an end.

A _parameter_ is a type parameter of a custom type. There is an edge from the parameter `a` of `T` to the parameter `b` of `U`
when a field of `T` has a `U` with `a` in its argument for `b`. The edge _grows_ when the argument is more than `a` alone. A
chain has no end exactly when it goes round a circle of edges, one of which grows. So the steps are those between two types with
an edge that lies on such a circle. A type that only holds itself as it is, such as a tree, has none.

@docs Steps, steps, isGrowing

-}

import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.Alias as Alias
import Data.Graph as Graph
import Dict exposing (Dict)
import Set exposing (Set)


{-| A custom type, as its home module (`ModuleName.toComparableCanonical`) and its name.
-}
type alias Ref =
    ( String, Name )


{-| A type parameter: its type and its position.
-}
type alias Param =
    ( Ref, Int )


type alias Edge =
    { from : Param
    , to : Param
    , grows : Bool
    }


{-| The steps that a chain without end is made of, each from a type to the type of a field.
-}
type Steps
    = Steps (Set ( Ref, Ref ))


{-| Tells whether the step from the first type to the second belongs to a chain without end.
-}
isGrowing : Steps -> ( ModuleName.Canonical, Name ) -> ( ModuleName.Canonical, Name ) -> Bool
isGrowing (Steps found) from to =
    not (Set.isEmpty found) && Set.member ( refOf from, refOf to ) found


refOf : ( ModuleName.Canonical, Name ) -> Ref
refOf ( home, name ) =
    ( ModuleName.toComparableCanonical home, name )


{-| Returns the growing steps between the types `roots` and those that their fields lead to. `lookup` gives the declaration of a
type. One without a declaration has no steps.
-}
steps : (ModuleName.Canonical -> Name -> Maybe Can.Union) -> List ( ModuleName.Canonical, Name ) -> Steps
steps lookup roots =
    let
        edges : List Edge
        edges =
            edgesFrom lookup roots Set.empty []
    in
    if List.any .grows edges then
        let
            circles : Dict Param Int
            circles =
                circlesOf edges

            circleOf : Edge -> Maybe Int
            circleOf edge =
                case ( Dict.get edge.from circles, Dict.get edge.to circles ) of
                    ( Just a, Just b ) ->
                        if a == b then
                            Just a

                        else
                            Nothing

                    _ ->
                        Nothing

            growing : Set Int
            growing =
                List.filter .grows edges |> List.filterMap circleOf |> Set.fromList
        in
        List.filter (\edge -> Maybe.map (\circle -> Set.member circle growing) (circleOf edge) |> Maybe.withDefault False) edges
            |> List.map (\edge -> ( Tuple.first edge.from, Tuple.first edge.to ))
            |> Set.fromList
            |> Steps

    else
        Steps Set.empty


{-| Numbers the circles of the graph and returns that of each parameter that is on one.
-}
circlesOf : List Edge -> Dict Param Int
circlesOf edges =
    let
        targets : Dict Param (List Param)
        targets =
            List.foldl
                (\edge acc ->
                    Dict.update edge.from (\old -> Just (edge.to :: Maybe.withDefault [] old)) acc
                        |> Dict.update edge.to (\old -> Just (Maybe.withDefault [] old))
                )
                Dict.empty
                edges
    in
    Dict.toList targets
        |> List.map (\( param, to ) -> ( param, param, to ))
        |> Graph.stronglyConnComp
        |> List.indexedMap Tuple.pair
        |> List.foldl
            (\( number, component ) acc ->
                case component of
                    Graph.AcyclicSCC _ ->
                        acc

                    Graph.CyclicSCC first rest ->
                        List.foldl (\param -> Dict.insert param number) acc (first :: rest)
            )
            Dict.empty


{-| Returns `acc` with the edges of the types in `pending` and of those that their fields lead to, without the types in `seen`.
-}
edgesFrom : (ModuleName.Canonical -> Name -> Maybe Can.Union) -> List ( ModuleName.Canonical, Name ) -> Set Ref -> List Edge -> List Edge
edgesFrom lookup pending seen acc =
    case pending of
        [] ->
            acc

        (( home, name ) as tipe) :: rest ->
            let
                ref : Ref
                ref =
                    refOf tipe
            in
            if Set.member ref seen then
                edgesFrom lookup rest seen acc

            else
                case lookup home name of
                    Nothing ->
                        edgesFrom lookup rest (Set.insert ref seen) acc

                    Just (Can.Union union) ->
                        let
                            params : Dict Name Int
                            params =
                                List.indexedMap (\i var -> ( var, i )) union.vars |> Dict.fromList

                            uses : List Use
                            uses =
                                List.foldl (\(Can.Ctor ctor) found -> List.foldl usesIn found ctor.args) [] union.alts
                        in
                        edgesFrom lookup
                            (List.foldl (\use more -> use.tipe :: more) rest uses)
                            (Set.insert ref seen)
                            (List.foldl (edgesOf ref params) acc uses)


{-| A custom type in the type of a field, with its arguments.
-}
type alias Use =
    { tipe : ( ModuleName.Canonical, Name )
    , args : List (Can.Type Name)
    }


{-| Returns `acc` with the edges of one use in the type `from`, whose parameters `params` numbers.
-}
edgesOf : Ref -> Dict Name Int -> Use -> List Edge -> List Edge
edgesOf from params use acc =
    List.indexedMap Tuple.pair use.args
        |> List.foldl
            (\( i, arg ) acc1 ->
                let
                    alone : Bool
                    alone =
                        case Alias.iteratedDealias arg of
                            Can.TVar _ ->
                                True

                            _ ->
                                False
                in
                Set.foldl
                    (\var acc2 ->
                        case Dict.get var params of
                            Just param ->
                                { from = ( from, param ), to = ( refOf use.tipe, i ), grows = not alone } :: acc2

                            Nothing ->
                                acc2
                    )
                    acc1
                    (varsIn arg Set.empty)
            )
            acc


{-| Returns `acc` with the custom types used in a type, those in the arguments of others included.
-}
usesIn : Can.Type Name -> List Use -> List Use
usesIn tipe acc =
    case tipe of
        Can.TType home name args ->
            List.foldl usesIn ({ tipe = ( home, name ), args = args } :: acc) args

        _ ->
            List.foldl usesIn acc (partsOf tipe)


{-| Returns `acc` with the type variables in a type.
-}
varsIn : Can.Type Name -> Set Name -> Set Name
varsIn tipe acc =
    case tipe of
        Can.TVar name ->
            Set.insert name acc

        Can.TRecord _ (Just ext) ->
            List.foldl varsIn (Set.insert ext acc) (partsOf tipe)

        _ ->
            List.foldl varsIn acc (partsOf tipe)


{-| Returns the types that a type is made of. Those of an alias are the type it stands
for and its arguments.
-}
partsOf : Can.Type Name -> List (Can.Type Name)
partsOf tipe =
    case tipe of
        Can.TVar _ ->
            []

        Can.TLambda _ from to ->
            [ from, to ]

        Can.TType _ _ args ->
            args

        Can.TRecord fields _ ->
            Dict.foldl (\_ (Can.FieldType _ field) acc -> field :: acc) [] fields

        Can.TUnit ->
            []

        Can.TTuple a b rest ->
            a :: b :: Maybe.withDefault [] (Maybe.map List.singleton rest)

        Can.TAlias _ _ args aliased ->
            -- The arguments too: a variable that a record extends keeps the name it has in the alias.
            Alias.dealias args aliased :: List.map Tuple.second args
