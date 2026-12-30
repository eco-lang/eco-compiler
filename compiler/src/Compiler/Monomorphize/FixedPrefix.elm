module Compiler.Monomorphize.FixedPrefix exposing (isFixed, parts, Parts)

{-| Tells from a function's declared type alone whether a call of a partial application of it can
only mean one of its specializations, and what is in the parts of a declared type.

A partial application holds the first arguments of a function. A call through it shows the types of
the other arguments and of the result, but not those of the arguments it holds. ABI cloning makes
such a call direct, and must know them. It could look for the specializations that exist and fit the
call, but then a new use of the function in a module that has nothing to do with the call can add a
second one, and the call would be compiled in another way (relation R37 of
`design_docs/incremental-builds/14-relations-between-units.md`). So it asks this module first.

@docs isFixed, parts, Parts

-}

import Compiler.Core.Id as Id
import Compiler.Core.TypeIds as TypeIds
import Compiler.IR.Canonical as Can
import Dict exposing (Dict)
import Set exposing (Set)


{-| What a type has in it: whether there is an arrow, and which type variables.
-}
type alias Parts =
    { arrow : Bool
    , vars : Set Int
    }


none : Parts
none =
    { arrow = False, vars = Set.empty }


{-| Tells whether the types of the first `count` arguments of a function follow from those of its
other arguments and its result.

They do when each type variable of the first `count` is also in the rest, and no arrow is in the
first `count`: the same function type can have different lambda sets in two specializations.

    add : Int -> Int -> Int --           1: True

    insert : k -> v -> Dict k v -> Dict k v --           2: True

    showBoth : a -> b -> String --           1: False, nothing tells what `a` is

    map : (a -> b) -> List a -> List b --           1: False

A type with fewer than `count` arrows to go through gives `False`, also where a type variable stands
for a function.

-}
isFixed : Int -> Can.Type TypeIds.MVarId -> Bool
isFixed count tipe =
    isFixedGo count Dict.empty Set.empty tipe


{-| `isFixed` with the parts of each alias parameter in scope and the type variables of the arguments
passed so far.
-}
isFixedGo : Int -> Dict Int Parts -> Set Int -> Can.Type TypeIds.MVarId -> Bool
isFixedGo count scope held tipe =
    if count <= 0 then
        Set.isEmpty (Set.diff held (addParts scope tipe none).vars)

    else
        case tipe of
            Can.TLambda _ arg result ->
                let
                    passed =
                        addParts scope arg { arrow = False, vars = held }
                in
                not passed.arrow && isFixedGo (count - 1) scope passed.vars result

            Can.TAlias _ _ _ (Can.Filled inner) ->
                isFixedGo count scope held inner

            Can.TAlias _ _ args (Can.Holey inner) ->
                isFixedGo count (aliasScope scope args) held inner

            _ ->
                False


{-| Returns what is in each argument of a declared type, and last what is in its final result.

    map : (a -> b) -> List a -> List b --           an arrow, a and b; a; b

-}
parts : Can.Type TypeIds.MVarId -> List Parts
parts tipe =
    partsGo Dict.empty tipe


partsGo : Dict Int Parts -> Can.Type TypeIds.MVarId -> List Parts
partsGo scope tipe =
    case tipe of
        Can.TLambda _ arg result ->
            addParts scope arg none :: partsGo scope result

        Can.TAlias _ _ _ (Can.Filled inner) ->
            partsGo scope inner

        Can.TAlias _ _ args (Can.Holey inner) ->
            partsGo (aliasScope scope args) inner

        _ ->
            [ addParts scope tipe none ]


{-| Adds what a type has in it to `acc`. A type variable in `scope` is the parameter of an alias, and
stands for what its argument has in it.
-}
addParts : Dict Int Parts -> Can.Type TypeIds.MVarId -> Parts -> Parts
addParts scope tipe acc =
    case tipe of
        Can.TVar v ->
            addVar scope v acc

        Can.TLambda _ arg result ->
            addParts scope result (addParts scope arg { acc | arrow = True })

        Can.TType _ _ args ->
            List.foldl (addParts scope) acc args

        Can.TRecord fields ext ->
            let
                withFields =
                    Dict.foldl (\_ (Can.FieldType _ t) -> addParts scope t) acc fields
            in
            case ext of
                Just v ->
                    addVar scope v withFields

                Nothing ->
                    withFields

        Can.TUnit ->
            acc

        Can.TTuple a b rest ->
            List.foldl (addParts scope) acc (a :: b :: Maybe.withDefault [] (Maybe.map List.singleton rest))

        Can.TAlias _ _ _ (Can.Filled inner) ->
            addParts scope inner acc

        Can.TAlias _ _ args (Can.Holey inner) ->
            addParts (aliasScope scope args) inner acc


{-| Adds one type variable, or what it stands for.
-}
addVar : Dict Int Parts -> TypeIds.MVarId -> Parts -> Parts
addVar scope v acc =
    case Dict.get (Id.toComparable v) scope of
        Just found ->
            { arrow = acc.arrow || found.arrow, vars = Set.union found.vars acc.vars }

        Nothing ->
            { acc | vars = Set.insert (Id.toComparable v) acc.vars }


{-| Returns the scope of an alias's body: only its parameters, each with the parts of its argument.
-}
aliasScope : Dict Int Parts -> List ( TypeIds.MVarId, Can.Type TypeIds.MVarId ) -> Dict Int Parts
aliasScope scope args =
    List.foldl (\( v, t ) -> Dict.insert (Id.toComparable v) (addParts scope t none)) Dict.empty args
