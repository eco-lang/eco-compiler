module Compiler.Monomorphize.LambdaFacts exposing (homeType, renumbered, isExact, markComplete, markCompleteWith, widenResult, bodyOf)

{-| A specialization is one definition at one type, and its key has the lambda sets in that type. A
lambda in it has a member, whose key has the type without the sets and the sets of the values the
lambda captures. So two specializations of a definition that differ in a set the lambda does not
capture hold the same member, and a call that can only reach that member has two functions to choose
from.

This module says what there is in a specialization's type that a user of it can choose.
`Compiler.MonoOpt.LambdaHomeRun` decides from it for which lambdas there can be only one.

@docs homeType, renumbered, isExact, markComplete, markCompleteWith, widenResult, bodyOf

-}

import Array
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.Monomorphize.FixedPrefix as FixedPrefix
import Dict exposing (Dict)
import Hash
import Set exposing (Set)


{-| Returns what the type of a specialization has in it that a user can choose, or `Nothing` when
there is nothing: when no parameter and no final result has an arrow in it, and the arrows past the
definition's own parameters have no lambda set, as `widenResult` leaves them.

`arity` is the number of parameters the definition has, and `declared` its declared type. The
signatures are those of `Mono.LambdaFacts`.

-}
homeType : Dict Int (List Name) -> { arity : Int, declared : Maybe (Can.Type TypeIds.MVarId) } -> Mono.MonoType -> Maybe Mono.HomeType
homeType signatures { arity, declared } tipe =
    let
        parts : List Mono.MonoType
        parts =
            flatten tipe
    in
    if passesNoFunctions tipe && isWidePast arity tipe then
        Nothing

    else if stages tipe > arity || not (List.all (isExact signatures) parts) then
        Just Mono.Unfixed

    else
        Just (Mono.Parts (addDeclared parts (Maybe.withDefault [] (Maybe.map FixedPrefix.parts declared))))


{-| Returns the parts with their type variables numbered by the parts that they are in: the variables that are in the same
parts are in an order that is not stable, but one can stand for the other.
-}
renumbered : List Mono.TypePart -> List { arrow : Bool, declaredArrow : Bool, vars : List Int }
renumbered parts =
    let
        places : Dict Int (List Int)
        places =
            List.foldl
                (\part ( i, acc ) -> ( i + 1, Set.foldl (\v -> Dict.update v (\old -> Just (i :: Maybe.withDefault [] old))) acc part.vars ))
                ( 0, Dict.empty )
                parts
                |> Tuple.second

        numbers : Dict Int Int
        numbers =
            Dict.toList places
                |> List.sortBy Tuple.second
                |> List.indexedMap (\i ( v, _ ) -> ( v, i ))
                |> Dict.fromList
    in
    List.map
        (\part ->
            { arrow = part.arrow
            , declaredArrow = part.declaredArrow
            , vars = Set.toList part.vars |> List.filterMap (\v -> Dict.get v numbers) |> List.sort
            }
        )
        parts


{-| Pairs the parts of a type with those of the declared type. A type variable of the declared result
can stand for a function, and then there are more parts than declared ones. The extra parts come from
the type of the result, so what is declared there holds for them.
-}
addDeclared : List Mono.MonoType -> List FixedPrefix.Parts -> List Mono.TypePart
addDeclared parts declared =
    case ( parts, declared ) of
        ( [], _ ) ->
            []

        ( p :: rest, [] ) ->
            { arrow = not (hasNoArrow p), declaredArrow = True, vars = Set.empty } :: addDeclared rest []

        ( p :: rest, d :: more ) ->
            { arrow = not (hasNoArrow p), declaredArrow = d.arrow, vars = d.vars }
                :: addDeclared rest
                    (if List.isEmpty more then
                        declared

                     else
                        more
                    )


{-| Returns the parameters of every stage of a type, and then its final result.
-}
flatten : Mono.MonoType -> List Mono.MonoType
flatten tipe =
    case tipe of
        Mono.MFunction _ params ret ->
            List.map Hash.value params ++ flatten (Hash.value ret)

        _ ->
            [ tipe ]


{-| Returns how many arrows there are from a function type to its final result.
-}
stages : Mono.MonoType -> Int
stages tipe =
    case tipe of
        Mono.MFunction _ _ ret ->
            1 + stages (Hash.value ret)

        _ ->
            0


{-| Tells whether a key that has the lambda sets of a type says all there is to them. A key names a
lambda by its family (invariant LSS\_042), which leaves out what that lambda captures, and it has a
set variable without its number.
-}
isExact : Dict Int (List Name) -> Mono.MonoType -> Bool
isExact signatures tipe =
    let
        capturesNoFunction : Int -> Bool
        capturesNoFunction member =
            List.isEmpty (Maybe.withDefault [] (Dict.get member signatures))

        exact : Mono.LambdaSetAnno -> Bool
        exact anno =
            case anno of
                Mono.LSet members ->
                    List.all capturesNoFunction members

                Mono.LPartial members ->
                    List.all capturesNoFunction members

                Mono.LTop _ ->
                    True

                Mono.LVar _ ->
                    False
    in
    List.all exact (Mono.arrowAnnosInOrder tipe)


