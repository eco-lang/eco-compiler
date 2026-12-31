module Compiler.IR.Mono.Registry exposing
    ( KeyedHit(..)
    , emptyRegistry
    , getOrCreateSpecId
    , getOrCreateSpecIdExact, getOrCreateSpecIdKeyed, joinStored
    , lookupSpecKey, keyOf, foldlLive
    , updateRegistryType
    , EndlessCheck(..), breadthLimitMessage, createdCount, prettyGlobal, typeNodesLimitMessage
    )

{-| Monomorphization demands the same definition at the same type many times, and
this module numbers those demands so that equal ones can share one specialization. Both
engines, the substitution engine (`Compiler.Monomorphize.Subst.*`) and the solver
engine (`Compiler.Monomorphize.Solver.*`), get their numbers here.

A specialization is one definition, a `Global`, instantiated at one `MonoType`.
Its number is a `SpecId`. The record that holds the numbers is the
`SpecializationRegistry`, whose fields `Compiler.IR.Mono` describes.

A specialization is _filed_ under a `SpecKey`, a pair of global and type. A key
not seen before gets the next unused `SpecId`, and a key seen before gets the
`SpecId` it got the first time. Keys are compared as `Mono.SpecKeyMap` compares
them. `SpecId`s are handed out in order from zero, and nothing here reuses or
renumbers one.

The registry also _records_ a type for each specialization, which need not be the
type it is filed under. The three functions that get or create a `SpecId`
differ in what they record. `getOrCreateSpecId` records the type demanded.
`getOrCreateSpecIdExact` records the canonical type of the key, so that the
record does not depend on which of several demands with one key came first.
`getOrCreateSpecIdKeyed` is given the two types separately, so that demands
whose types differ only in their lambda sets can share one specialization.

The module also serves the specialization budget: the limits
`mono.limits.specBreadth`, on the number of specializations of one global, and
`mono.limits.specTypeNodes`, on the size of a type.
This module counts specializations (`createdCount`) and builds the messages for
an exceeded limit. It does not check the limits.


# Registry Operations

@docs KeyedHit
@docs emptyRegistry
@docs getOrCreateSpecId
@docs getOrCreateSpecIdExact, getOrCreateSpecIdKeyed, joinStored
@docs lookupSpecKey, keyOf, foldlLive
@docs updateRegistryType


# Specialization Budget

@docs EndlessCheck, breadthLimitMessage, createdCount, prettyGlobal, typeNodesLimitMessage

-}

import Array
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono exposing (Global, MonoType, SpecId, SpecializationRegistry)
import Dict
import Kv
import System.Crash



-- ====== REGISTRY OPERATIONS ======


{-| What `getOrCreateSpecIdExact` or `getOrCreateSpecIdKeyed` found and did for one demand.

`CreatedNew` means the key was new, so a `SpecId` was allocated and a type
recorded for it.

`HitIdentical` means the key was known and the registry is unchanged. From
`getOrCreateSpecIdKeyed` it means that the recorded type is `==` to the
demand's, or that the `SpecId` has no recorded entry. `getOrCreateSpecIdExact`
gives it for any known key, whatever the recorded type is.

`HitNoopJoin` means the key was known and joining the demand's type into the
recorded one, as `joinStored` does, changed nothing.

`HitChangedJoin` means the key was known and that join changed the recorded
type. Code translated from the old type may be out of date.

-}
type KeyedHit
    = CreatedNew
    | HitIdentical
    | HitNoopJoin
    | HitChangedJoin


{-| A registry with no specializations, whose first `SpecId` will be zero.
-}
emptyRegistry : SpecializationRegistry
emptyRegistry =
    { nextId = 0
    , mapping = Mono.specKeyMapEmpty
    , reverseMapping = Array.empty
    , countByGlobal = Kv.empty
    , symbols = Array.empty
    , lambdaPlaces = Dict.empty
    , unitModules = Dict.empty
    }


{-| Returns the registry's per-global creation counts with one more counted for
`global`.
-}
bumpCountByGlobal : Global -> SpecializationRegistry -> Kv.Kv Global Int
bumpCountByGlobal global registry =
    Kv.update global
        (\v -> Just (Maybe.withDefault 0 v + 1))
        registry.countByGlobal


{-| Returns the registry's count of the specializations created for `global`, or
zero when it has none. A demand that found an existing `SpecId` is not counted.

The count is read from `countByGlobal`, which is empty in the graph
monomorphization returns, as `Mono.SpecializationRegistry` describes.

-}
createdCount : Global -> SpecializationRegistry -> Int
createdCount global registry =
    Maybe.withDefault 0 (Kv.get global registry.countByGlobal)


{-| Returns the `SpecId` of `global` at `monoType`, allocating the next one if
the pair has none yet.

On a new key the returned registry records `( global, monoType )` under the
new `SpecId` and counts one more creation for `global`; otherwise the registry
is returned unchanged.

-}
getOrCreateSpecId : Global -> MonoType -> SpecializationRegistry -> ( SpecId, SpecializationRegistry )
getOrCreateSpecId global monoType registry =
    let
        key =
            Mono.SpecKey global monoType
    in
    case Mono.specKeyMapGet key registry.mapping of
        Just specId ->
            ( specId, registry )

        Nothing ->
            let
                specId =
                    registry.nextId
            in
            ( specId
            , { registry
                | nextId = specId + 1
                , mapping = Mono.specKeyMapInsert key specId registry.mapping
                , reverseMapping = Array.push (Just ( global, monoType )) registry.reverseMapping
                , countByGlobal = bumpCountByGlobal global registry
              }
            )


{-| Returns the `SpecId` that `global` is filed under at `keyType`, allocating
the next one if there is none yet, with `storeType` recorded for it or joined
into the type already recorded.

It is meant for a demand's own type as `storeType` and the same type with its
lambda sets widened as `keyType`, so that demands differing only in their lambda
sets share one specialization. Nothing checks that the two types are related.

On a new key, `storeType` is recorded and one more creation counted for
`global`. On a known key the recorded type becomes the join (`joinStored`) of
itself and `storeType`. One specialization then serves several demands, and
keeping only the first demand's lambda sets could claim a narrower set than a
later one uses. The `KeyedHit` says whether the recorded type changed. A known
`SpecId` without a recorded entry is left without one.

-}
getOrCreateSpecIdKeyed : Global -> MonoType -> MonoType -> SpecializationRegistry -> ( SpecId, SpecializationRegistry, KeyedHit )
getOrCreateSpecIdKeyed global keyType storeType registry =
    let
        key =
            Mono.SpecKey global keyType
    in
    case Mono.specKeyMapGet key registry.mapping of
        Just specId ->
            case Array.get specId registry.reverseMapping |> Maybe.andThen identity of
                Just ( storedGlobal, storedType ) ->
                    if storedType == storeType then
                        ( specId, registry, HitIdentical )

                    else
                        case joinStored storedType storeType of
                            ( False, _ ) ->
                                ( specId, registry, HitNoopJoin )

                            ( True, joined ) ->
                                ( specId
                                , { registry
                                    | reverseMapping =
                                        Array.set specId (Just ( storedGlobal, joined )) registry.reverseMapping
                                  }
                                , HitChangedJoin
                                )

                Nothing ->
                    ( specId, registry, HitIdentical )

        Nothing ->
            let
                specId =
                    registry.nextId
            in
            ( specId
            , { registry
                | nextId = specId + 1
                , mapping = Mono.specKeyMapInsert key specId registry.mapping
                , reverseMapping = Array.push (Just ( global, storeType )) registry.reverseMapping
                , countByGlobal = bumpCountByGlobal global registry
              }
            , CreatedNew
            )


{-| Returns the join of a demand's type `storeType` into `storedType`, paired
with whether it differs from `storedType`.

The lambda sets are joined by `Mono.joinAnnotationsChanged`. Then
`Mono.joinNumbersChanged` closes an open number to `Int` where the demand has
`Int`; an `Int` already stored stays, whatever the demand has.

-}
joinStored : MonoType -> MonoType -> ( Bool, MonoType )
joinStored storedType storeType =
    let
        ( annoChanged, joined ) =
            Mono.joinAnnotationsChanged storedType storeType
    in
    case Mono.joinNumbersChanged joined storeType of
        ( True, closed ) ->
            ( True, closed )

        ( False, _ ) ->
            ( annoChanged, joined )


{-| Returns the `SpecId` of `global` at `monoType`, allocating the next one if
the pair has none yet, and says which of the two happened.

The type recorded for a new `SpecId` is the key's canonical type
(`Mono.specKeyType`), not `monoType` itself. Two demands with one key can differ,
for example in the ids of boxed type variables, and the record must not show
which of them came first.

A known key leaves the registry unchanged and gives `HitIdentical`. What is
identical is the key: the recorded type can differ from `monoType`, and
`updateRegistryType` may have replaced it since.

-}
getOrCreateSpecIdExact : Global -> MonoType -> SpecializationRegistry -> ( SpecId, SpecializationRegistry, KeyedHit )
getOrCreateSpecIdExact global monoType registry =
    let
        ( specId, registry1 ) =
            getOrCreateSpecId global monoType registry
    in
    if registry1.nextId > registry.nextId then
        ( specId, updateRegistryType specId (Mono.specKeyType monoType) registry1, CreatedNew )

    else
        ( specId, registry1, HitIdentical )


{-| Returns `global` as a reader would name it: `Module.name (author/project)`
for a top-level value, `.field` for an accessor.
-}
prettyGlobal : Global -> String
prettyGlobal global =
    case global of
        Mono.Global (ModuleName.Canonical ( author, project ) moduleName) name ->
            moduleName ++ "." ++ name ++ " (" ++ author ++ "/" ++ project ++ ")"

        Mono.Accessor field ->
            "." ++ field