{-| Returns the graph with `lambdaFacts.complete` filled in: the lambda members whose key says all that
the code of the lambda depends on, whichever specialization holds it.

The code of a lambda follows from its source, the types of what it captures, and its own type. So the
key must have the lambda sets of each captured value that has any, and say all there is to them. The
sets in the lambda's own parameters and result are not in the key, so there must be no function in
them: a call in the lambda's body that names the one function a parameter can be in this
specialization would be wrong in another. That the arrows have no set here is not enough, as they can
have one in a specialization that only another program has. A lambda that is the root of a definition is
the definition itself and is not among them.

The types must be those the monomorphizer gave. The representation passes replace a wrapper type by
what it wraps, which can be a function, and its arrow is one of the declared type that no key has and
no user can choose.

-}
markComplete : Mono.MonoGraph -> Mono.MonoGraph
markComplete =
    markCompleteWith Set.empty


{-| Does what `markComplete` does for a graph that has the nodes of a part of the program. `elsewhere` are the members that a specialization whose node
the graph has not holds with a key that does not say all.
-}
markCompleteWith : Set Int -> Mono.MonoGraph -> Mono.MonoGraph
markCompleteWith elsewhere (Mono.MonoGraph graph) =
    let
        facts : Mono.LambdaFacts
        facts =
            graph.lambdaFacts

        incomplete : Set Int
        incomplete =
            Array.foldl
                (\maybeNode acc ->
                    case Maybe.andThen bodyOf maybeNode of
                        Just ( _, expr ) ->
                            Traverse.foldExprAccFirst (addIncomplete facts.signatures) acc expr

                        Nothing ->
                            acc
                )
                elsewhere
                graph.nodes
    in
    Mono.MonoGraph
        { graph
            | lambdaFacts =
                { facts | complete = Set.diff (Set.fromList (Dict.keys facts.signatures)) incomplete }
        }


addIncomplete : Dict Int (List Name) -> Set Int -> Mono.MonoExpr -> Set Int
addIncomplete signatures acc expr =
    case expr of
        Mono.MonoClosure info body _ ->
            case info.lssMember of
                Just member ->
                    if isComplete signatures member info body then
                        acc

                    else
                        Set.insert member acc

                Nothing ->
                    acc

        _ ->
            acc


isComplete : Dict Int (List Name) -> Int -> Mono.ClosureInfo -> Mono.MonoExpr -> Bool
isComplete signatures member info body =
    let
        described : List Name
        described =
            Maybe.withDefault [] (Dict.get member signatures)

        isKnown : ( Name, Mono.MonoExpr, Bool ) -> Bool
        isKnown ( name, value, _ ) =
            let
                tipe =
                    Mono.typeOf value
            in
            hasNoArrow tipe || (List.member name described && isExact signatures tipe)
    in
    List.all isKnown info.captures
        && List.all (\( _, tipe ) -> hasNoArrow tipe) info.params
        && hasNoArrow (Mono.typeOf body)


{-| Returns the expression of a node and the names of its parameters.
-}
bodyOf : Mono.MonoNode -> Maybe ( List Name, Mono.MonoExpr )
bodyOf node =
    case node of
        Mono.MonoDefine ((Mono.MonoClosure info _ _) as expr) _ ->
            Just ( List.map Tuple.first info.params, expr )

        Mono.MonoDefine expr _ ->
            Just ( [], expr )

        Mono.MonoTailFunc params expr _ ->
            Just ( List.map Tuple.first params, expr )

        Mono.MonoPortIncoming expr _ ->
            Just ( [], expr )

        Mono.MonoPortOutgoing expr _ ->
            Just ( [], expr )

        _ ->
            Nothing


{-| Tells whether no parameter of any stage and no final result of a type has an arrow in it.
-}
passesNoFunctions : Mono.MonoType -> Bool
passesNoFunctions tipe =
    List.all hasNoArrow (flatten tipe)


{-| Tells whether no function is in a type, so that it has no lambda set.
-}
hasNoArrow : Mono.MonoType -> Bool
hasNoArrow tipe =
    List.isEmpty (Mono.arrowAnnosInOrder tipe)


{-| Returns a function type without the lambda sets of the arrows after the first `arity`, when no
parameter of any stage and no final result has an arrow in it. Any other type is returned unchanged.
-}
widenResult : Int -> Mono.MonoType -> Mono.MonoType
widenResult arity tipe =
    if stages tipe > arity && passesNoFunctions tipe then
        widenPast arity tipe

    else
        tipe


widenPast : Int -> Mono.MonoType -> Mono.MonoType
widenPast arity tipe =
    case tipe of
        Mono.MFunction anno params ret ->
            Mono.mFunction
                (if arity > 0 then
                    anno

                 else
                    Mono.topWiden
                )
                (List.map Hash.value params)
                (widenPast (arity - 1) (Hash.value ret))

        _ ->
            tipe


{-| Tells whether the arrows of a function type after the first `arity` have no lambda set.
-}
isWidePast : Int -> Mono.MonoType -> Bool
isWidePast arity tipe =
    case tipe of
        Mono.MFunction anno _ ret ->
            (arity > 0 || Mono.isTopAnno anno) && isWidePast (arity - 1) (Hash.value ret)

        _ ->
            True