{-| Whether the engine that exceeds a limit has a check of its own that finds
specializations without end. The advice of the two messages follows from it.

`NoEndlessCheck` is for an engine that has none, so the limit is what stops
polymorphic recursion. With `EndlessCheckPassed` such a program is refused for
that reason (`Compiler.Monomorphize.Solver.PolymorphicRecursion`), and the
message is for a program that the check found nothing in.

-}
type EndlessCheck
    = NoEndlessCheck
    | EndlessCheckPassed


{-| Builds the error message for `global` having more specializations than the
breadth `limit` allows. It names the global, `count` as the number created,
the limit and the `eco-config.json` key `mono.limits.specBreadth`, and ends with
advice on the usual cause and the remedies.
-}
breadthLimitMessage : EndlessCheck -> Global -> Int -> Int -> String
breadthLimitMessage check global count limit =
    "specialization budget exceeded for "
        ++ prettyGlobal global
        ++ "\n  "
        ++ String.fromInt count
        ++ " specializations created (limit "
        ++ String.fromInt limit
        ++ ", mono.limits.specBreadth)"
        ++ watchdogAdvice check "more specializations of one definition" "mono.limits.specBreadth"


{-| Builds the error message for a type demanded of `global` having more than
`limit` nodes. It names the global, the limit and the `eco-config.json` key
`mono.limits.specTypeNodes`, and ends with advice on the usual cause and
the remedies.
-}
typeNodesLimitMessage : EndlessCheck -> Global -> Int -> String
typeNodesLimitMessage check global limit =
    "specialization type too large for "
        ++ prettyGlobal global
        ++ "\n  a demanded type exceeds "
        ++ String.fromInt limit
        ++ " logical nodes (mono.limits.specTypeNodes)"
        ++ watchdogAdvice check "a larger type" "mono.limits.specTypeNodes"


{-| The advice that ends both budget messages: the usual cause, the remedies, and
how to get a report of the specializations per global. `what` is what the program
needs beyond the limit, and `setting` the key of the limit.
-}
watchdogAdvice : EndlessCheck -> String -> String -> String
watchdogAdvice check what setting =
    (case check of
        NoEndlessCheck ->
            "\n  This usually means polymorphic recursion reached the monomorphizer — commonly an"
                ++ "\n  ANNOTATED, MUTUALLY RECURSIVE cycle whose members call each other at growing"
                ++ "\n  type instantiations — or unbounded type growth. Break the chain with a concrete"
                ++ "\n  type annotation at the recursive call site, or raise the limit if the program"
                ++ "\n  is legitimately this large."

        EndlessCheckPassed ->
            "\n  The program needs "
                ++ what
                ++ " than the limit allows. I looked"
                ++ "\n  for polymorphic recursion without end, and found none."
                ++ "\n  Raise "
                ++ setting
                ++ " in eco-config.json, or use the definition at fewer or smaller types."
    )
        ++ "\n  Inspect with ECO_REPORT_LSS=1 (see \"top specs/global\")."


{-| Returns the registry with `actualType` recorded as the type of `specId`,
keeping its global. A `specId` with no recorded entry leaves the registry
unchanged.

Only the recorded type changes: the specialization stays filed under the key
it was created with.

-}
updateRegistryType : SpecId -> MonoType -> SpecializationRegistry -> SpecializationRegistry
updateRegistryType specId actualType registry =
    case Array.get specId registry.reverseMapping |> Maybe.andThen identity of
        Nothing ->
            registry

        Just ( global, _ ) ->
            { registry
                | reverseMapping =
                    Array.set specId (Just ( global, actualType )) registry.reverseMapping
            }


{-| Returns the global and type recorded for `specId`, or `Nothing` when there
is no recorded entry for it.
-}
lookupSpecKey : SpecId -> SpecializationRegistry -> Maybe ( Global, MonoType )
lookupSpecKey specId registry =
    Array.get specId registry.reverseMapping |> Maybe.andThen identity


{-| Returns the global and type recorded for `specId`, and crashes the compiler
when there is no recorded entry. It is for a `SpecId` that must have one;
`lookupSpecKey` is the form that does not crash.
-}
keyOf : SpecId -> SpecializationRegistry -> ( Global, MonoType )
keyOf specId registry =
    case lookupSpecKey specId registry of
        Just key ->
            key

        Nothing ->
            System.Crash.crash ("Registry.keyOf: MONO_005 no registry entry for SpecId " ++ String.fromInt specId)


{-| Folds `f` over the specializations that have a recorded entry, in ascending
`SpecId` order, with the global and type recorded for each. A `SpecId` whose
entry has been cleared is skipped.
-}
foldlLive : (SpecId -> Global -> MonoType -> a -> a) -> a -> SpecializationRegistry -> a
foldlLive f acc0 registry =
    Array.foldl
        (\entry ( specId, acc ) ->
            case entry of
                Just ( global, monoType ) ->
                    ( specId + 1, f specId global monoType acc )

                Nothing ->
                    ( specId + 1, acc )
        )
        ( 0, acc0 )
        registry.reverseMapping
        |> Tuple.second
