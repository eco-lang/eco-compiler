module Compiler.IR.Mono exposing
    ( AnnoCoverage, CallInfo, CallKind(..), CallModel(..), CallbackStamp(..), CaptureABI, ClosureInfo
    , ClosureKind(..), ClosureKindId(..), Constraint(..), ContainerKind(..), CtorShape, Decider(..)
    , Global(..), LambdaId(..), LambdaSetAnno(..), LayoutMap, Literal(..), MainInfo(..)
    , MaybeClosureKind, MemberOrigin(..), MonoChoice(..), MonoDef(..), MonoDestructor(..), MonoDtPath(..)
    , MonoExpr(..), MonoGraph(..), MonoNode(..), MonoPath(..), MonoType(..), PortRegistration
    , TupleShape(..), tupleArity, tupleContainerKind, tupleIndexedMap, tupleMap, tupleMap2, tupleMapAccum, tupleMapAccumR, tupleOf, tupleToList
    , SpecId, SpecKey(..), SpecKeyMap, SpecMap, SpecializationRegistry
    , LambdaFacts, HomeType(..), TypePart, noLambdaFacts
    , ReprInfo, NullableInfo, NullWord, emptyNullWord, nullWordMaxIndex, nullMaxDepth, TagForm(..), emptyReprInfo
    , annoCoverage, annoCovers, arrowAnnosInOrder, clearLssTables, collectAnnoMembers
    , containsAnyMVar, afterOneArgument, decomposeFunctionType, peelArgs, defaultCallInfo, dtPathType, emptyAnnoCoverage
    , enrichAnnotations, eqKeyLayout, eqKeySpec, eqLayout, eqModuloTopLabel, layoutKeyOf
    , getMonoPathType, hasTopAnno, headAnno, isFunctionType, isTopAnno
    , portPayloadType, portLeafValueType, programFlagsType
    , joinAnnotationsChanged, joinNumbersChanged, joinCollisionCells, layoutMapEmpty, layoutMapFoldl, layoutMapGet
    , layoutMapInsert, layoutMapMap, layoutMapMember, layoutMapValues, layoutMapSize, layoutMapIsEmpty
    , LayoutSet, layoutSetEmpty, layoutSetInsert, layoutSetMember, layoutSetFromList, layoutSetUnion, layoutSetSize
    , hashChild, mCustom, mFunction
    , mList, mRecord, mTuple, monoTypeToDebugString, monoTypesToElm, nodeType, overlayAnnotations
    , recoverStoredSets, resolveNumberType, resultTypeOf, shallowLayoutKey, singletonHeadMember
    , specKeyMapEmpty, specKeyMapGet, specKeyMapInsert, specKeyMapIsEmpty, specKeyMapToList, specKeyType
    , specMapEmpty, specMapFoldl
    , specMapGet, specMapInsert, specMapIsEmpty, specMapRemove, specMapSingleton, specMapSize
    , specMapToList, specMapValues, stageParamTypes, stageReturnType, tkClassCall, tkClassCase
    , tkClassDestr, tkClassIf, tkClassLambda, tkClassLet, tkClassLit, tkClassLocal
    , tkClassMisc, tkClassParam, tkEdge, tkLegacy, tkPoison, tkWiden
    , toComparableGlobal, toComparableMonoType, toComparableLayoutType, topAbi, topDeclOther, topDeclStoreC, topDeclZonk
    , topEdge, topKindLabel, topLegacy, topOfKind, topPoison, topSynth
    , topWiden, typeHasResidualNumber, typeNodesWithin, typeOf, unionAnno, unionSortedInts
    , widenSets
    )

{-| The typed back ends compile a program whose definitions have been specialized:
one used at several types can appear as several copies, and each expression has
a type from which code generation chooses a representation. This module defines
that program, the monomorphized IR, and the types it is written in.

A _specialization_ (spec) is one definition at one type. A monomorphizer, either
`Compiler.Monomorphize.Subst.Monomorphize` (the substitution engine) or
`Compiler.Monomorphize.Solver.Monomorphize` (the solver engine), numbers each one with a
`SpecId`, records it in the `SpecializationRegistry` under its `SpecKey`, and
stores its code as a `MonoNode` in the `MonoGraph`, at the SpecId's index of
the node array. Expressions (`MonoExpr`) refer to other specializations by
SpecId.

A `MonoType` is the type of a value at run time. It is specialized to the
types the program uses, but it is not always free of type variables. An
`MVar _ CEcoValue` is a variable not known to be a number. It may reach code
generation, which treats its value as boxed. An `MVar _ CNumber` is a `number`
variable that is not yet decided. It must not reach code generation:
`Compiler.Monomorphize.Prune` closes each one to `MInt` with
`resolveNumberType`.

Most of the file serves three ideas.

The first is keying. Many tables are keyed by `MonoType`, and building a
comparable string from a large type at every lookup is costly. Every composite
`MonoType` (a list, tuple, record, custom type or function) is therefore built
by `mList`, `mTuple`, `mRecord`, `mCustom` or `mFunction` with a lazy hash slot
(`Hash.hashed`), and holds its children as `Hashed MonoType`, so a `Kv` keyed
by a type can read stored hashes instead of walking it. There are two keys on
`MonoType`. The _spec key_ (`eqKeySpec`, `toComparableMonoType`, and the
`SpecMap` and `SpecKeyMap` maps) tells arrows apart by their lambda sets. The
_layout key_ (`eqKeyLayout`, `toComparableLayoutType` and the `LayoutMap` maps)
ignores lambda sets. Both keys treat `MVar _ CNumber` as `MInt`, treat every
`MVar _ CEcoValue` alike whatever its id, and ignore a ⊤'s provenance code, so
two types can share a key without being `==`. The two forms of the spec key
differ on an `LPartial`, as `eqKeySpec` describes.

The second is lambda sets. Every arrow of a function type carries a
`LambdaSetAnno` saying which function values can flow through it, so that a
call through an arrow known to carry one function can be made directly. The
annotations form a lattice, described on `LambdaSetAnno`; this module has its
join (`unionAnno` on annotations, `joinAnnotationsChanged` on types), its widening
to ⊤ (`widenSets`), merges that copy annotations from one type onto another of
the same shape (`overlayAnnotations`, `enrichAnnotations`,
`recoverStoredSets`), and helpers that count annotations for reports.

The third is function staging. A curried function type is a chain of
`MFunction`s, each taking one or more arguments. A _segmentation_ lists how
many arguments each stage takes, so `MFunction _ [ a, b ] (MFunction _ [ c ] d)`
has segmentation `[2, 1]`. The helpers near the end of the file take such a
type apart, and the `CallInfo` of a `MonoCall` records how the call is to be
made.


# Types

@docs AnnoCoverage, CallInfo, CallKind, CallModel, CallbackStamp, CaptureABI, ClosureInfo
@docs ClosureKind, ClosureKindId, Constraint, ContainerKind, CtorShape, Decider
@docs Global, LambdaId, LambdaSetAnno, LayoutMap, Literal, MainInfo
@docs MaybeClosureKind, MemberOrigin, MonoChoice, MonoDef, MonoDestructor, MonoDtPath
@docs MonoExpr, MonoGraph, MonoNode, MonoPath, MonoType, PortRegistration
@docs TupleShape, tupleArity, tupleContainerKind, tupleIndexedMap, tupleMap, tupleMap2, tupleMapAccum, tupleMapAccumR, tupleOf, tupleToList
@docs SpecId, SpecKey, SpecKeyMap, SpecMap, SpecializationRegistry
@docs LambdaFacts, HomeType, TypePart, noLambdaFacts
@docs ReprInfo, NullableInfo, NullWord, emptyNullWord, nullWordMaxIndex, nullMaxDepth, TagForm, emptyReprInfo


# Functions

@docs annoCoverage, annoCovers, arrowAnnosInOrder, clearLssTables, collectAnnoMembers
@docs containsAnyMVar, afterOneArgument, decomposeFunctionType, peelArgs, defaultCallInfo, dtPathType, emptyAnnoCoverage
@docs enrichAnnotations, eqKeyLayout, eqKeySpec, eqLayout, eqModuloTopLabel, layoutKeyOf
@docs getMonoPathType, hasTopAnno, headAnno, isFunctionType, isTopAnno
@docs portPayloadType, portLeafValueType, programFlagsType
@docs joinAnnotationsChanged, joinNumbersChanged, joinCollisionCells, layoutMapEmpty, layoutMapFoldl, layoutMapGet
@docs layoutMapInsert, layoutMapMap, layoutMapMember, layoutMapValues, layoutMapSize, layoutMapIsEmpty
@docs LayoutSet, layoutSetEmpty, layoutSetInsert, layoutSetMember, layoutSetFromList, layoutSetUnion, layoutSetSize
@docs hashChild, mCustom, mFunction
@docs mList, mRecord, mTuple, monoTypeToDebugString, monoTypesToElm, nodeType, overlayAnnotations
@docs recoverStoredSets, resolveNumberType, resultTypeOf, shallowLayoutKey, singletonHeadMember
@docs specKeyMapEmpty, specKeyMapGet, specKeyMapInsert, specKeyMapIsEmpty, specKeyMapToList, specKeyType
@docs specMapEmpty, specMapFoldl
@docs specMapGet, specMapInsert, specMapIsEmpty, specMapRemove, specMapSingleton, specMapSize
@docs specMapToList, specMapValues, stageParamTypes, stageReturnType, tkClassCall, tkClassCase
@docs tkClassDestr, tkClassIf, tkClassLambda, tkClassLet, tkClassLit, tkClassLocal
@docs tkClassMisc, tkClassParam, tkEdge, tkLegacy, tkPoison, tkWiden
@docs toComparableGlobal, toComparableMonoType, toComparableLayoutType, topAbi, topDeclOther, topDeclStoreC, topDeclZonk
@docs topEdge, topKindLabel, topLegacy, topOfKind, topPoison, topSynth
@docs topWiden, typeHasResidualNumber, typeNodesWithin, typeOf, unionAnno, unionSortedInts
@docs widenSets

-}

import Array exposing (Array)
import Compiler.Core.Annotation exposing (Region)
import Compiler.Core.Id as Id
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds exposing (MVarId)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.DecisionTree.Test as DT
import Compiler.IR.Mono.Loaded exposing (Loaded)
import Data.BitSet as BitSet exposing (BitSet)
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash exposing (Hashed)
import Kv exposing (Kv)
import Set exposing (Set)



-- ============================================================================
-- ====== MONOMORPHIC TYPES ======
-- ============================================================================


{-| The type of a value at run time, after monomorphization.

`MInt`, `MFloat`, `MBool`, `MChar`, `MString` and `MUnit` are the built-in
types of those names.

`MList`, `MTuple`, `MRecord`, `MCustom` and `MFunction` are the composite
types. Build them with the matching smart constructor (`mList`, `mTuple`,
`mRecord`, `mCustom`, `mFunction`), which gives the node its hash slot.

Every child type of a composite is held as a `Hashed MonoType` (built with
`hashChild`), so that hashing a node, as a `Kv` key does, can read a child's
stored hash instead of walking it. The smart constructors take plain children
and wrap them; code that reads a child unwraps it with `Hash.value`.

`MTuple` carries its two or three element types in order. `MRecord` carries its
field types by name; it says nothing about the order or layout of the fields at
run time, which code generation decides. `MCustom` carries the type's home
module, its name and its type arguments. Its constructors are not part of the
type: the graph's `ctorShapes` has them.

`MFunction` is one stage of a function: it takes all of its argument types at
once and returns its result type, which may be another `MFunction`. Its
`LambdaSetAnno` says which function values can flow through this arrow.
Monomorphization reads each source arrow as one stage, so `a -> b -> c` is
`MFunction _ [ a ] (MFunction _ [ b ] c)`; later passes may regroup the
arguments into fewer, wider stages.

`MVar` is a type variable that monomorphization left open, with a
`Constraint` that says what it may stand for. Its `MVarId` is a program-wide
type-variable id (`Compiler.Core.TypeIds`).

-}
type MonoType
    = MInt
    | MFloat
    | MBool
    | MChar
    | MString
    | MUnit
    | MList (Hashed MonoType)
    | MTuple (TupleShape (Hashed MonoType))
    | MRecord (Dict Name (Hashed MonoType))
    | MCustom ModuleName.Canonical Name (List (Hashed MonoType))
    | MFunction LambdaSetAnno (List (Hashed MonoType)) (Hashed MonoType)
    | MVar MVarId Constraint


{-| What an open type variable in a `MonoType` may stand for, which decides
whether it may reach code generation.

`CEcoValue` marks a variable not known to be a number. It may reach code
generation, which treats it as a boxed value. A variable constrained to
`comparable`, `appendable` or `compappend` is also `CEcoValue`.

`CNumber` marks a `number` variable that has not yet been decided between
`Int` and `Float`. It must not reach code generation.
`Compiler.Monomorphize.Prune` closes every one it finds to `MInt` with
`resolveNumberType`, along with any `CEcoValue` variable that was found to be
a number after it was stamped.

-}
type Constraint
    = CEcoValue
    | CNumber


{-| The elements of a tuple, in order. Elm tuples have two or three elements,
which Canonicalize enforces, so these are the only two shapes. `MTuple` holds
its element types in one, and `MonoTupleCreate` its element expressions.
-}
type TupleShape a
    = T2 a a
    | T3 a a a


{-| Returns the elements in order.
-}
tupleToList : TupleShape a -> List a
tupleToList shape =
    case shape of
        T2 a b ->
            [ a, b ]

        T3 a b c ->
            [ a, b, c ]


{-| Returns the shape of a tuple given as its first two elements and an
optional third, the form `Can.TTuple` and `Can.Tuple` use.
-}
tupleOf : a -> a -> Maybe a -> TupleShape a
tupleOf a b rest =
    case rest of
        Nothing ->
            T2 a b

        Just c ->
            T3 a b c


{-| Returns the number of elements, 2 or 3.
-}
tupleArity : TupleShape a -> Int
tupleArity shape =
    case shape of
        T2 _ _ ->
            2

        T3 _ _ _ ->
            3


{-| Applies `f` to each element.
-}
tupleMap : (a -> b) -> TupleShape a -> TupleShape b
tupleMap f shape =
    case shape of
        T2 a b ->
            T2 (f a) (f b)

        T3 a b c ->
            T3 (f a) (f b) (f c)


{-| Applies `f` to each element and its index, counted from 0.
-}
tupleIndexedMap : (Int -> a -> b) -> TupleShape a -> TupleShape b
tupleIndexedMap f shape =
    case shape of
        T2 a b ->
            T2 (f 0 a) (f 1 b)

        T3 a b c ->
            T3 (f 0 a) (f 1 b) (f 2 c)


{-| Combines two shapes element by element, or returns `Nothing` when one has
two elements and the other three.
-}
tupleMap2 : (a -> b -> c) -> TupleShape a -> TupleShape b -> Maybe (TupleShape c)
tupleMap2 f sa sb =
    case ( sa, sb ) of
        ( T2 a1 b1, T2 a2 b2 ) ->
            Just (T2 (f a1 a2) (f b1 b2))

        ( T3 a1 b1 c1, T3 a2 b2 c2 ) ->
            Just (T3 (f a1 a2) (f b1 b2) (f c1 c2))

        _ ->
            Nothing


{-| Applies `f` to each element from first to last, threading `acc` through, and
returns the new elements in their places with the final `acc`.
-}
tupleMapAccum : (a -> s -> ( b, s )) -> s -> TupleShape a -> ( TupleShape b, s )
tupleMapAccum f acc shape =
    case shape of
        T2 a b ->
            let
                ( a1, acc1 ) =
                    f a acc

                ( b1, acc2 ) =
                    f b acc1
            in
            ( T2 a1 b1, acc2 )

        T3 a b c ->
            let
                ( a1, acc1 ) =
                    f a acc

                ( b1, acc2 ) =
                    f b acc1

                ( c1, acc3 ) =
                    f c acc2
            in
            ( T3 a1 b1 c1, acc3 )


{-| Applies `f` to each element from last to first, threading `acc` through, and
returns the new elements in their places with the final `acc`.
-}
tupleMapAccumR : (a -> s -> ( b, s )) -> s -> TupleShape a -> ( TupleShape b, s )
tupleMapAccumR f acc shape =
    case shape of
        T2 a b ->
            let
                ( b1, acc1 ) =
                    f b acc

                ( a1, acc2 ) =
                    f a acc1
            in
            ( T2 a1 b1, acc2 )

        T3 a b c ->
            let
                ( c1, acc1 ) =
                    f c acc

                ( b1, acc2 ) =
                    f b acc1

                ( a1, acc3 ) =
                    f a acc2
            in
            ( T3 a1 b1 c1, acc3 )



-- ============================================================================
-- ====== STRUCTURAL HASHES AND SMART CONSTRUCTORS ======
-- ============================================================================


{-| Returns a number from 1 to 7 standing for a leaf type in both keys, or 0
for a composite type.

It makes the same two merges as the keys: `MVar _ CNumber` gets the number of
`MInt`, and every `MVar _ CEcoValue` gets the same number whatever its id.

-}
leafKeyTag : MonoType -> Int
leafKeyTag mt =
    case mt of
        MInt ->
            1

        MFloat ->
            2

        MBool ->
            3

        MChar ->
            4

        MString ->
            5

        MUnit ->
            6

        MVar _ constraint ->
            case constraint of
                CEcoValue ->
                    7

                CNumber ->
                    1

        _ ->
            0


{-| Returns a child type wrapped for a composite node, as `Hash.hashed` wraps it.
Each leaf type but `MVar` is wrapped once, in a top-level constant, and that
shared value is returned.
-}
hashChild : MonoType -> Hashed MonoType
hashChild t =
    case t of
        MInt ->
            hashedMInt

        MFloat ->
            hashedMFloat

        MBool ->
            hashedMBool

        MChar ->
            hashedMChar

        MString ->
            hashedMString

        MUnit ->
            hashedMUnit

        _ ->
            Hash.hashed t


{-| The shared wrapped `MInt`, for `hashChild`.
-}
hashedMInt : Hashed MonoType
hashedMInt =
    Hash.hashed MInt


{-| The shared wrapped `MFloat`, for `hashChild`.
-}
hashedMFloat : Hashed MonoType
hashedMFloat =
    Hash.hashed MFloat


{-| The shared wrapped `MBool`, for `hashChild`.
-}
hashedMBool : Hashed MonoType
hashedMBool =
    Hash.hashed MBool


{-| The shared wrapped `MChar`, for `hashChild`.
-}
hashedMChar : Hashed MonoType
hashedMChar =
    Hash.hashed MChar


{-| The shared wrapped `MString`, for `hashChild`.
-}
hashedMString : Hashed MonoType
hashedMString =
    Hash.hashed MString


{-| The shared wrapped `MUnit`, for `hashChild`.
-}
hashedMUnit : Hashed MonoType
hashedMUnit =
    Hash.hashed MUnit


{-| Builds the list type of `inner`, with its hash slot.
-}
mList : MonoType -> MonoType
mList inner =
    Hash.value (Hash.hashed (MList (hashChild inner)))


{-| Builds the tuple type of `shape`, with its hash slot.
-}
mTuple : TupleShape MonoType -> MonoType
mTuple shape =
    Hash.value (Hash.hashed (MTuple (tupleMap hashChild shape)))


{-| Builds the record type with `fields`, with its hash slot.
-}
mRecord : Dict Name MonoType -> MonoType
mRecord fields =
    Hash.value (Hash.hashed (MRecord (Dict.map (\_ t -> hashChild t) fields)))


{-| Builds the custom type `name` from module `canonical`, applied to `args`,
with its hash slot.
-}
mCustom : ModuleName.Canonical -> Name -> List MonoType -> MonoType
mCustom canonical name args =
    Hash.value (Hash.hashed (MCustom canonical name (List.map hashChild args)))


{-| Builds the function stage that takes `args` and returns `ret`, with lambda
set `anno` on its arrow, and with its hash slot.
-}
mFunction : LambdaSetAnno -> List MonoType -> MonoType -> MonoType
mFunction anno args ret =
    Hash.value (Hash.hashed (MFunction anno (List.map hashChild args) (hashChild ret)))


{-| Returns whether two types have the same spec key, the key that tells arrows
apart by their lambda sets. The `SpecMap` and `SpecKeyMap` maps compare types
exactly as this does.

A type with an `LPartial` on any arrow has the same spec key only as a type
`==` to it.

Comparing `toComparableMonoType` strings gives the same answer except in two
cases. The string writes `LPartial xs` as it writes `LSet xs`, so it can equate
types that this tells apart. And two different record types can share a string,
because the string runs field names and field types together (`{ bIaUb : Int }`
and `{ b : Int, bIa : () }` both give `R(bIaUbI)`).

-}
eqKeySpec : MonoType -> MonoType -> Bool
eqKeySpec a b =
    identicalOr True a b


{-| Returns whether two types have the same layout key, the key that ignores
lambda sets. The `LayoutMap` maps compare types exactly as this does.

`eqLayout` also ignores lambda sets but is finer than this: it tells apart
`MVar _ CNumber` from `MInt`, which the key treats as one.

-}
eqKeyLayout : MonoType -> MonoType -> Bool
eqKeyLayout a b =
    identicalOr False a b


{-| Returns whether two types have the same key, trying `a == b` before the
walk in `eqKeyWith`. `annoSensitive` chooses the spec key (`True`) or the
layout key (`False`).

Two `==` types have the same key, because `==` is finer than either key. The
test is made once, here, and not at every level of the walk, so a pair that
differs pays for one `==` and one walk.

-}
identicalOr : Bool -> MonoType -> MonoType -> Bool
identicalOr annoSensitive a b =
    (a == b) || eqKeyWith annoSensitive a b


{-| Returns whether two types have the same key, by walking both. Composite
types match when their constructors, names and children match; arrows also
need equal annotations under `annoKeyEq` when `annoSensitive` is `True`; leaves
match when `leafKeyTag` gives them the same non-zero number.
-}
eqKeyWith : Bool -> MonoType -> MonoType -> Bool
eqKeyWith annoSensitive a b =
    case ( a, b ) of
        ( MList xa, MList xb ) ->
            eqKeyWith annoSensitive (Hash.value xa) (Hash.value xb)

        ( MTuple xsa, MTuple xsb ) ->
            eqKeyList annoSensitive (tupleToList xsa) (tupleToList xsb)

        ( MRecord fieldsA, MRecord fieldsB ) ->
            eqFieldsBy (eqKeyWith annoSensitive) fieldsA fieldsB

        ( MCustom homeA nameA argsA, MCustom homeB nameB argsB ) ->
            nameA == nameB && homeA == homeB && eqKeyList annoSensitive argsA argsB

        ( MFunction annoA argsA retA, MFunction annoB argsB retB ) ->
            (not annoSensitive || annoKeyEq annoA annoB)
                && eqKeyList annoSensitive argsA argsB
                && eqKeyWith annoSensitive (Hash.value retA) (Hash.value retB)

        _ ->
            let
                tagA =
                    leafKeyTag a
            in
            tagA /= 0 && tagA == leafKeyTag b


{-| Returns whether two arrow annotations are the same in the spec key. Any ⊤
matches any ⊤, whatever the provenance codes; `LVar i` matches only `LVar i`;
`LSet xs` matches only `LSet xs`.

It returns `False` for any pair that includes an `LPartial`, even `LPartial xs`
against itself or against `LSet xs`, which the string key
(`toComparableFragments`) writes alike.

-}
annoKeyEq : LambdaSetAnno -> LambdaSetAnno -> Bool
annoKeyEq a b =
    case ( a, b ) of
        ( LSet xs, LSet ys ) ->
            xs == ys

        ( LVar i, LVar j ) ->
            i == j

        ( LTop _, LTop _ ) ->
            True

        _ ->
            False


{-| Returns whether two type lists have the same length and the same key at
each position, as `eqKeyWith` decides it.
-}
eqKeyList : Bool -> List (Hashed MonoType) -> List (Hashed MonoType) -> Bool
eqKeyList annoSensitive xs ys =
    case ( xs, ys ) of
        ( [], [] ) ->
            True

        ( x :: restX, y :: restY ) ->
            eqKeyWith annoSensitive (Hash.value x) (Hash.value y) && eqKeyList annoSensitive restX restY

        _ ->
            False


{-| Returns whether two record field maps have the same field names, with the
field types under each name equal under `eq`. It looks each field of
`fieldsA` up in `fieldsB` and builds no list.

The size test is needed: the lookups only show that the names of `fieldsA` are
among those of `fieldsB`, and equal sizes make the two sets of names the same.

-}
eqFieldsBy : (MonoType -> MonoType -> Bool) -> Dict Name (Hashed MonoType) -> Dict Name (Hashed MonoType) -> Bool
eqFieldsBy eq fieldsA fieldsB =
    (Dict.size fieldsA == Dict.size fieldsB)
        && Dict.foldl
            (\name ta ok ->
                ok
                    && (case Dict.get name fieldsB of
                            Just tb ->
                                eq (Hash.value ta) (Hash.value tb)

                            Nothing ->
                                False
                       )
            )
            True
            fieldsA





-- ============================================================================
-- ====== HASH-KEYED MONOTYPE MAPS ======
-- ============================================================================


{-| A table keyed by `MonoType` under the layout key, which ignores lambda sets:
two types that differ only in the annotations on their arrows are one key.

Two types are the same key exactly when `eqKeyLayout` holds between them. An
entry keeps the type it was first stored under, and iteration follows the order
in which keys were first inserted.

`LayoutMap`, `SpecMap` and `SpecKeyMap` are separate opaque types, each built
and read only with its own family of functions (`layoutMap*` here), so a
layout-keyed map cannot be read with the spec key by mistake.

-}
type LayoutMap v
    = LayoutMap (KeyedTable (Hashed MonoType) MonoType v)


{-| A table keyed by `MonoType` under the spec key, which tells arrows apart by
their lambda sets: two types are the same key exactly when `eqKeySpec` holds
between them. It is built and read with the `specMap*` functions.

An entry keeps the type it was first stored under, and iteration follows
insertion order, a key removed and inserted again counting as new.

-}
type SpecMap v
    = SpecMap (KeyedTable (Hashed MonoType) MonoType v)


{-| The store under `LayoutMap`, `SpecMap` and `SpecKeyMap`: a `Kv` keyed by a
projection `pk` of each key, whose `==` is the map's key equality, holding for
each entry the key it was first inserted with (`k`), its value, and a sequence
number.

The `Int` is the next sequence number. Every insert takes one, and an insert
that replaces the value of a key already present keeps the entry's own number
and stored key, so sorting the entries on their numbers gives insertion order,
a key removed and inserted again counting as new. A `Kv` iterates in hash
order, so `tableEntries` sorts.

-}
type KeyedTable pk k v
    = KeyedTable Int (Kv pk (KeyedEntry k v))


{-| One entry of a `KeyedTable`: its sequence number, the key it was first
inserted with, and its value.
-}
type KeyedEntry k v
    = KeyedEntry Int k v


{-| The empty table.
-}
tableEmpty : KeyedTable pk k v
tableEmpty =
    KeyedTable 0 Kv.empty


{-| Returns the value stored under the projected key `pk`, if any.
-}
tableGet : pk -> KeyedTable pk k v -> Maybe v
tableGet pk (KeyedTable _ kv) =
    case Kv.get pk kv of
        Just (KeyedEntry _ _ v) ->
            Just v

        Nothing ->
            Nothing


{-| Returns whether a value is stored under the projected key `pk`.
-}
tableMember : pk -> KeyedTable pk k v -> Bool
tableMember pk (KeyedTable _ kv) =
    Kv.member pk kv


{-| Stores `value` under the projected key `pk` of `key`. If the key is already
present, only its value is replaced: the stored key and its place in insertion
order stay as they were.
-}
tableInsert : pk -> k -> v -> KeyedTable pk k v -> KeyedTable pk k v
tableInsert pk key value (KeyedTable nextSeq kv) =
    KeyedTable (nextSeq + 1)
        (Kv.update pk
            (\old ->
                case old of
                    Just (KeyedEntry seq storedKey _) ->
                        Just (KeyedEntry seq storedKey value)

                    Nothing ->
                        Just (KeyedEntry nextSeq key value)
            )
            kv
        )


{-| Removes the entry under the projected key `pk`, if any.
-}
tableRemove : pk -> KeyedTable pk k v -> KeyedTable pk k v
tableRemove pk (KeyedTable nextSeq kv) =
    KeyedTable nextSeq (Kv.remove pk kv)


{-| Returns the number of entries.
-}
tableSize : KeyedTable pk k v -> Int
tableSize (KeyedTable _ kv) =
    Kv.size kv


{-| Returns whether the table has no entries.
-}
tableIsEmpty : KeyedTable pk k v -> Bool
tableIsEmpty (KeyedTable _ kv) =
    Kv.isEmpty kv


{-| Returns every entry in insertion order, by sorting on the sequence numbers.
-}
tableEntries : KeyedTable pk k v -> List (KeyedEntry k v)
tableEntries (KeyedTable _ kv) =
    Kv.foldUnordered (\_ entry acc -> entry :: acc) [] kv
        |> List.sortBy (\(KeyedEntry seq _ _) -> seq)


{-| Folds `step` over the stored keys and values in insertion order.
-}
tableFoldl : (k -> v -> b -> b) -> b -> KeyedTable pk k v -> b
tableFoldl step init table =
    List.foldl (\(KeyedEntry _ k v) acc -> step k v acc) init (tableEntries table)


{-| Applies `f` to every value, with its stored key. Keys and order are
unchanged.
-}
tableMap : (k -> a -> b) -> KeyedTable pk k a -> KeyedTable pk k b
tableMap f (KeyedTable nextSeq kv) =
    KeyedTable nextSeq (Kv.map (\_ (KeyedEntry seq k v) -> KeyedEntry seq k (f k v)) kv)


{-| Returns the stored keys and values in insertion order.
-}
tableToList : KeyedTable pk k v -> List ( k, v )
tableToList table =
    List.map (\(KeyedEntry _ k v) -> ( k, v )) (tableEntries table)


{-| Returns the values in insertion order.
-}
tableValues : KeyedTable pk k v -> List v
tableValues table =
    List.map (\(KeyedEntry _ _ v) -> v) (tableEntries table)


{-| What normalizing a type to a map key gave: the type is already its own
key (`KeySame`), its key is another type (`KeyChanged`), or, under the spec key
only, it has an `LPartial` arrow and is its own key unnormalized
(`KeyPartial`, see `specKeyOf`).
-}
type KeyNorm
    = KeySame
    | KeyChanged MonoType
    | KeyPartial


{-| The ⊤ every normalized key carries in place of any ⊤ (spec key) or of any
annotation (layout key).
-}
keyTop : LambdaSetAnno
keyTop =
    LTop tkPoison


{-| Returns the layout key of a type, as a `Hashed` value: the type with
every arrow annotation replaced by `keyTop`, every `MVar _ CNumber` by `MInt`
and every `MVar _ CEcoValue` given the id `boxedMVarId`, rebuilt with the smart
constructors. Two types have `==` layout keys exactly when `eqKeyLayout` holds
between them. A type that is already its own key is not rebuilt.
-}
layoutKeyOf : MonoType -> Hashed MonoType
layoutKeyOf t =
    case normKey False t of
        KeyChanged k ->
            hashChild k

        _ ->
            hashChild t


{-| Returns the spec key of a type, as a `Hashed` value: the type with every
⊤ given the provenance code of `keyTop`, every `MVar _ CNumber` replaced by
`MInt` and every `MVar _ CEcoValue` given the id `boxedMVarId`, rebuilt with
the smart constructors; `LVar` and `LSet` annotations are kept.

A type with an `LPartial` arrow anywhere is its own key, unnormalized, because
`eqKeySpec` matches such a type only to a `==` type (`annoKeyEq` has no
`LPartial` case, so the walk fails and only the `==` test can succeed). Such a
key still contains its `LPartial`, so it is never `==` to a normalized key,
which contains none.

-}
specKeyOf : MonoType -> Hashed MonoType
specKeyOf t =
    case normKey True t of
        KeyChanged k ->
            hashChild k

        _ ->
            hashChild t


{-| Normalizes a type to its spec key (`annoSensitive` is `True`) or its
layout key (`False`), as `layoutKeyOf` and `specKeyOf` describe.
-}
normKey : Bool -> MonoType -> KeyNorm
normKey annoSensitive t =
    case t of
        MVar id constraint ->
            case constraint of
                CNumber ->
                    KeyChanged MInt

                CEcoValue ->
                    if id == TypeIds.boxedMVarId then
                        KeySame

                    else
                        KeyChanged (MVar TypeIds.boxedMVarId CEcoValue)

        MList x ->
            case normKey annoSensitive (Hash.value x) of
                KeyChanged inner ->
                    KeyChanged (mList inner)

                other ->
                    other

        MTuple shape ->
            let
                elems =
                    tupleToList shape

                results =
                    List.map (\x -> normKey annoSensitive (Hash.value x)) elems
            in
            fromNormRank (normRankList results 0)
                (\() ->
                    case List.map2 keyOr elems results of
                        [ a, b ] ->
                            mTuple (T2 a b)

                        [ a, b, c ] ->
                            mTuple (T3 a b c)

                        _ ->
                            -- Unreachable: a tuple has two or three elements.
                            t
                )

        MRecord fields ->
            let
                results =
                    Dict.map (\_ x -> normKey annoSensitive (Hash.value x)) fields

                rank =
                    Dict.foldl (\_ r acc -> max (normRank r) acc) 0 results
            in
            fromNormRank rank
                (\() ->
                    mRecord
                        (Dict.map
                            (\name x ->
                                case Dict.get name results of
                                    Just r ->
                                        keyOr x r

                                    Nothing ->
                                        Hash.value x
                            )
                            fields
                        )
                )

        MCustom home name args ->
            let
                results =
                    List.map (\x -> normKey annoSensitive (Hash.value x)) args
            in
            fromNormRank (normRankList results 0)
                (\() -> mCustom home name (List.map2 keyOr args results))

        MFunction anno args ret ->
            let
                ( annoRank, keyAnno ) =
                    normAnno annoSensitive anno

                argResults =
                    List.map (\x -> normKey annoSensitive (Hash.value x)) args

                retResult =
                    normKey annoSensitive (Hash.value ret)
            in
            fromNormRank (normRankList argResults (max annoRank (normRank retResult)))
                (\() -> mFunction keyAnno (List.map2 keyOr args argResults) (keyOr ret retResult))

        _ ->
            KeySame


{-| Normalizes an arrow annotation, returning its rank (as `normRank`) and the
annotation the key carries. The layout key replaces every annotation with
`keyTop`. The spec key gives every ⊤ the code of `keyTop`, keeps `LVar` and
`LSet`, and gives an `LPartial` rank 2.
-}
normAnno : Bool -> LambdaSetAnno -> ( Int, LambdaSetAnno )
normAnno annoSensitive anno =
    if not annoSensitive then
        if anno == keyTop then
            ( 0, anno )

        else
            ( 1, keyTop )

    else
        case anno of
            LTop _ ->
                if anno == keyTop then
                    ( 0, anno )

                else
                    ( 1, keyTop )

            LPartial _ ->
                ( 2, anno )

            _ ->
                ( 0, anno )


{-| Ranks a `KeyNorm`: 0 for `KeySame`, 1 for `KeyChanged`, 2 for
`KeyPartial`. A node's rank is the highest of its own and its children's.
-}
normRank : KeyNorm -> Int
normRank r =
    case r of
        KeySame ->
            0

        KeyChanged _ ->
            1

        KeyPartial ->
            2


{-| Returns the highest of `acc` and the ranks of `results`.
-}
normRankList : List KeyNorm -> Int -> Int
normRankList results acc =
    List.foldl (\r m -> max (normRank r) m) acc results


{-| Returns the `KeyNorm` of a node of rank `rank`, calling `rebuild` only for
rank 1.
-}
fromNormRank : Int -> (() -> MonoType) -> KeyNorm
fromNormRank rank rebuild =
    if rank == 0 then
        KeySame

    else if rank == 1 then
        KeyChanged (rebuild ())

    else
        KeyPartial


{-| Returns the key of child `x` given its `KeyNorm`: the changed type, or the
child itself.
-}
keyOr : Hashed MonoType -> KeyNorm -> MonoType
keyOr x r =
    case r of
        KeyChanged k ->
            k

        _ ->
            Hash.value x


{-| An empty layout-keyed map.
-}
layoutMapEmpty : LayoutMap v
layoutMapEmpty =
    LayoutMap tableEmpty


{-| Returns the value stored under the layout key of `key`, if any.
-}
layoutMapGet : MonoType -> LayoutMap v -> Maybe v
layoutMapGet key (LayoutMap m) =
    tableGet (layoutKeyOf key) m


{-| Returns whether a value is stored under the layout key of `key`.
-}
layoutMapMember : MonoType -> LayoutMap v -> Bool
layoutMapMember key (LayoutMap m) =
    tableMember (layoutKeyOf key) m


{-| Returns the map with `value` stored under the layout key of `key`, replacing
any value already there (the key first stored is kept).
-}
layoutMapInsert : MonoType -> v -> LayoutMap v -> LayoutMap v
layoutMapInsert key value (LayoutMap m) =
    LayoutMap (tableInsert (layoutKeyOf key) key value m)


{-| Folds `step` over the entries of a layout-keyed map, in insertion order.
-}
layoutMapFoldl : (MonoType -> v -> b -> b) -> b -> LayoutMap v -> b
layoutMapFoldl step init (LayoutMap m) =
    tableFoldl step init m


{-| Returns the map with each value replaced by `f` of its key and value.
-}
layoutMapMap : (MonoType -> a -> b) -> LayoutMap a -> LayoutMap b
layoutMapMap f (LayoutMap m) =
    LayoutMap (tableMap f m)


{-| Returns the values of a layout-keyed map, in insertion order.
-}
layoutMapValues : LayoutMap v -> List v
layoutMapValues (LayoutMap m) =
    tableValues m


{-| Returns the number of entries of a layout-keyed map.
-}
layoutMapSize : LayoutMap v -> Int
layoutMapSize (LayoutMap m) =
    tableSize m


{-| Returns whether a layout-keyed map has no entries.
-}
layoutMapIsEmpty : LayoutMap v -> Bool
layoutMapIsEmpty (LayoutMap m) =
    tableIsEmpty m


{-| A set of types under the layout key: two types for which `eqKeyLayout` holds
are one element. It is a name for a `LayoutMap` that stores nothing, not a new
type.
-}
type alias LayoutSet =
    LayoutMap ()


{-| An empty layout-keyed set.
-}
layoutSetEmpty : LayoutSet
layoutSetEmpty =
    layoutMapEmpty


{-| Returns the set with `t` in it.
-}
layoutSetInsert : MonoType -> LayoutSet -> LayoutSet
layoutSetInsert t s =
    if layoutMapMember t s then
        s

    else
        layoutMapInsert t () s


{-| Returns whether `t`, under the layout key, is in the set.
-}
layoutSetMember : MonoType -> LayoutSet -> Bool
layoutSetMember =
    layoutMapMember


{-| Returns the set of the types of a list.
-}
layoutSetFromList : List MonoType -> LayoutSet
layoutSetFromList ts =
    List.foldl layoutSetInsert layoutSetEmpty ts


{-| Returns the set of the types in either set. The types of the second set that
the first lacks are added to it.
-}
layoutSetUnion : LayoutSet -> LayoutSet -> LayoutSet
layoutSetUnion a b =
    layoutMapFoldl (\t () acc -> layoutSetInsert t acc) a b


{-| Returns the number of types in the set.
-}
layoutSetSize : LayoutSet -> Int
layoutSetSize =
    layoutMapSize


{-| A table keyed by `SpecKey`. Two keys are the same entry exactly when their
globals are `==` and `eqKeySpec` holds between their types, so demands that
differ only in their lambda sets can have different entries. It is built and read
with the `specKeyMap*` functions.

An entry keeps the `SpecKey` it was first stored under, and iteration follows
the order in which keys were first inserted.

-}
type SpecKeyMap v
    = SpecKeyMap (KeyedTable ( Global, List (Hashed MonoType), Hashed MonoType ) SpecKey v)


{-| Returns the projected key of a `SpecKey`: its global and the spec key of
its type, with the parts of an arrow between them.
-}
specKeyKey : SpecKey -> ( Global, List (Hashed MonoType), Hashed MonoType )
specKeyKey (SpecKey global monoType) =
    let
        key : Hashed MonoType
        key =
            specKeyOf monoType
    in
    ( global, arrowParts key, key )


{-| Returns the result and arguments of an arrow, and nothing for any other type.

A value's hash reads a bounded number of items, as the `Hash` module describes,
and an arrow's lambda set comes before its arguments. So two function types
whose outermost arrows have the same long set can have one hash, whatever their
arguments. In a key that also holds the result and arguments themselves, those
are hashed too.

-}
arrowParts : Hashed MonoType -> List (Hashed MonoType)
arrowParts t =
    case Hash.value t of
        MFunction _ args ret ->
            ret :: args

        _ ->
            []


{-| An empty map keyed by `SpecKey`.
-}
specKeyMapEmpty : SpecKeyMap v
specKeyMapEmpty =
    SpecKeyMap tableEmpty


{-| Returns the value stored under `key`, if any.
-}
specKeyMapGet : SpecKey -> SpecKeyMap v -> Maybe v
specKeyMapGet key (SpecKeyMap m) =
    tableGet (specKeyKey key) m


{-| Returns the map with `value` stored under `key`, replacing any value already
there (the key first stored is kept).
-}
specKeyMapInsert : SpecKey -> v -> SpecKeyMap v -> SpecKeyMap v
specKeyMapInsert key value (SpecKeyMap m) =
    SpecKeyMap (tableInsert (specKeyKey key) key value m)


{-| Returns whether a map keyed by `SpecKey` has no entries.
-}
specKeyMapIsEmpty : SpecKeyMap v -> Bool
specKeyMapIsEmpty (SpecKeyMap m) =
    tableIsEmpty m


{-| Returns the entries of a map keyed by `SpecKey`, in insertion order.
-}
specKeyMapToList : SpecKeyMap v -> List ( SpecKey, v )
specKeyMapToList (SpecKeyMap m) =
    tableToList m


{-| An empty spec-keyed map.
-}
specMapEmpty : SpecMap v
specMapEmpty =
    SpecMap tableEmpty


{-| Returns the value stored under the spec key of `key`, if any.
-}
specMapGet : MonoType -> SpecMap v -> Maybe v
specMapGet key (SpecMap m) =
    tableGet (specKeyOf key) m


{-| Returns the map with `value` stored under the spec key of `key`, replacing any
value already there (the key first stored is kept).
-}
specMapInsert : MonoType -> v -> SpecMap v -> SpecMap v
specMapInsert key value (SpecMap m) =
    SpecMap (tableInsert (specKeyOf key) key value m)


{-| Returns the number of entries in a spec-keyed map.
-}
specMapSize : SpecMap v -> Int
specMapSize (SpecMap m) =
    tableSize m


{-| Returns whether a spec-keyed map has no entries.
-}
specMapIsEmpty : SpecMap v -> Bool
specMapIsEmpty (SpecMap m) =
    tableIsEmpty m


{-| Folds `step` over the entries of a spec-keyed map, in insertion order, a key
removed and inserted again counting as new.
-}
specMapFoldl : (MonoType -> v -> b -> b) -> b -> SpecMap v -> b
specMapFoldl step init (SpecMap m) =
    tableFoldl step init m


{-| Returns the map without the entry stored under the spec key of `key`.
-}
specMapRemove : MonoType -> SpecMap v -> SpecMap v
specMapRemove key (SpecMap m) =
    SpecMap (tableRemove (specKeyOf key) m)


{-| Builds a spec-keyed map holding one entry.
-}
specMapSingleton : MonoType -> v -> SpecMap v
specMapSingleton key value =
    specMapInsert key value specMapEmpty


{-| Returns the entries of a spec-keyed map, in insertion order, a key
removed and inserted again counting as new.
-}
specMapToList : SpecMap v -> List ( MonoType, v )
specMapToList (SpecMap m) =
    tableToList m


{-| Returns the values of a spec-keyed map, in insertion order, a key
removed and inserted again counting as new.
-}
specMapValues : SpecMap v -> List v
specMapValues (SpecMap m) =
    tableValues m



-- ============================================================================
-- ====== LAMBDA SETS ======
-- ============================================================================


{-| The lambda set on one arrow of a function type: what is known about which
functions can be the value that flows through it.

A _member_ is a number standing for one function: a lambda, or something
`MemberOrigin` describes, such as a global or a constructor used as a value.
The four forms say how much is known about the members of an arrow.

`LTop` is ⊤: the set is not known, and any function may flow through the arrow.
Its `Int` is a _provenance code_ (`tkPoison` and the constants after it) saying
why, for reports. `annoCovers` and `eqModuloTopLabel` ignore the code, though
`==` does not.

`LVar` is a set variable: a set that has not been decided yet. Its number
identifies the variable within the enclosing `MonoType`, so two arrows of one
type with the same number share one set, and the spec key keeps the number, so
`(α → α)` and `(α → β)` are different keys. It is never the same key as ⊤.

`LSet` is a complete set: no function outside it can flow through the arrow.
It may still name a function that never reaches this particular arrow, since
sets are joined where several uses share one specialization. Its members are
kept in ascending order without duplicates.

`LPartial` is a lower bound: these members can flow through the arrow, and so
may others. `unionAnno` makes one where a complete set meets a set variable.
Neither `unionAnno` nor `enrichAnnotations` turns an `LPartial` back into an
`LSet`; `overlayAnnotations` replaces it with whatever the source holds.
`singletonHeadMember` does not treat one as a single known function. The string
form of the spec key and `specKeyType` treat `LPartial xs` as `LSet xs`;
`eqKeySpec` and the spec-keyed maps do not.

-}
type LambdaSetAnno
    = LTop Int
    | LVar Int
    | LSet (List Int)
    | LPartial (List Int)


{-| The ⊤ provenance code 0, labelled `poison`.

Each `tk*` constant is one provenance code, and `topKindLabel` gives the label
reports print for it. The codes 1 and 4 to 9 have labels and `top*` constants
but no `tk*` constant. Where two ⊤s are joined, `unionAnno` keeps the lower
code, and `topOfKind` reads any code at or below 0 as this one.

-}
tkPoison : Int
tkPoison =
    0


{-| The ⊤ provenance code 2, labelled `widen`. `widenSets` puts it on every arrow.
-}
tkWiden : Int
tkWiden =
    2


{-| The ⊤ provenance code 3, labelled `edge`.
-}
tkEdge : Int
tkEdge =
    3


{-| The ⊤ provenance code 10, labelled `legacy`. `normalizeTopLabels` gives every
⊤ and every set variable this code, `headAnno` returns a ⊤ with it for a type
that is not a function, and `topOfKind` reads any code above 20 as this one.
-}
tkLegacy : Int
tkLegacy =
    10


{-| The ⊤ provenance code 11, labelled `clsCase`.

Codes 11 to 20 mark a ⊤ placed by a type classifier, and tell apart the kind
of expression it was classifying: a case, an if, a local, a literal, a
parameter, a destructuring, a lambda, a call, a let, or anything else.

-}
tkClassCase : Int
tkClassCase =
    11


{-| The ⊤ provenance code 12, labelled `clsIf`.
-}
tkClassIf : Int
tkClassIf =
    12


{-| The ⊤ provenance code 13, labelled `clsLocal`.
-}
tkClassLocal : Int
tkClassLocal =
    13


{-| The ⊤ provenance code 14, labelled `clsLit`.
-}
tkClassLit : Int
tkClassLit =
    14


{-| The ⊤ provenance code 15, labelled `clsParam`.
-}
tkClassParam : Int
tkClassParam =
    15


{-| The ⊤ provenance code 16, labelled `clsDestr`.
-}
tkClassDestr : Int
tkClassDestr =
    16


{-| The ⊤ provenance code 17, labelled `clsLambda`.
-}
tkClassLambda : Int
tkClassLambda =
    17


{-| The ⊤ provenance code 18, labelled `clsCall`.
-}
tkClassCall : Int
tkClassCall =
    18


{-| The ⊤ provenance code 19, labelled `clsLet`.
-}
tkClassLet : Int
tkClassLet =
    19


{-| The ⊤ provenance code 20, labelled `clsMisc`.
-}
tkClassMisc : Int
tkClassMisc =
    20


{-| The ⊤ with provenance code `tkPoison`. Each `top*` constant is the ⊤ with one
provenance code, built once so that writing a ⊤ need not build a new one.
-}
topPoison : LambdaSetAnno
topPoison =
    LTop 0


{-| The ⊤ with provenance code 1, labelled `conflict`. `unionAnno` returns it for
two different set variables.
-}
topConflict : LambdaSetAnno
topConflict =
    LTop 1


{-| The ⊤ with provenance code `tkWiden`.
-}
topWiden : LambdaSetAnno
topWiden =
    LTop 2


{-| The ⊤ with provenance code `tkEdge`.
-}
topEdge : LambdaSetAnno
topEdge =
    LTop 3


{-| The ⊤ with provenance code 4, labelled `abi`.
-}
topAbi : LambdaSetAnno
topAbi =
    LTop 4


{-| The ⊤ with provenance code 5, labelled `declZonk`.
-}
topDeclZonk : LambdaSetAnno
topDeclZonk =
    LTop 5


{-| The ⊤ with provenance code 6, labelled `declStoreC`.
-}
topDeclStoreC : LambdaSetAnno
topDeclStoreC =
    LTop 6


{-| The ⊤ with provenance code 7, labelled `declStoreS`.
-}
topDeclStoreS : LambdaSetAnno
topDeclStoreS =
    LTop 7


{-| The ⊤ with provenance code 8, labelled `declOther`.
-}
topDeclOther : LambdaSetAnno
topDeclOther =
    LTop 8


{-| The ⊤ with provenance code 9, labelled `synth`.
-}
topSynth : LambdaSetAnno
topSynth =
    LTop 9


{-| The ⊤ with provenance code `tkLegacy`.
-}
topLegacy : LambdaSetAnno
topLegacy =
    LTop 10


{-| The ⊤ with provenance code `tkClassCase`.
-}
topClassCase : LambdaSetAnno
topClassCase =
    LTop 11


{-| The ⊤ with provenance code `tkClassIf`.
-}
topClassIf : LambdaSetAnno
topClassIf =
    LTop 12


{-| The ⊤ with provenance code `tkClassLocal`.
-}
topClassLocal : LambdaSetAnno
topClassLocal =
    LTop 13


{-| The ⊤ with provenance code `tkClassLit`.
-}
topClassLit : LambdaSetAnno
topClassLit =
    LTop 14


{-| The ⊤ with provenance code `tkClassParam`.
-}
topClassParam : LambdaSetAnno
topClassParam =
    LTop 15


{-| The ⊤ with provenance code `tkClassDestr`.
-}
topClassDestr : LambdaSetAnno
topClassDestr =
    LTop 16


{-| The ⊤ with provenance code `tkClassLambda`.
-}
topClassLambda : LambdaSetAnno
topClassLambda =
    LTop 17


{-| The ⊤ with provenance code `tkClassCall`.
-}
topClassCall : LambdaSetAnno
topClassCall =
    LTop 18


{-| The ⊤ with provenance code `tkClassLet`.
-}
topClassLet : LambdaSetAnno
topClassLet =
    LTop 19


{-| The ⊤ with provenance code `tkClassMisc`.
-}
topClassMisc : LambdaSetAnno
topClassMisc =
    LTop 20


{-| Returns whether an annotation is ⊤, whatever its provenance code.
-}
isTopAnno : LambdaSetAnno -> Bool
isTopAnno anno =
    case anno of
        LTop _ ->
            True

        _ ->
            False


{-| Returns the shared ⊤ with provenance code `k`. A code at or below 0 gives
`topPoison`, and a code above 20 gives `topLegacy`.
-}
topOfKind : Int -> LambdaSetAnno
topOfKind k =
    if k <= 0 then
        topPoison

    else if k == 1 then
        topConflict

    else if k == 2 then
        topWiden

    else if k == 3 then
        topEdge

    else if k == 4 then
        topAbi

    else if k == 5 then
        topDeclZonk

    else if k == 6 then
        topDeclStoreC

    else if k == 7 then
        topDeclStoreS

    else if k == 8 then
        topDeclOther

    else if k == 9 then
        topSynth

    else if k == 11 then
        topClassCase

    else if k == 12 then
        topClassIf

    else if k == 13 then
        topClassLocal

    else if k == 14 then
        topClassLit

    else if k == 15 then
        topClassParam

    else if k == 16 then
        topClassDestr

    else if k == 17 then
        topClassLambda

    else if k == 18 then
        topClassCall

    else if k == 19 then
        topClassLet

    else if k == 20 then
        topClassMisc

    else
        topLegacy


{-| Returns the label reports print for provenance code `k`. A code at or below 0
is `"poison"`, and a code above 20 is `"legacy"`.
-}
topKindLabel : Int -> String
topKindLabel k =
    if k <= 0 then
        "poison"

    else if k == 1 then
        "conflict"

    else if k == 2 then
        "widen"

    else if k == 3 then
        "edge"

    else if k == 4 then
        "abi"

    else if k == 5 then
        "declZonk"

    else if k == 6 then
        "declStoreC"

    else if k == 7 then
        "declStoreS"

    else if k == 8 then
        "declOther"

    else if k == 9 then
        "synth"

    else if k == 11 then
        "clsCase"

    else if k == 12 then
        "clsIf"

    else if k == 13 then
        "clsLocal"

    else if k == 14 then
        "clsLit"

    else if k == 15 then
        "clsParam"

    else if k == 16 then
        "clsDestr"

    else if k == 17 then
        "clsLambda"

    else if k == 18 then
        "clsCall"

    else if k == 19 then
        "clsLet"

    else if k == 20 then
        "clsMisc"

    else
        "legacy"


{-| Returns whether `monoType` has at most `limit` nodes, counting each type
constructor once for every place it occurs, so a subtree that appears twice is
counted twice. Once the count passes `limit`, no further child is walked.

A `limit` of 0 or less gives `False` for every type, even `MInt`. It is not a
way of switching the check off.

-}
typeNodesWithin : Int -> MonoType -> Bool
typeNodesWithin limit monoType =
    typeNodesGo monoType limit >= 0


{-| Returns what is left of `budget` after counting the nodes of `monoType`, or a
negative number once the budget runs out.
-}
typeNodesGo : MonoType -> Int -> Int
typeNodesGo monoType budget =
    if budget <= 0 then
        -1

    else
        case monoType of
            MFunction _ args result ->
                typeNodesGoList args (typeNodesGo (Hash.value result) (budget - 1))

            MList inner ->
                typeNodesGo (Hash.value inner) (budget - 1)

            MTuple elems ->
                typeNodesGoList (tupleToList elems) (budget - 1)

            MRecord fields ->
                Dict.foldl (\_ t b -> typeNodesGoStep (Hash.value t) b) (budget - 1) fields

            MCustom _ _ args ->
                typeNodesGoList args (budget - 1)

            _ ->
                budget - 1


{-| Returns `typeNodesGo t b`, or `b` unchanged when the budget is already
negative, so that the rest of a list or record is not walked.
-}
typeNodesGoStep : MonoType -> Int -> Int
typeNodesGoStep t b =
    if b < 0 then
        b

    else
        typeNodesGo t b


{-| Returns what is left of budget `b` after counting the nodes of every type in
`ts`.
-}
typeNodesGoList : List (Hashed MonoType) -> Int -> Int
typeNodesGoList ts b =
    List.foldl (\t acc -> typeNodesGoStep (Hash.value t) acc) b ts


{-| Returns the annotation of every arrow in the type, in a fixed order: for a
function type its own annotation, then those in its argument types from left to
right, then those in its result type; through list elements, tuple elements in
order, record fields in ascending name order and custom-type arguments in order.
Other types have no arrows. A type with no arrow gives the empty list.
-}
arrowAnnosInOrder : MonoType -> List LambdaSetAnno
arrowAnnosInOrder monoType =
    List.reverse (arrowAnnosGo monoType [])


{-| Returns `acc` with the annotations of the type's arrows put in front of it,
the last one first, for `arrowAnnosInOrder`.
-}
arrowAnnosGo : MonoType -> List LambdaSetAnno -> List LambdaSetAnno
arrowAnnosGo monoType acc =
    case monoType of
        MFunction anno args result ->
            arrowAnnosGo (Hash.value result) (List.foldl (\t a -> arrowAnnosGo (Hash.value t) a) (anno :: acc) args)

        MList inner ->
            arrowAnnosGo (Hash.value inner) acc

        MTuple elems ->
            List.foldl (\t a -> arrowAnnosGo (Hash.value t) a) acc (tupleToList elems)

        MRecord fields ->
            Dict.foldl (\_ t a -> arrowAnnosGo (Hash.value t) a) acc fields

        MCustom _ _ args ->
            List.foldl (\t a -> arrowAnnosGo (Hash.value t) a) acc args

        _ ->
            acc


{-| Returns the members named by every `LSet` and `LPartial` annotation in the
type, in no particular order and possibly with duplicates.
-}
collectAnnoMembers : MonoType -> List Int
collectAnnoMembers monoType =
    collectAnnoGo monoType []


{-| Returns `acc` with the members named in the type's `LSet` and `LPartial`
annotations added to it.
-}
collectAnnoGo : MonoType -> List Int -> List Int
collectAnnoGo monoType acc =
    case monoType of
        MFunction anno args result ->
            let
                acc1 =
                    case anno of
                        LSet ms ->
                            ms ++ acc

                        LTop _ ->
                            acc

                        LVar _ ->
                            acc

                        LPartial ms ->
                            ms ++ acc
            in
            List.foldl (\t a -> collectAnnoGo (Hash.value t) a) (collectAnnoGo (Hash.value result) acc1) args

        MList inner ->
            collectAnnoGo (Hash.value inner) acc

        MTuple elems ->
            List.foldl (\t a -> collectAnnoGo (Hash.value t) a) acc (tupleToList elems)

        MRecord fields ->
            Dict.foldl (\_ t a -> collectAnnoGo (Hash.value t) a) acc fields

        MCustom _ _ args ->
            List.foldl (\t a -> collectAnnoGo (Hash.value t) a) acc args

        _ ->
            acc


{-| Counts of a program's arrow annotations, by what they say about the lambda
set: `k1` one-member `LSet`s, `kN` the other `LSet`s, `var` set variables, `top`
⊤s and `part` `LPartial`s. It counts positions in types, one per arrow, not
how often an annotation is read.

`annoCoverage` never changes `row`.

-}
type alias AnnoCoverage =
    { k1 : Int, kN : Int, var : Int, top : Int, part : Int, row : Int }


{-| An `AnnoCoverage` with every count at zero.
-}
emptyAnnoCoverage : AnnoCoverage
emptyAnnoCoverage =
    { k1 = 0, kN = 0, var = 0, top = 0, part = 0, row = 0 }


{-| Returns `structural` with each arrow's annotation merged with the annotation
at the same position in `annoSource`, so that a complete set known on either
side keeps its members. The structure comes from `structural`, and where the two
types differ in shape (a different constructor, number of arguments, field names
or custom type), that part of `structural` is kept as it is.

With `s` the annotation in `structural` and `a` the one in `annoSource`:

    LSet xs,     LSet ys     -> LSet (xs ∪ ys)
    any LPartial with an LSet or LPartial
                             -> LPartial of the union
    LPartial xs, LVar or ⊤   -> LPartial xs
    LVar,        LPartial ys -> LPartial ys
    ⊤,           LPartial ys -> s, the ⊤
    LSet xs,     LVar or ⊤   -> LSet xs
    LVar or ⊤,   LSet ys     -> LSet ys
    otherwise                -> s

Unlike `unionAnno`, a ⊤ does not absorb an `LSet` here, and an `LSet` does not
become an `LPartial` by meeting a set variable.

-}
enrichAnnotations : MonoType -> MonoType -> MonoType
enrichAnnotations structural annoSource =
    case ( structural, annoSource ) of
        ( MFunction annoA argsA retA, MFunction annoB argsB retB ) ->
            if List.length argsA == List.length argsB then
                mFunction (enrichAnno annoA annoB)
                    (List.map2 (\a b -> enrichAnnotations (Hash.value a) (Hash.value b)) argsA argsB)
                    (enrichAnnotations (Hash.value retA) (Hash.value retB))

            else
                structural

        ( MList xa, MList xb ) ->
            mList (enrichAnnotations (Hash.value xa) (Hash.value xb))

        ( MTuple xsa, MTuple xsb ) ->
            case tupleMap2 (\a b -> enrichAnnotations (Hash.value a) (Hash.value b)) xsa xsb of
                Just xs ->
                    mTuple xs

                Nothing ->
                    structural

        ( MRecord fieldsA, MRecord fieldsB ) ->
            if sameFieldKeys fieldsA fieldsB then
                mRecord (Dict.map (\k ta -> enrichAnnotations (Hash.value ta) (Hash.value (Maybe.withDefault ta (Dict.get k fieldsB)))) fieldsA)

            else
                structural

        ( MCustom homeA nameA argsA, MCustom homeB nameB argsB ) ->
            if homeA == homeB && nameA == nameB && List.length argsA == List.length argsB then
                mCustom homeA nameA (List.map2 (\a b -> enrichAnnotations (Hash.value a) (Hash.value b)) argsA argsB)

            else
                structural

        _ ->
            structural


{-| Returns the annotation `enrichAnnotations` puts on an arrow whose annotation is
`a` in the structural type and `b` in the source, by the table on
`enrichAnnotations`.
-}
enrichAnno : LambdaSetAnno -> LambdaSetAnno -> LambdaSetAnno
enrichAnno a b =
    case ( a, b ) of
        ( LSet xs, LSet ys ) ->
            LSet (unionSortedInts xs ys)

        -- Any LPartial keeps the result partial: a complete side does not
        -- make it complete. A ⊤ base is kept, not turned into a partial.
        ( LPartial xs, LPartial ys ) ->
            LPartial (unionSortedInts xs ys)

        ( LPartial xs, LSet ys ) ->
            LPartial (unionSortedInts xs ys)

        ( LSet xs, LPartial ys ) ->
            LPartial (unionSortedInts xs ys)

        ( LPartial _, _ ) ->
            a

        ( LVar _, LPartial _ ) ->
            b

        ( LTop _, LPartial _ ) ->
            a

        ( LSet _, _ ) ->
            a

        ( _, LSet _ ) ->
            b

        _ ->
            a


{-| Returns whether any arrow in the type carries ⊤.
-}
hasTopAnno : MonoType -> Bool
hasTopAnno monoType =
    case monoType of
        MFunction anno args result ->
            isTopAnno anno || hasTopAnno (Hash.value result) || List.any (\t -> hasTopAnno (Hash.value t)) args

        MList inner ->
            hasTopAnno (Hash.value inner)

        MTuple elems ->
            List.any (\t -> hasTopAnno (Hash.value t)) (tupleToList elems)

        MRecord fields ->
            Dict.foldl (\_ t a -> a || hasTopAnno (Hash.value t)) False fields

        MCustom _ _ args ->
            List.any (\t -> hasTopAnno (Hash.value t)) args

        _ ->
            False


{-| Returns `joined` with each ⊤ annotation replaced by the `LSet` at the same
position in `stored`, together with the number of annotations replaced. Every
other annotation and all structure come from `joined`.

The two types are walked together. Where they differ in constructor, the part
of `joined` is kept, but custom types are not compared by name, so two
different custom types have their arguments paired. Record fields missing from
`stored` are kept, and so is a tuple when `stored` has one of another size.
Function arguments and custom-type arguments are paired by position without
comparing lengths, so where `stored` has fewer, the extra ones of `joined` are
dropped from the result. Nothing here checks that a set in `stored` is right for
`joined`; that is for the caller to know.

-}
recoverStoredSets : MonoType -> MonoType -> ( MonoType, Int )
recoverStoredSets joined stored =
    case ( joined, stored ) of
        ( MFunction annoJ argsJ resJ, MFunction annoS argsS resS ) ->
            let
                ( anno1, n0 ) =
                    case ( annoJ, annoS ) of
                        ( LTop _, LSet ms ) ->
                            ( LSet ms, 1 )

                        _ ->
                            ( annoJ, 0 )

                ( args1, nA ) =
                    List.foldr
                        (\( aj, asx ) ( accL, accN ) ->
                            let
                                ( a1, n1 ) =
                                    recoverStoredSets (Hash.value aj) (Hash.value asx)
                            in
                            ( a1 :: accL, accN + n1 )
                        )
                        ( [], 0 )
                        (List.map2 Tuple.pair argsJ argsS)

                ( res1, nR ) =
                    recoverStoredSets (Hash.value resJ) (Hash.value resS)
            in
            ( mFunction anno1 args1 res1, n0 + nA + nR )

        ( MList xj, MList xs ) ->
            let
                ( x1, n ) =
                    recoverStoredSets (Hash.value xj) (Hash.value xs)
            in
            ( mList x1, n )

        ( MTuple xsJ, MTuple xsS ) ->
            case tupleMap2 (\a b -> recoverStoredSets (Hash.value a) (Hash.value b)) xsJ xsS of
                Just results ->
                    ( mTuple (tupleMap Tuple.first results)
                    , List.sum (List.map Tuple.second (tupleToList results))
                    )

                Nothing ->
                    ( joined, 0 )

        ( MRecord fj, MRecord fs ) ->
            let
                ( f1, n ) =
                    Dict.foldl
                        (\k vj ( accD, accN ) ->
                            case Dict.get k fs of
                                Just vs ->
                                    let
                                        ( v1, n1 ) =
                                            recoverStoredSets (Hash.value vj) (Hash.value vs)
                                    in
                                    ( Dict.insert k v1 accD, accN + n1 )

                                Nothing ->
                                    ( Dict.insert k (Hash.value vj) accD, accN )
                        )
                        ( Dict.empty, 0 )
                        fj
            in
            ( mRecord f1, n )

        ( MCustom home name xsJ, MCustom _ _ xsS ) ->
            let
                ( xs1, n ) =
                    List.foldr
                        (\( a, b ) ( accL, accN ) ->
                            let
                                ( x1, n1 ) =
                                    recoverStoredSets (Hash.value a) (Hash.value b)
                            in
                            ( x1 :: accL, accN + n1 )
                        )
                        ( [], 0 )
                        (List.map2 Tuple.pair xsJ xsS)
            in
            ( mCustom home name xs1, n )

        _ ->
            ( joined, 0 )


{-| Returns one report key for each arrow position where one of two types has an
`LSet` and the other has an `LVar` or a ⊤, walking the two types together.

A key is `"jc|" ++ side ++ kind ++ "|" ++ position`. `kind` is `Var` or `Top`,
and `side` is `a` when `ta` holds it and `s` when `tb` does. `position` says
where the arrow is: `head` for the outermost arrow of the type, `spine` for an
arrow returned by one of the first `arity - 1` stages, `tail` for one further
along that chain of returned functions, and `nested` for one inside an argument
type or inside a list, tuple, record or custom type.

Where the constructors differ, that part is skipped; argument lists, tuples and
type arguments are paired up to the shorter, custom types are not compared by
name, and record fields missing from `tb` are skipped.

-}
joinCollisionCells : Int -> MonoType -> MonoType -> List String
joinCollisionCells arity ta tb =
    let
        posName depth nested =
            if nested then
                "nested"

            else if depth == 0 then
                "head"

            else if depth < arity then
                "spine"

            else
                "tail"

        cellOf pos annoA annoB =
            case ( annoA, annoB ) of
                ( LSet _, LVar _ ) ->
                    [ "jc|sVar|" ++ pos ]

                ( LVar _, LSet _ ) ->
                    [ "jc|aVar|" ++ pos ]

                ( LSet _, LTop _ ) ->
                    [ "jc|sTop|" ++ pos ]

                ( LTop _, LSet _ ) ->
                    [ "jc|aTop|" ++ pos ]

                _ ->
                    []

        go depth nested a b acc =
            case ( a, b ) of
                ( MFunction annoA argsA resA, MFunction annoB argsB resB ) ->
                    let
                        acc1 =
                            cellOf (posName depth nested) annoA annoB ++ acc

                        accArgs =
                            List.foldl (\( x, y ) accX -> go 0 True (Hash.value x) (Hash.value y) accX)
                                acc1
                                (List.map2 Tuple.pair argsA argsB)
                    in
                    go (depth + 1) nested (Hash.value resA) (Hash.value resB) accArgs

                ( MList xa, MList xb ) ->
                    go 0 True (Hash.value xa) (Hash.value xb) acc

                ( MTuple xsA, MTuple xsB ) ->
                    List.foldl (\( x, y ) accX -> go 0 True (Hash.value x) (Hash.value y) accX) acc (List.map2 Tuple.pair (tupleToList xsA) (tupleToList xsB))

                ( MRecord fa, MRecord fb ) ->
                    Dict.foldl
                        (\k va accX ->
                            case Dict.get k fb of
                                Just vb ->
                                    go 0 True (Hash.value va) (Hash.value vb) accX

                                Nothing ->
                                    accX
                        )
                        acc
                        fa

                ( MCustom _ _ xsA, MCustom _ _ xsB ) ->
                    List.foldl (\( x, y ) accX -> go 0 True (Hash.value x) (Hash.value y) accX) acc (List.map2 Tuple.pair xsA xsB)

                _ ->
                    acc
    in
    go 0 False ta tb []


{-| Returns `acc` with each arrow annotation in the type counted into it, by its
form as `AnnoCoverage` describes.
-}
annoCoverage : MonoType -> AnnoCoverage -> AnnoCoverage
annoCoverage monoType acc =
    case monoType of
        MFunction anno args result ->
            let
                acc1 =
                    case anno of
                        LSet ms ->
                            case ms of
                                [ _ ] ->
                                    { acc | k1 = acc.k1 + 1 }

                                _ ->
                                    -- An empty LSet is not expected, so this
                                    -- is the case of two or more members.
                                    { acc | kN = acc.kN + 1 }

                        LVar _ ->
                            { acc | var = acc.var + 1 }

                        LTop _ ->
                            { acc | top = acc.top + 1 }

                        LPartial _ ->
                            { acc | part = acc.part + 1 }
            in
            List.foldl (\t a -> annoCoverage (Hash.value t) a) (annoCoverage (Hash.value result) acc1) args

        MList inner ->
            annoCoverage (Hash.value inner) acc

        MTuple elems ->
            List.foldl (\t a -> annoCoverage (Hash.value t) a) acc (tupleToList elems)

        MRecord fields ->
            Dict.foldl (\_ t a -> annoCoverage (Hash.value t) a) acc fields

        MCustom _ _ args ->
            List.foldl (\t a -> annoCoverage (Hash.value t) a) acc args

        _ ->
            acc


{-| Returns whether two types are `==` once every `LVar` and every ⊤ is taken to
be the same annotation, whatever its number or provenance code.

On annotations this is looser than the spec key, which tells `LVar` apart from ⊤
and one `LVar` from another. `LSet` and `LPartial` annotations, and every leaf,
still compare with `==`, so `MVar` ids count.

-}
eqModuloTopLabel : MonoType -> MonoType -> Bool
eqModuloTopLabel a b =
    (a == b)
        || ((hasUnknownAnno a || hasUnknownAnno b)
                && (normalizeTopLabels a == normalizeTopLabels b)
           )


{-| Returns whether any arrow carries an `LVar`, or a ⊤ whose code is not
`tkLegacy`: that is, whether `normalizeTopLabels` would change any annotation
of the type.
-}
hasUnknownAnno : MonoType -> Bool
hasUnknownAnno monoType =
    case monoType of
        MFunction anno args result ->
            isVarAnno anno
                || List.any (\t -> hasUnknownAnno (Hash.value t)) args
                || hasUnknownAnno (Hash.value result)

        MList inner ->
            hasUnknownAnno (Hash.value inner)

        MTuple elems ->
            List.any (\t -> hasUnknownAnno (Hash.value t)) (tupleToList elems)

        MRecord fields ->
            Dict.foldl (\_ t acc -> acc || hasUnknownAnno (Hash.value t)) False fields

        MCustom _ _ args ->
            List.any (\t -> hasUnknownAnno (Hash.value t)) args

        _ ->
            False


{-| Returns whether `normalizeTopLabels` rewrites this annotation: `True` for an
`LVar`, and for a ⊤ whose code is not `tkLegacy`.
-}
isVarAnno : LambdaSetAnno -> Bool
isVarAnno anno =
    case anno of
        LVar _ ->
            True

        LTop k ->
            k /= tkLegacy

        _ ->
            False


{-| Returns the type with every `LVar` and every ⊤ replaced by `topLegacy`, keeping
`LSet` and `LPartial` annotations as they are.
-}
normalizeTopLabels : MonoType -> MonoType
normalizeTopLabels monoType =
    case monoType of
        MFunction anno args result ->
            mFunction
                (case anno of
                    LVar _ ->
                        topLegacy

                    LTop _ ->
                        topLegacy

                    other ->
                        other
                )
                (List.map (\t -> normalizeTopLabels (Hash.value t)) args)
                (normalizeTopLabels (Hash.value result))

        MList inner ->
            mList (normalizeTopLabels (Hash.value inner))

        MTuple elems ->
            mTuple (tupleMap (\t -> normalizeTopLabels (Hash.value t)) elems)

        MRecord fields ->
            mRecord (Dict.map (\_ t -> normalizeTopLabels (Hash.value t)) fields)

        MCustom home name args ->
            mCustom home name (List.map (\t -> normalizeTopLabels (Hash.value t)) args)

        _ ->
            monoType


{-| Returns the type with every arrow's annotation replaced by `topWiden`. Since
the spec key treats every ⊤ alike, two types with the same layout key have the
same spec key once widened.

`Compiler.IR.Mono.Intern.widenSets` computes the same type while interning it,
and the two must change together: otherwise a type widened by one could miss the
entry of the same type widened by the other, with no error from the compiler.

-}
widenSets : MonoType -> MonoType
widenSets monoType =
    case monoType of
        MFunction _ args result ->
            mFunction topWiden (List.map (\t -> widenSets (Hash.value t)) args) (widenSets (Hash.value result))

        MList inner ->
            mList (widenSets (Hash.value inner))

        MTuple elems ->
            mTuple (tupleMap (\t -> widenSets (Hash.value t)) elems)

        MRecord fields ->
            mRecord (Dict.map (\_ t -> widenSets (Hash.value t)) fields)

        MCustom home name args ->
            mCustom home name (List.map (\t -> widenSets (Hash.value t)) args)

        _ ->
            monoType


{-| Returns whether two types are the same apart from the annotations on their
arrows.

Two `MVar _ CEcoValue` are the same whatever their ids, as in `eqKeyLayout`: the
value is boxed in both, and an id is only a number that one run gave. A type
read from a file has other ids than the type that was written.

It is finer than `eqKeyLayout`: every other leaf is compared with `==`, so
`MVar _ CNumber` differs from `MInt`.

It answers whether code made for one type can be given a value of the other. No
caller may need more of it, such as that two variables are the same variable:

  - `Compiler.MonoOpt.Instances` puts the closures of one lambda-set member in
    groups by signature. Closures in one group must still have the same captures
    and the same code (`Fingerprint`) before a call may name one of them.
  - `Compiler.MonoOpt.AbiCloning` looks for the group that a call fits. At most
    one group has the whole signature. More can fit a partial application, and
    then the call gets none.
  - `Compiler.MonoOpt.AbiCloning` (`matchSpec`, `papResolve`) and
    `Compiler.MonoOpt.Borrow.LssFacts` (`matchGlobal`) look for the specialization
    of one global that a call fits, and take it only when it is the only one. Two
    specializations of a global never differ in the ids alone, because the spec
    key ignores them.
  - `Compiler.Monomorphize.Solver.Translate` (`refineAccessType`) compares a type
    that has no `MVar`, so ids do not come into it.

A variable does not fit a known type. So what fits a call has the representation of
the call's own type everywhere. That it is also the function that arrives there
follows from what the callers know of the member, and from every type of
one value having the same layout (MONO_029): where the call's type has a variable, so
has the type of the function that is called.

-}
eqLayout : MonoType -> MonoType -> Bool
eqLayout a b =
    case ( a, b ) of
        ( MVar _ CEcoValue, MVar _ CEcoValue ) ->
            True

        ( MFunction _ argsA retA, MFunction _ argsB retB ) ->
            eqLayoutList argsA argsB && eqLayout (Hash.value retA) (Hash.value retB)

        ( MList xa, MList xb ) ->
            eqLayout (Hash.value xa) (Hash.value xb)

        ( MTuple xsa, MTuple xsb ) ->
            eqLayoutList (tupleToList xsa) (tupleToList xsb)

        ( MRecord fieldsA, MRecord fieldsB ) ->
            eqFieldsBy eqLayout fieldsA fieldsB

        ( MCustom homeA nameA argsA, MCustom homeB nameB argsB ) ->
            nameA == nameB && homeA == homeB && eqLayoutList argsA argsB

        _ ->
            a == b


{-| Returns whether two lists of types have the same length and are `eqLayout` at
each position.
-}
eqLayoutList : List (Hashed MonoType) -> List (Hashed MonoType) -> Bool
eqLayoutList xs ys =
    case ( xs, ys ) of
        ( [], [] ) ->
            True

        ( x :: restX, y :: restY ) ->
            eqLayout (Hash.value x) (Hash.value y) && eqLayoutList restX restY

        _ ->
            False


{-| Returns a short string describing the outer `depth` levels of a type, for
sorting types into buckets. It ignores annotations, writes each level below the
cut as `~`, and writes a record by its field names only.

Types that are `eqLayout` get the same string, and different types may share
one, so a bucket match still has to be confirmed with `eqLayout`. The string
has the same size whatever the size of the type below the cut.

-}
shallowLayoutKey : Int -> MonoType -> String
shallowLayoutKey depth monoType =
    if depth <= 0 then
        "~"

    else
        case monoType of
            MInt ->
                "I"

            MFloat ->
                "F"

            MBool ->
                "B"

            MChar ->
                "C"

            MString ->
                "S"

            MUnit ->
                "U"

            MVar _ CEcoValue ->
                "V"

            MVar _ CNumber ->
                "I"

            MList inner ->
                "L(" ++ shallowLayoutKey (depth - 1) (Hash.value inner) ++ ")"

            MTuple elems ->
                "T" ++ String.fromInt (tupleArity elems) ++ "(" ++ String.join "," (List.map (\t -> shallowLayoutKey (depth - 1) (Hash.value t)) (tupleToList elems)) ++ ")"

            MRecord fields ->
                "R" ++ String.fromInt (Dict.size fields) ++ "(" ++ String.join "," (Dict.keys fields) ++ ")"

            MCustom _ name args ->
                "X" ++ name ++ String.fromInt (List.length args) ++ "(" ++ String.join "," (List.map (\t -> shallowLayoutKey (depth - 1) (Hash.value t)) args) ++ ")"

            MFunction _ args ret ->
                "A" ++ String.fromInt (List.length args) ++ "(" ++ String.join "," (List.map (\t -> shallowLayoutKey (depth - 1) (Hash.value t)) args) ++ "->" ++ shallowLayoutKey (depth - 1) (Hash.value ret) ++ ")"


{-| Returns the annotation on the type's outermost arrow, or `topLegacy` for a type
that is not a function.
-}
headAnno : MonoType -> LambdaSetAnno
headAnno monoType =
    case monoType of
        MFunction anno _ _ ->
            anno

        _ ->
            topLegacy


{-| Returns the join of `a` and `b`, which is `a` with each arrow's annotation
joined by `unionAnno` with the one at the same position in `b`, paired with
whether the result differs from `a`. When the flag is `False` the type returned
is `==` to `a`.

Only annotations are joined; the structure and the leaves are `a`'s. Where the
two types differ in shape (a different constructor, number of arguments, field
names or custom type), there is no arrow of `b` to join with, so every arrow in
that part of `a` becomes ⊤, as `widenSets` makes it.

The flag has to be exact. One that is falsely `False` keeps an annotation
narrower than the join, so code can rely on a set that is missing members; one
that is falsely `True` reports a change that did not happen, so a loop that
repeats until nothing changes may never stop.

One case differs from `unionAnno`. Where a ⊤ in `a` meets a ⊤ with a lower
provenance code in `b`, `a`'s ⊤ is kept and no change is reported, where
`unionAnno` takes the lower code.

-}
joinAnnotationsChanged : MonoType -> MonoType -> ( Bool, MonoType )
joinAnnotationsChanged a b =
    if a == b then
        -- A type joined with itself is itself, so equal inputs need no walk.
        ( False, a )

    else
        case ( a, b ) of
            ( MFunction annoA argsA retA, MFunction annoB argsB retB ) ->
                if List.length argsA == List.length argsB then
                    let
                        ( argsChanged, args ) =
                            joinListChanged argsA argsB

                        ( retChanged, ret ) =
                            joinAnnotationsChanged (Hash.value retA) (Hash.value retB)
                    in
                    if annoCovers annoA annoB then
                        if argsChanged || retChanged then
                            ( True, mFunction annoA (List.map Hash.value args) ret )

                        else
                            ( False, a )

                    else
                        ( True, mFunction (unionAnno annoA annoB) (List.map Hash.value args) ret )

                else
                    joinWidened a

            ( MList xa, MList xb ) ->
                case joinAnnotationsChanged (Hash.value xa) (Hash.value xb) of
                    ( True, x ) ->
                        ( True, mList x )

                    ( False, _ ) ->
                        ( False, a )

            ( MTuple xsa, MTuple xsb ) ->
                case tupleMap2 (\x y -> joinAnnotationsChanged (Hash.value x) (Hash.value y)) xsa xsb of
                    Just results ->
                        if List.any Tuple.first (tupleToList results) then
                            ( True, mTuple (tupleMap Tuple.second results) )

                        else
                            ( False, a )

                    Nothing ->
                        joinWidened a

            ( MRecord fieldsA, MRecord fieldsB ) ->
                if sameFieldKeys fieldsA fieldsB then
                    case joinFieldsChanged fieldsA fieldsB of
                        ( True, fields ) ->
                            ( True, mRecord (Dict.map (\_ t -> Hash.value t) fields) )

                        ( False, _ ) ->
                            ( False, a )

                else
                    joinWidened a

            ( MCustom homeA nameA argsA, MCustom homeB nameB argsB ) ->
                if homeA == homeB && nameA == nameB && List.length argsA == List.length argsB then
                    case joinListChanged argsA argsB of
                        ( True, args ) ->
                            ( True, mCustom homeA nameA (List.map Hash.value args) )

                        ( False, _ ) ->
                            ( False, a )

                else
                    joinWidened a

            _ ->
                if a == b then
                    ( False, a )

                else
                    joinWidened a


{-| Returns `a` with each `MVar _ CNumber` replaced by `MInt` where `b` has
`MInt` at the same position, paired with whether anything changed.

The spec key treats `MVar _ CNumber` as `MInt`, so one spec can serve a demand
with an open number and a demand with `Int` at the same position. This join
prefers `Int`, whichever of the two has it. Everything else, annotations
included, is `a`'s. The two types are meant to have the same key; where their
shapes differ, that part of `a` is kept.

-}
joinNumbersChanged : MonoType -> MonoType -> ( Bool, MonoType )
joinNumbersChanged a b =
    case ( a, b ) of
        ( MVar _ CNumber, MInt ) ->
            ( True, MInt )

        ( MFunction annoA argsA retA, MFunction _ argsB retB ) ->
            if List.length argsA == List.length argsB then
                case ( joinNumbersList argsA argsB, joinNumbersChanged (Hash.value retA) (Hash.value retB) ) of
                    ( ( False, _ ), ( False, _ ) ) ->
                        ( False, a )

                    ( ( _, args ), ( _, ret ) ) ->
                        ( True, mFunction annoA (List.map Hash.value args) ret )

            else
                ( False, a )

        ( MList xa, MList xb ) ->
            case joinNumbersChanged (Hash.value xa) (Hash.value xb) of
                ( True, x ) ->
                    ( True, mList x )

                ( False, _ ) ->
                    ( False, a )

        ( MTuple xsa, MTuple xsb ) ->
            case tupleMap2 (\x y -> joinNumbersChanged (Hash.value x) (Hash.value y)) xsa xsb of
                Just results ->
                    if List.any Tuple.first (tupleToList results) then
                        ( True, mTuple (tupleMap Tuple.second results) )

                    else
                        ( False, a )

                Nothing ->
                    ( False, a )

        ( MRecord fieldsA, MRecord fieldsB ) ->
            let
                step key ta ( changed, acc ) =
                    case Dict.get key fieldsB of
                        Just tb ->
                            case joinNumbersChanged (Hash.value ta) (Hash.value tb) of
                                ( True, t ) ->
                                    ( True, Dict.insert key (hashChild t) acc )

                                ( False, _ ) ->
                                    ( changed, acc )

                        Nothing ->
                            ( changed, acc )
            in
            case Dict.foldl step ( False, fieldsA ) fieldsA of
                ( True, fields ) ->
                    ( True, mRecord (Dict.map (\_ t -> Hash.value t) fields) )

                ( False, _ ) ->
                    ( False, a )

        ( MCustom homeA nameA argsA, MCustom homeB nameB argsB ) ->
            if homeA == homeB && nameA == nameB && List.length argsA == List.length argsB then
                case joinNumbersList argsA argsB of
                    ( True, args ) ->
                        ( True, mCustom homeA nameA (List.map Hash.value args) )

                    ( False, _ ) ->
                        ( False, a )

            else
                ( False, a )

        _ ->
            ( False, a )


{-| Returns the pointwise `joinNumbersChanged` of two lists, paired with whether
any element changed. The lists must have the same length; the extra elements of a
longer one are dropped.
-}
joinNumbersList : List (Hashed MonoType) -> List (Hashed MonoType) -> ( Bool, List (Hashed MonoType) )
joinNumbersList xs ys =
    List.foldr
        (\( x, y ) ( changed, acc ) ->
            case joinNumbersChanged (Hash.value x) (Hash.value y) of
                ( True, t ) ->
                    ( True, hashChild t :: acc )

                ( False, _ ) ->
                    ( changed, x :: acc )
        )
        ( False, [] )
        (List.map2 Tuple.pair xs ys)


{-| Returns `widenSets a`, paired with whether it differs from `a` under `==`.
Widening a leaf, or a type whose arrows already carry `topWiden`, changes
nothing and is not reported as a change.
-}
joinWidened : MonoType -> ( Bool, MonoType )
joinWidened a =
    let
        widened =
            widenSets a
    in
    ( widened /= a, widened )


{-| Returns the pointwise `joinAnnotationsChanged` of two lists, paired with
whether any element changed. When none did, the list returned is `xsA` itself.
The lists are meant to have the same length; the walk stops at the end of the
shorter.
-}
joinListChanged : List (Hashed MonoType) -> List (Hashed MonoType) -> ( Bool, List (Hashed MonoType) )
joinListChanged xsA xsB =
    joinListChangedHelp xsA xsB xsA False []


{-| Does the work of `joinListChanged`: `acc` holds the joined elements so far in
reverse, and `original` is returned when no element changed.
-}
joinListChangedHelp : List (Hashed MonoType) -> List (Hashed MonoType) -> List (Hashed MonoType) -> Bool -> List (Hashed MonoType) -> ( Bool, List (Hashed MonoType) )
joinListChangedHelp remA remB original anyChanged acc =
    case ( remA, remB ) of
        ( x :: restA, y :: restB ) ->
            let
                ( changed, joined ) =
                    joinAnnotationsChanged (Hash.value x) (Hash.value y)

                -- An unchanged element is `==` to `x`, so `x` is kept and not wrapped again.
                joinedChild =
                    if changed then
                        hashChild joined

                    else
                        x
            in
            joinListChangedHelp restA restB original (anyChanged || changed) (joinedChild :: acc)

        _ ->
            if anyChanged then
                ( True, List.reverse acc )

            else
                ( False, original )


{-| Returns the field-by-field `joinAnnotationsChanged` of two records' fields,
paired with whether any field changed. Changed fields are inserted into
`fieldsA`, and when none changed the map returned is `fieldsA` itself. A field
missing from `fieldsB` is joined with itself.
-}
joinFieldsChanged : Dict Name (Hashed MonoType) -> Dict Name (Hashed MonoType) -> ( Bool, Dict Name (Hashed MonoType) )
joinFieldsChanged fieldsA fieldsB =
    let
        fold key ta accPair =
            let
                ( changed, joined ) =
                    joinAnnotationsChanged (Hash.value ta) (Hash.value (Maybe.withDefault ta (Dict.get key fieldsB)))
            in
            if changed then
                ( True, Dict.insert key (hashChild joined) (Tuple.second accPair) )

            else
                accPair
    in
    case Dict.foldl fold ( False, fieldsA ) fieldsA of
        ( True, newFields ) ->
            ( True, newFields )

        _ ->
            ( False, fieldsA )


{-| Returns whether joining `b` into `a` leaves `a` as it is, that is whether
`unionAnno a b == a`, without building the join. `LSet xs` and `LPartial xs`
cover a set of members only when they hold all of them.

It must agree with `unionAnno`, because `joinAnnotationsChanged` keeps an
arrow's annotation when this returns `True` and reports a change when it returns
`False`. It does agree except on provenance codes: any ⊤ covers any other ⊤ here,
but `unionAnno` keeps the lower code, so `unionAnno (LTop 5) (LTop 1)` is
`LTop 1`, not `a`.

-}
annoCovers : LambdaSetAnno -> LambdaSetAnno -> Bool
annoCovers a b =
    case ( a, b ) of
        ( LTop _, _ ) ->
            True

        ( LPartial _, LVar _ ) ->
            True

        ( LPartial xs, LPartial ys ) ->
            sortedSubsetOf ys xs

        ( LPartial xs, LSet ys ) ->
            sortedSubsetOf ys xs

        ( LPartial _, LTop _ ) ->
            False

        ( _, LPartial _ ) ->
            False

        ( LVar i, LVar j ) ->
            i == j

        ( LVar _, _ ) ->
            False

        ( LSet _, LTop _ ) ->
            False

        ( LSet _, LVar _ ) ->
            False

        ( LSet xs, LSet ys ) ->
            sortedSubsetOf ys xs


{-| Returns whether every element of `ys` is in `xs`. Both lists must be in
ascending order without duplicates; given lists that are not, the answer can
be wrong.
-}
sortedSubsetOf : List Int -> List Int -> Bool
sortedSubsetOf ys xs =
    case ( ys, xs ) of
        ( [], _ ) ->
            True

        ( _, [] ) ->
            False

        ( y :: yRest, x :: xRest ) ->
            if y == x then
                sortedSubsetOf yRest xRest

            else if x < y then
                sortedSubsetOf ys xRest

            else
                -- y < x: ys is ascending, so y appears nowhere in the rest of xs.
                False


{-| Returns whether two dictionaries have the same keys, without building a list.
Equal sizes, with every key of `a` present in `b`, make the two key sets the
same.
-}
sameFieldKeys : Dict Name a -> Dict Name b -> Bool
sameFieldKeys a b =
    Dict.size a == Dict.size b && Dict.foldl (\k _ ok -> ok && Dict.member k b) True a


{-| Returns `overlayAnnotations structural annoSource`, paired with whether it
differs from `structural`. When the flag is `False` the type returned is
`structural` itself.
-}
overlayAnnotationsChanged : MonoType -> MonoType -> ( Bool, MonoType )
overlayAnnotationsChanged structural annoSource =
    if structural == annoSource then
        ( False, structural )

    else
        case ( structural, annoSource ) of
            ( MFunction annoA argsA retA, MFunction annoB argsB retB ) ->
                if List.length argsA == List.length argsB then
                    let
                        ( argsChanged, args ) =
                            overlayListChanged argsA argsB

                        ( retChanged, ret ) =
                            overlayAnnotationsChanged (Hash.value retA) (Hash.value retB)
                    in
                    if argsChanged || retChanged || annoA /= annoB then
                        ( True, mFunction annoB (List.map Hash.value args) ret )

                    else
                        ( False, structural )

                else
                    ( False, structural )

            ( MList xa, MList xb ) ->
                case overlayAnnotationsChanged (Hash.value xa) (Hash.value xb) of
                    ( True, x ) ->
                        ( True, mList x )

                    ( False, _ ) ->
                        ( False, structural )

            ( MTuple xsa, MTuple xsb ) ->
                case tupleMap2 (\x y -> overlayAnnotationsChanged (Hash.value x) (Hash.value y)) xsa xsb of
                    Just results ->
                        if List.any Tuple.first (tupleToList results) then
                            ( True, mTuple (tupleMap Tuple.second results) )

                        else
                            ( False, structural )

                    Nothing ->
                        ( False, structural )

            ( MRecord fieldsA, MRecord fieldsB ) ->
                if sameFieldKeys fieldsA fieldsB then
                    case overlayFieldsChanged fieldsA fieldsB of
                        ( True, fields ) ->
                            ( True, mRecord (Dict.map (\_ t -> Hash.value t) fields) )

                        ( False, _ ) ->
                            ( False, structural )

                else
                    ( False, structural )

            ( MCustom homeA nameA argsA, MCustom homeB nameB argsB ) ->
                if homeA == homeB && nameA == nameB && List.length argsA == List.length argsB then
                    case overlayListChanged argsA argsB of
                        ( True, args ) ->
                            ( True, mCustom homeA nameA (List.map Hash.value args) )

                        ( False, _ ) ->
                            ( False, structural )

                else
                    ( False, structural )

            _ ->
                ( False, structural )


{-| Returns the pointwise `overlayAnnotationsChanged` of two lists, paired with
whether any element changed. When none did, the list returned is `xsA` itself.
Elements of `xsA` beyond the end of `xsB` are kept as they are.
-}
overlayListChanged : List (Hashed MonoType) -> List (Hashed MonoType) -> ( Bool, List (Hashed MonoType) )
overlayListChanged xsA xsB =
    case ( xsA, xsB ) of
        ( x :: ra, y :: rb ) ->
            let
                ( c1, x1 ) =
                    overlayAnnotationsChanged (Hash.value x) (Hash.value y)

                ( c2, rest ) =
                    overlayListChanged ra rb

                -- An unchanged element is `x` itself, so it is kept and not wrapped again.
                overlaidChild =
                    if c1 then
                        hashChild x1

                    else
                        x
            in
            if c1 || c2 then
                ( True, overlaidChild :: rest )

            else
                ( False, xsA )

        _ ->
            ( False, xsA )


{-| Returns the field-by-field `overlayAnnotationsChanged` of two records' fields,
paired with whether any field changed. Changed fields are inserted into
`fieldsA`, and when none changed the map returned is `fieldsA` itself.
-}
overlayFieldsChanged : Dict Name (Hashed MonoType) -> Dict Name (Hashed MonoType) -> ( Bool, Dict Name (Hashed MonoType) )
overlayFieldsChanged fieldsA fieldsB =
    let
        fold key ta accPair =
            let
                ( changed, overlaid ) =
                    overlayAnnotationsChanged (Hash.value ta) (Hash.value (Maybe.withDefault ta (Dict.get key fieldsB)))
            in
            if changed then
                ( True, Dict.insert key (hashChild overlaid) (Tuple.second accPair) )

            else
                accPair
    in
    case Dict.foldl fold ( False, fieldsA ) fieldsA of
        ( True, newFields ) ->
            ( True, newFields )

        _ ->
            ( False, fieldsA )


{-| Returns `structural` with each arrow's annotation replaced by the annotation at
the same position in `annoSource`, wherever the two types have the same shape.
Where they differ (a different constructor, number of arguments, field names or
custom type), that part of `structural` is kept with its own annotations.

Only annotations are taken from `annoSource`; all structure, leaves included,
is `structural`'s. It is not a join: `annoSource` wins outright, so a ⊤ in
`structural` is replaced by a set, and a set by a ⊤.

-}
overlayAnnotations : MonoType -> MonoType -> MonoType
overlayAnnotations structural annoSource =
    Tuple.second (overlayAnnotationsChanged structural annoSource)


{-| Returns the member of the type's outermost arrow when its annotation is an
`LSet` of exactly one member. An `LPartial` of one member gives `Nothing`,
since other functions may flow through that arrow too.
-}
singletonHeadMember : MonoType -> Maybe Int
singletonHeadMember monoType =
    case headAnno monoType of
        LSet [ m ] ->
            Just m

        _ ->
            Nothing


{-| Returns the join of two annotations: one that admits every function `a` or `b`
admits.

    ⊤ p,      ⊤ q       -> ⊤ with the lower of p and q
    ⊤,        anything  -> that ⊤
    LVar i,   LVar i    -> LVar i
    LVar i,   LVar j    -> ⊤ with code 1, `conflict`
    LVar,     LSet ys   -> LPartial ys
    LPartial, anything but ⊤
                        -> LPartial of the members either names
    LSet xs,  LSet ys   -> LSet (xs ∪ ys)

Two different set variables cannot be joined into one variable, so they give
⊤. A set variable meeting a complete set keeps the set's members, but the
variable may stand for more, so the result is an `LPartial`. Once an
`LPartial` is involved the result stays one, unless the other side is ⊤.

-}
unionAnno : LambdaSetAnno -> LambdaSetAnno -> LambdaSetAnno
unionAnno a b =
    case ( a, b ) of
        ( LTop mergeP, LTop mergeQ ) ->
            topOfKind (min mergeP mergeQ)

        ( LTop _, _ ) ->
            a

        ( _, LTop _ ) ->
            b

        ( LVar i, LVar j ) ->
            if i == j then
                LVar i

            else
                topConflict

        ( LVar _, LSet ys ) ->
            LPartial ys

        ( LSet xs, LVar _ ) ->
            LPartial xs

        ( LPartial xs, LPartial ys ) ->
            LPartial (unionSortedInts xs ys)

        ( LPartial xs, LSet ys ) ->
            LPartial (unionSortedInts xs ys)

        ( LSet xs, LPartial ys ) ->
            LPartial (unionSortedInts xs ys)

        ( LPartial xs, LVar _ ) ->
            LPartial xs

        ( LVar _, LPartial ys ) ->
            LPartial ys

        ( LSet xs, LSet ys ) ->
            LSet (unionSortedInts xs ys)


{-| Returns the union of two lists in ascending order without duplicates, given two
lists that are each in ascending order without duplicates.
-}
unionSortedInts : List Int -> List Int -> List Int
unionSortedInts xs ys =
    case ( xs, ys ) of
        ( [], _ ) ->
            ys

        ( _, [] ) ->
            xs

        ( x :: xRest, y :: yRest ) ->
            if x < y then
                x :: unionSortedInts xRest ys

            else if y < x then
                y :: unionSortedInts xs yRest

            else
                x :: unionSortedInts xRest yRest


{-| Returns the type with every residual number variable replaced by `MInt`.

A _residual number variable_ is an `MVar _ CNumber`, or an `MVar id CEcoValue`
for which `isNumber id` holds: a variable found to be a number after its
constraint was stamped. Every other `MVar` is left as it is, as is every arrow
annotation. A type with nothing to replace is returned as it is, not copied.

-}
resolveNumberType : (MVarId -> Bool) -> MonoType -> MonoType
resolveNumberType isNumber monoType =
    if typeHasResidualNumber isNumber monoType then
        resolveNumberTypeRebuild isNumber monoType

    else
        monoType


{-| Returns whether the type contains a residual number variable, as
`resolveNumberType` defines it.
-}
typeHasResidualNumber : (MVarId -> Bool) -> MonoType -> Bool
typeHasResidualNumber isNumber monoType =
    case monoType of
        MVar mvarId constraint ->
            case constraint of
                CNumber ->
                    True

                CEcoValue ->
                    isNumber mvarId

        MList inner ->
            typeHasResidualNumber isNumber (Hash.value inner)

        MTuple elems ->
            anyResidualNumber isNumber (tupleToList elems)

        MRecord fields ->
            Dict.foldl (\_ t acc -> acc || typeHasResidualNumber isNumber (Hash.value t)) False fields

        MCustom _ _ args ->
            anyResidualNumber isNumber args

        MFunction _ args result ->
            anyResidualNumber isNumber args || typeHasResidualNumber isNumber (Hash.value result)

        _ ->
            False


{-| Returns whether any type in `xs` contains a residual number variable.
-}
anyResidualNumber : (MVarId -> Bool) -> List (Hashed MonoType) -> Bool
anyResidualNumber isNumber xs =
    case xs of
        [] ->
            False

        x :: rest ->
            typeHasResidualNumber isNumber (Hash.value x) || anyResidualNumber isNumber rest


{-| Returns the type with its residual number variables replaced by `MInt`, as
`resolveNumberType` does, rebuilding this level. Each child goes back through
`resolveNumberType`, so a child with nothing to replace is kept as it is.

It is called only on a type that `typeHasResidualNumber` accepts, so a variable
here is a residual number variable.

-}
resolveNumberTypeRebuild : (MVarId -> Bool) -> MonoType -> MonoType
resolveNumberTypeRebuild isNumber monoType =
    case monoType of
        MVar _ _ ->
            MInt

        MList inner ->
            mList (resolveNumberType isNumber (Hash.value inner))

        MTuple elems ->
            mTuple (tupleMap (\t -> resolveNumberType isNumber (Hash.value t)) elems)

        MRecord fields ->
            mRecord (Dict.map (\_ t -> resolveNumberType isNumber (Hash.value t)) fields)

        MCustom home name args ->
            mCustom home name (List.map (\t -> resolveNumberType isNumber (Hash.value t)) args)

        MFunction anno args result ->
            mFunction anno (List.map (\t -> resolveNumberType isNumber (Hash.value t)) args) (resolveNumberType isNumber (Hash.value result))

        _ ->
            monoType


{-| Returns what a function type gives once every stage has been applied, or the
type itself when it is not a function. For
`MFunction _ [ MInt ] (MFunction _ [ MInt ] MInt)` it is `MInt`.
-}
resultTypeOf : MonoType -> MonoType
resultTypeOf monoType =
    case monoType of
        MFunction _ _ result ->
            resultTypeOf (Hash.value result)

        _ ->
            monoType


{-| Returns whether the type contains an `MVar` of either constraint.
-}
containsAnyMVar : MonoType -> Bool
containsAnyMVar monoType =
    case monoType of
        MVar _ _ ->
            True

        MList t ->
            containsAnyMVar (Hash.value t)

        MFunction _ args result ->
            containsAnyMVarList args || containsAnyMVar (Hash.value result)

        MTuple elems ->
            containsAnyMVarList (tupleToList elems)

        MRecord fields ->
            Dict.foldl (\_ t acc -> acc || containsAnyMVar (Hash.value t)) False fields

        MCustom _ _ args ->
            containsAnyMVarList args

        _ ->
            False


{-| Returns whether any type in `types` contains an `MVar`.
-}
containsAnyMVarList : List (Hashed MonoType) -> Bool
containsAnyMVarList types =
    case types of
        [] ->
            False

        t :: rest ->
            containsAnyMVar (Hash.value t) || containsAnyMVarList rest


{-| The identity of one closure: the module its code belongs to and a number that
tells it apart from the module's other closures.
-}
type LambdaId
    = AnonymousLambda ModuleName.Canonical Int



-- ============================================================================
-- ====== SPECIALIZATION KEYS AND IDS ======
-- ============================================================================


{-| A definition that can be specialized. `Global` is a top-level value of a
module. `Accessor` is the function `.field` for the record field it names,
which belongs to no module.
-}
type Global
    = Global ModuleName.Canonical Name
    | Accessor Name


{-| What a specialization is filed under: a global and a type. The type recorded
for it in the registry's `reverseMapping` can differ from this one.

In a `SpecKeyMap`, two keys are the same specialization when their globals are
`==` and their types have the same spec key, which is coarser than `==` on the
whole `SpecKey`.

-}
type SpecKey
    = SpecKey Global MonoType


{-| The number of a specialization. It is the specialization's index in the
`MonoGraph`'s node array and in the registry's `reverseMapping`.

This is a name for `Int`, not a new type, so the compiler accepts any `Int`
where a `SpecId` is expected.

-}
type alias SpecId =
    Int


{-| The record of which specializations exist.

`nextId` is the SpecId the next new specialization will get. `mapping` finds a
specialization's SpecId from its `SpecKey`. `reverseMapping` holds, at each
SpecId's index, the global and type recorded for that specialization, or
`Nothing` for one that has been pruned. `unfiled` has the global of each
specialization of the state file of an earlier build whose type this build has
not read, and `reverseMapping` has `Nothing` for it too. It is empty when there
is none. So a step after the monomorphizer asks `Compiler.IR.Mono.Registry`
(`entryAt`, `has`, `globalAt`) and does not read `reverseMapping`. `countByGlobal` counts the
specializations created for each global.

`mapping` and `countByGlobal` serve the monomorphizer. The graph it returns has
them empty, so a later pass finds a specialization through `reverseMapping`.

`symbols` holds, at each SpecId's index, the symbol the specialization is
emitted under, or `""` when it has none; `Compiler.IR.Mono.StableNames.symbolOf`
then gives a name made from the SpecId. It may be shorter than
`reverseMapping`: a missing index is the same as `""`.

`lambdaPlaces` gives each source lambda, by its number, the name that says where it
is in the source (`Compiler.IR.Typed.FreeLocals.lambdaHolders`). The symbols of
closures are made from it.

`unitModules` has the specializations whose code belongs to another module than that
of their global, each with that module: one made for a function of the module, such as
`List.map` for a lambda (`Compiler.Monomorphize.Solver.MemberNames`).

`lambdaPlaces` and `unitModules` are filled when the specializations get their
symbols, and are empty before.

-}
type alias SpecializationRegistry =
    { nextId : Int
    , mapping : SpecKeyMap SpecId
    , reverseMapping : Array (Maybe ( Global, MonoType ))
    , unfiled : Array (Maybe Global)
    , countByGlobal : Kv Global Int
    , symbols : Array String
    , lambdaPlaces : Dict Int String
    , unitModules : Dict SpecId ModuleName.Canonical
    }



-- ============================================================================
-- ====== CONSTRUCTOR SHAPES ======
-- ============================================================================


{-| One constructor of a custom type as code generation needs it: its name, its
tag, and the types of its fields in order. It says nothing about layout, which
code generation works out from it.

`tag` is the tag `Compiler.IR.Runtime.CtorTag.effective` gives the constructor,
which is not its declaration index for every constructor.

-}
type alias CtorShape =
    { name : Name
    , tag : Int
    , fieldTypes : List MonoType
    }



-- ============================================================================
-- ====== MONO GRAPH ======
-- ============================================================================


{-| The whole monomorphized program.

`nodes` holds each specialization's code at its SpecId's index, or `Nothing`
where there is none, as for a pruned one. `main` is the program's `main`, and
`flagsDecoder` the specialization of its flags init, if it has one: the
`() -> Environment` function that makes the flags of an eco/system program.
`flagsType` is the type of the flags a host gives the program, before any
representation pass ran, and `Nothing` when it takes none: when `main` is not a
`Program`, and for an eco/system program. `ctorShapes` gives the shapes of a
custom type's constructors, by type. `nextLambdaIndex` is the number the next
closure made will get.

`callEdges`, `specHasEffects` and `specValueUsed` are derived from the nodes
when the graph is built, and not every later pass keeps them up to date; a
pass may empty them. `callEdges` holds, at each SpecId's index, SpecIds its node
refers to: all of them at first, and after `Compiler.Monomorphize.Prune.pruneAfterInline`
only those in the same strongly connected component.

`lssMemberOrigins`, `lssMemberKinds`, `lssBlockedMembers` and
`lssMemberHashes` are tables about lambda-set members, by member. The
substitution engine leaves the first three empty. `lssMemberHashes` holds a
hash of each member's stable key, filled only with `names.stable` on.
`listCallbacks` is keyed by the SpecId of a `List` function that code generation
compiles to a template op, and names the code its function parameter can only
be; ABI cloning fills it in. `memberHomes` gives, for a member that is a
closure, the one specialization whose copy of it a call may name; the inlining step fills
it in, before it copies anything, and a member that is not in it has none (see
`Compiler.MonoOpt.LambdaHomeRun`).

`lambdaFacts` is what the monomorphizer says about the lambdas for that step.

`nameCensus` holds counters for the `--stats` report.

-}
type MonoGraph
    = MonoGraph
        { nodes : Array (Maybe MonoNode)
        , loaded : Loaded -- which specializations `nodes` has; the others may be there and not be loaded
        , main : MainInfo
        , registry : SpecializationRegistry
        , ctorShapes : LayoutMap (List CtorShape)
        , nextLambdaIndex : Int
        , callEdges : Array (Maybe (List Int))
        , specHasEffects : BitSet -- SpecIds whose node refers to a Debug kernel function
        , specValueUsed : BitSet -- SpecIds some node refers to, and main's
        , ports : List PortRegistration -- by key with the solver engine
        , flagsDecoder : Maybe SpecId
        , flagsType : Maybe MonoType
        , lssMemberOrigins : Dict Int MemberOrigin -- for members that are not lambdas
        , lssMemberKinds : Dict Int String -- each member's key as text; empty without `lss.report`
        , lssBlockedMembers : Dict Int () -- members ABI cloning must not stamp
        , lssMemberHashes : Dict Int Int
        , nameCensus : Dict String Int
        , listCallbacks : Dict Int CallbackStamp
        , memberHomes : Dict Int SpecId
        , lambdaFacts : LambdaFacts
        , repr : ReprInfo -- what the representation passes changed
        }


{-| What only the monomorphizer knows of the lambdas and that tells whether a lambda can be in
several specializations: what its member's key says, and what the declared types say.

`signatures` holds every lambda member that is not the root lambda of a definition, with the names
of the captured values whose lambda sets its key has (invariant LSS_042). A captured value whose type
has a function in it can be missing there. `homeTypes` holds the specializations whose type a user
can choose lambda sets in. The type of any other specialization is all there is to know about it.
`complete` holds the lambda members whose key says all that the code of the lambda depends on. It is
filled in after monomorphization, before the representation passes
(`Compiler.Monomorphize.LambdaFacts.markComplete`). `unitModules` holds the module that a
specialization made for the lambda alone belongs to, where that is not the module the lambda is in
(as `SpecializationRegistry.unitModules` does for the others). The substitution engine leaves all
four empty.

-}
type alias LambdaFacts =
    { signatures : Dict Int (List Name)
    , homeTypes : Dict SpecId HomeType
    , complete : Set Int
    , unitModules : Dict Int ModuleName.Canonical
    }


{-| The type of a specialization in which there are lambda sets that a user of it can choose.

It is `Parts` with the type's parameters, those of every stage, and then the final result; or
`Unfixed` when lambda members cannot tell what its sets are: a set is on an arrow that is in no
part, is a set variable, or has a lambda in it of which a key gives only the family.

-}
type HomeType
    = Parts (List TypePart)
    | Unfixed


{-| A parameter or the final result of a specialization: whether a function is in its type, whether
one is in its declared type, and the type variables of the declared type. Where the declared type is
not known, `declaredArrow` is `True`.
-}
type alias TypePart =
    { arrow : Bool
    , declaredArrow : Bool
    , vars : Set Int
    }


{-| The facts of a graph without lambda members.
-}
noLambdaFacts : LambdaFacts
noLambdaFacts =
    { signatures = Dict.empty
    , homeTypes = Dict.empty
    , complete = Set.empty
    , unitModules = Dict.empty
    }


{-| What the representation passes chose for the custom types of a graph, for the
code generator and the type table. A type in none of its tables has the ordinary
representation. A pass that is off leaves its own tables empty.

`Compiler.MonoOpt.EraseWrappers` replaces a type that only wraps another by the
type it wraps. `erasedKeys` holds each type it erased, as it was before erasure,
and `printShapes` the entries of the graph's `ctorShapes` that erasure changed, as they
were before it, so that the type table can still describe the wrappers and
`Debug.toString` print them. A type it does not have is described from `ctorShapes`.

`nullable` holds each type `Compiler.MonoOpt.NullableMaybe` represents as its
payload or a null word, and `tagged` each type
`Compiler.MonoOpt.TaggedUnions` represents by tagged words, with the form of
each constructor, by name.

`kernelVisible` and `tagCensus` are for the constructor census only, and are
empty when it is off. `kernelVisible` lists the home and name of each type whose
representation kernel code may depend on, and `tagCensus` a label for each
constructor, as `Compiler.MonoOpt.TaggedUnions.censusLabels` gives it.

-}
type alias ReprInfo =
    { printShapes : LayoutMap (List CtorShape)
    , erasedKeys : LayoutMap ()
    , nullable : LayoutMap NullableInfo
    , kernelVisible : List ( String, String )
    , tagCensus : LayoutMap (List ( Name, String ))
    , tagged : LayoutMap (List ( Name, TagForm ))
    }


{-| How one constructor of a tagged union is represented. A _tagged union_ is a
custom type each of whose words carries the constructor's declaration index, in
bits 43 to 52, so that a test need not read the heap.

`TagNullary` is a constructor without fields, held as its null-cons word: a
constant that contains the index already.

`TagBare` is a constructor whose one field is a boxed value. The value is that
field's own word with the index added, and no object is allocated for the
constructor.

`TagBoxed` is a constructor held as an ordinary heap object, with the index
added to the pointer.

-}
type TagForm
    = TagNullary
    | TagBare
    | TagBoxed


{-| How a nullable type, one with a constructor without fields and a constructor
with one, is represented: `nullCtor` is the constant word `nullWord`, and
`valueCtor` is its field itself. A value is the null constructor exactly when it
is that word, so `nullWord` is one that no value of the field's type can be.
`nullFirst` says that `nullCtor` is declared before `valueCtor`, which the word
does not tell.
-}
type alias NullableInfo =
    { nullCtor : Name
    , valueCtor : Name
    , nullWord : NullWord
    , nullFirst : Bool
    }


{-| The constant word that stands for the null constructor of a nullable type.
Its bits are `(index << 43) | 4 | constant`.

With `nullCons` set, `constant` is 3 and the word is the null-cons word of the
nullary constructor, whose tag is `index`. Otherwise `constant` is 2. The word is
then the Empty constant when `index` is 0, and a _spare word_ of level `index`
when it is higher. A spare word means nothing outside nullable types.
`Compiler.MonoOpt.NullableMaybe` chooses only spare words of the highest levels.

-}
type alias NullWord =
    { nullCons : Bool
    , index : Int
    }


{-| The Empty constant as a null word.
-}
emptyNullWord : NullWord
emptyNullWord =
    { nullCons = False, index = 0 }


{-| The largest `NullWord.index` a word can hold, in the 10 bits it has for one.
-}
nullWordMaxIndex : Int
nullWordMaxIndex =
    1023


{-| How many nullable types, less one, can be nested in one another, each the
field of the next. The null words take the levels from
`nullWordMaxIndex - nullMaxDepth` up, and a tagged union can number its
constructors with the indices below that.
-}
nullMaxDepth : Int
nullMaxDepth =
    255


{-| A `ReprInfo` with nothing in it.
-}
emptyReprInfo : ReprInfo
emptyReprInfo =
    { printShapes = layoutMapEmpty
    , erasedKeys = layoutMapEmpty
    , nullable = layoutMapEmpty
    , kernelVisible = []
    , tagCensus = layoutMapEmpty
    , tagged = layoutMapEmpty
    }


{-| Returns the graph with these tables emptied, to free memory:
`lssMemberKinds`, `lssBlockedMembers`, `lssMemberHashes`, `lambdaFacts`, the registry's `mapping`
and `countByGlobal`, and the `specHasEffects` and `specValueUsed` sets.
`lssMemberOrigins` is emptied too, unless `keepOrigins` is set.

Whether a table is still needed is for the caller to know; this only empties
them.

-}
clearLssTables : { keepOrigins : Bool } -> MonoGraph -> MonoGraph
clearLssTables { keepOrigins } (MonoGraph record) =
    let
        registry =
            record.registry
    in
    MonoGraph
        { record
            | lssMemberKinds = Dict.empty
            , lssBlockedMembers = Dict.empty
            , lssMemberHashes = Dict.empty
            , lambdaFacts = noLambdaFacts
            , lssMemberOrigins =
                if keepOrigins then
                    record.lssMemberOrigins

                else
                    Dict.empty
            , registry = { registry | mapping = specKeyMapEmpty, countByGlobal = Kv.empty }
            , specHasEffects = BitSet.empty
            , specValueUsed = BitSet.empty
        }


{-| What a lambda-set member stands for when it is not a lambda.

`OriginGlobal` is a top-level definition used as a function value, and
`OriginCtor` a constructor used as one, each by its home module and name. A
constructor of an erased wrapper type is an `OriginGlobal`, since it has become
an ordinary function.

`OriginKernel` is a kernel function, by its prefix (`Elm` or `Eco`), home and
name. `OriginAccessor` is the accessor function for the named record field.

`OriginPap` is a partial application of a global, by its home module and name,
with the number of arguments already supplied. A call through one must not be
turned into a direct call of the global's specialization with the call's own
arguments, which would lose those already supplied: they have to be read back out
of the closure. The flag tells whether the global's declared type fixes the types
of the supplied arguments (`Compiler.Monomorphize.FixedPrefix.isFixed`).

-}
type MemberOrigin
    = OriginGlobal ModuleName.Canonical Name
    | OriginKernel Name Name Name
    | OriginCtor ModuleName.Canonical Name
    | OriginAccessor Name
    | OriginPap ModuleName.Canonical Name Int Bool


{-| A port the program uses, found during monomorphization.

`key` is the `toComparableGlobal` of the port's global, so that a port used in
several specializations is registered once. `payloadType` is the type of the
values the port carries (`portPayloadType`), as monomorphization found it, before
any representation pass ran. The port is registered with the runtime by this
type's entry in the type table, which says how its values are built and read.

-}
type alias PortRegistration =
    { name : String
    , key : String
    , incoming : Bool
    , payloadType : MonoType
    }


{-| Returns the payload type of a port whose parameter type is `paramType`: for
an outgoing port (`incoming` False) the parameter itself, and for an incoming
port the first argument of the tagger it takes. An incoming port whose
parameter is not a function, which canonicalization rules out, has the
parameter as its payload.
-}
portPayloadType : Bool -> MonoType -> MonoType
portPayloadType incoming paramType =
    if incoming then
        case paramType of
            MFunction _ (arg :: _) _ ->
                Hash.value arg

            _ ->
                paramType

    else
        paramType


{-| The type a port's code gives the value it passes to the kernel function
`Platform.leaf`: a boxed type variable, whatever the port carries. The value is
the payload of an outgoing port, or the tagger of an incoming one, and an `Int`
payload is therefore boxed at the call.
-}
portLeafValueType : MonoType
portLeafValueType =
    MVar TypeIds.boxedMVarId CEcoValue


{-| Returns the flags type of a `main` of type `mainType` when that is a
`Platform.Program flags model msg`, and `Nothing` for any other type.
-}
programFlagsType : MonoType -> Maybe MonoType
programFlagsType mainType =
    case mainType of
        MCustom home name [ flags, _, _ ] ->
            if home == ModuleName.platform && name == "Program" then
                Just (Hash.value flags)

            else
                Nothing

        _ ->
            Nothing


{-| The program's `main`. `StaticMain` holds the SpecId of its specialization,
whether or not `main` is a `Program`. A flags init, when there is one, is not
part of this: it is `MonoGraph`'s `flagsDecoder`.
-}
type MainInfo
    = StaticMain SpecId



-- ============================================================================
-- ====== MONO NODES ======
-- ============================================================================


{-| The code of one specialization, which is what the `MonoGraph` stores at its
SpecId. Each kind carries a type last, which `nodeType` reads. For
`MonoCtor` it is the constructed custom type, not the constructor's function
type.

`MonoDefine` is a value or function given by an expression. A function's
expression is usually a `MonoClosure`.

`MonoTailFunc` is a function with named, typed parameters and a body. Its type
is the type of the whole function, not of its result. A tail-recursive
definition becomes one, and so does a record accessor that is a specialization
of its own.

`MonoCtor` is a constructor, with its home module and its shape (which holds its
name). It can have no fields, as `Nothing` has none. `MonoEnum` is a constructor
of a type in which no constructor has fields, with its home module, its name and
its tag, as `CtorShape` has it.

`MonoExtern` is a global whose code is not in the graph.

`MonoManagerLeaf` is the function of an effect module that makes a command or
subscription, with that module's name.

`MonoPortIncoming` and `MonoPortOutgoing` are ports, each with the function that
implements it.

-}
type MonoNode
    = MonoDefine MonoExpr MonoType
    | MonoTailFunc (List ( Name, MonoType )) MonoExpr MonoType
    | MonoCtor ModuleName.Canonical CtorShape MonoType
    | MonoEnum ModuleName.Canonical Name Int MonoType
    | MonoExtern MonoType
    | MonoManagerLeaf ModuleName.Canonical MonoType
    | MonoPortIncoming MonoExpr MonoType
    | MonoPortOutgoing MonoExpr MonoType



-- ============================================================================
-- ====== MONO EXPRESSIONS ======
-- ============================================================================


{-| Returns the type stored in a node, whichever kind it is.
-}
nodeType : MonoNode -> MonoType
nodeType node =
    case node of
        MonoDefine _ t ->
            t

        MonoTailFunc _ _ t ->
            t

        MonoCtor _ _ t ->
            t

        MonoEnum _ _ _ t ->
            t

        MonoExtern t ->
            t

        MonoManagerLeaf _ t ->
            t

        MonoPortIncoming _ t ->
            t

        MonoPortOutgoing _ t ->
            t


{-| An expression of the monomorphized program. Every kind except `MonoUnit`
carries its own type, which `typeOf` reads.

`MonoLiteral` is a literal. `MonoList` is a list literal of its element
expressions.

`MonoVarLocal` is a local variable. `MonoVarGlobal` refers to a specialization
by its SpecId. `MonoVarKernel` is a kernel function, with its kernel prefix,
home and name.

`MonoClosure` is a lambda, with what `ClosureInfo` describes and its body.

`MonoCall` calls a function value with arguments, and its `CallInfo` says how
the call is to be made. `MonoTailCall` is a call of the enclosing tail-recursive
function, named, which pairs each argument with the parameter it is passed to;
it has no `CallInfo`.

`MonoIf` holds its conditions with their branches, then the final `else`
branch. `MonoLet` binds a local definition around its body. Mutually recursive
definitions are a chain of directly nested `MonoLet`s, in which an earlier one
may refer to a later one. `MonoDestruct` binds one part of a value, as
`MonoDestructor` describes, around its body.

`MonoCase` is a `case`. Its first `Name` is a label for the case and its second
is the variable being matched, which the decision-tree paths start from. The
decision tree's leaves either hold a branch's body `Inline` or `Jump` to a
numbered branch in the list that follows, so that list holds only the branches
reached by a jump and can be empty: a walk over every branch has to read the
decision tree as well.

`MonoRecordCreate`, `MonoRecordAccess` and `MonoRecordUpdate` name record fields
by name only; where each field sits is decided by code generation.
`MonoTupleCreate` builds a tuple, and `MonoUnit` is the unit value.

`MonoAccessorValue` is `.field` used as a value, until
`Compiler.Monomorphize.ResolveAccessorValues` replaces it.

-}
type MonoExpr
    = MonoLiteral Literal MonoType
    | MonoVarLocal Name MonoType
    | MonoVarGlobal Region SpecId MonoType
    | MonoVarKernel Region Name Name Name MonoType
    | MonoList Region (List MonoExpr) MonoType
    | MonoClosure ClosureInfo MonoExpr MonoType
    | MonoCall Region MonoExpr (List MonoExpr) MonoType CallInfo
    | MonoTailCall Name (List ( Name, MonoExpr )) MonoType
    | MonoIf (List ( MonoExpr, MonoExpr )) MonoExpr MonoType
    | MonoLet MonoDef MonoExpr MonoType
    | MonoDestruct MonoDestructor MonoExpr MonoType
    | MonoCase Name Name (Decider MonoChoice) (List ( Int, MonoExpr )) MonoType
    | MonoRecordCreate (List ( Name, MonoExpr )) MonoType
    | MonoRecordAccess MonoExpr Name MonoType
    | MonoRecordUpdate MonoExpr (List ( Name, MonoExpr )) MonoType
    | MonoTupleCreate Region (TupleShape MonoExpr) MonoType
    | MonoUnit
    | MonoAccessorValue Region Name MonoType


{-| A literal value in an expression. `LChar` holds its character as a `String`.
-}
type Literal
    = LBool Bool
    | LInt Int
    | LFloat Float
    | LChar String
    | LStr String


{-| What a closure carries besides its body.

`lambdaId` identifies this closure. `srcLambda` is the lambda of the typed
optimized graph it was made from, when known; several closures may share one.
`lssMember` is the member that stands for this closure in lambda sets, or
`Nothing` when it has none, as for a wrapper the compiler made. `captures` are
the values the closure captures, each with the name it is known by inside the
body. The flag beside each does not say whether the capture is stored unboxed:
code generation decides that from the capture's type.

`closureKind` and `captureAbi` have the meaning they have in `CallInfo`, where
ABI cloning records what it finds. Here they are `Nothing` when nothing is
known.

-}
type alias ClosureInfo =
    { lambdaId : LambdaId
    , srcLambda : Maybe TypeIds.SrcLambdaId
    , lssMember : Maybe Int
    , captures : List ( Name, MonoExpr, Bool )
    , params : List ( Name, MonoType )
    , closureKind : MaybeClosureKind
    , captureAbi : Maybe CaptureABI
    }


{-| A local definition. `MonoDef` binds a name to the value of an expression.
`MonoTailDef` is a local tail-recursive function, with its parameters and body.
-}
type MonoDef
    = MonoDef Name MonoExpr
    | MonoTailDef Name (List ( Name, MonoType )) MonoExpr


{-| One binding made by destructuring: a name, the path from a variable to the part
of its value bound to the name, and that part's type.
-}
type MonoDestructor
    = MonoDestructor Name MonoPath MonoType


{-| The kind of value a path step reads into, which decides how code generation
reads it: a list, a two-tuple, a three-tuple, or a custom type, where
`CustomContainer` names the constructor whose layout gives the field's
position. There is no record kind: a record field is reached by `MonoField`.
-}
type ContainerKind
    = ListContainer
    | Tuple2Container
    | Tuple3Container
    | CustomContainer Name


{-| Returns the container kind of a tuple of this shape: `Tuple2Container` or
`Tuple3Container`.
-}
tupleContainerKind : TupleShape a -> ContainerKind
tupleContainerKind shape =
    case shape of
        T2 _ _ ->
            Tuple2Container

        T3 _ _ _ ->
            Tuple3Container


{-| A path from a variable to one part of its value, written from the outermost
step in.

`MonoRoot` is the variable, with its type. Every other step reads into the
value its inner path yields and carries the type of what it reads out, so
`getMonoPathType` reads the type of a whole path off its outermost step.
`MonoIndex` reads the field at a position of a container of the given kind; of a
list, position 0 is the head and any other the tail. `MonoField` reads a record
field by name, and `MonoUnbox` reads the one value a wrapper holds.

-}
type MonoPath
    = MonoIndex Int ContainerKind MonoType MonoPath
    | MonoField Name MonoType MonoPath
    | MonoUnbox MonoType MonoPath
    | MonoRoot Name MonoType


{-| Returns the type of the value a path yields.
-}
getMonoPathType : MonoPath -> MonoType
getMonoPathType path =
    case path of
        MonoRoot _ ty ->
            ty

        MonoIndex _ _ ty _ ->
            ty

        MonoField _ ty _ ->
            ty

        MonoUnbox ty _ ->
            ty


{-| Returns a short description of a type for an error message: the name of a
leaf type, the kind of a composite type without its contents, the name of a
custom type, or the id of a variable.
-}
monoTypeToDebugString : MonoType -> String
monoTypeToDebugString monoType =
    case monoType of
        MInt ->
            "MInt"

        MFloat ->
            "MFloat"

        MBool ->
            "MBool"

        MChar ->
            "MChar"

        MString ->
            "MString"

        MUnit ->
            "MUnit"

        MList _ ->
            "mList ..."

        MTuple _ ->
            "mTuple ..."

        MRecord _ ->
            "mRecord ..."

        MCustom _ name _ ->
            "mCustom " ++ name ++ " ..."

        MFunction _ _ _ ->
            "mFunction ..."

        MVar mvarId _ ->
            "MVar#" ++ String.fromInt (Id.toComparable mvarId)


{-| Returns types as Elm source would write them, for a message to the user. A custom type has its
module's name before it, and an unknown type is a variable with a number, as `a1`. The variables are numbered
from 0 as they come in the list, the same variable with one number in all of the types: their own ids say
nothing to the user, and they are not the same in each build. Lambda sets are left out, so two types that differ
only in those give the same text.
-}
monoTypesToElm : List MonoType -> List String
monoTypesToElm types =
    let
        numbered : MonoType -> Dict Int Int -> Dict Int Int
        numbered t found =
            case t of
                MVar mvarId _ ->
                    if Dict.member (Id.toComparable mvarId) found then
                        found

                    else
                        Dict.insert (Id.toComparable mvarId) (Dict.size found) found

                MList element ->
                    numbered (Hash.value element) found

                MTuple elements ->
                    List.foldl (Hash.value >> numbered) found (tupleToList elements)

                MRecord fields ->
                    Dict.foldl (\_ field -> numbered (Hash.value field)) found fields

                MCustom _ _ args ->
                    List.foldl (Hash.value >> numbered) found args

                MFunction _ params result ->
                    List.foldl (Hash.value >> numbered) found (params ++ [ result ])

                _ ->
                    found
    in
    List.map (monoTypeToElm (List.foldl numbered Dict.empty types)) types


{-| Does what `monoTypesToElm` does for one type, with the numbers of the variables given.
-}
monoTypeToElm : Dict Int Int -> MonoType -> String
monoTypeToElm variables monoType =
    let
        part : Hashed MonoType -> String
        part =
            Hash.value >> monoTypeToElm variables

        -- A part that needs parentheses after a type's name.
        argument : Hashed MonoType -> String
        argument t =
            case Hash.value t of
                MList _ ->
                    "(" ++ part t ++ ")"

                MCustom _ _ (_ :: _) ->
                    "(" ++ part t ++ ")"

                _ ->
                    parameter t

        -- A part that needs parentheses before an arrow.
        parameter : Hashed MonoType -> String
        parameter t =
            case Hash.value t of
                MFunction _ _ _ ->
                    "(" ++ part t ++ ")"

                _ ->
                    part t
    in
    case monoType of
        MInt ->
            "Int"

        MFloat ->
            "Float"

        MBool ->
            "Bool"

        MChar ->
            "Char"

        MString ->
            "String"

        MUnit ->
            "()"

        MList element ->
            "List " ++ argument element

        MTuple elements ->
            "( " ++ String.join ", " (List.map part (tupleToList elements)) ++ " )"

        MRecord fields ->
            "{ " ++ String.join ", " (List.map (\( name, t ) -> name ++ " : " ++ part t) (Dict.toList fields)) ++ " }"

        MCustom (ModuleName.Canonical _ home) name args ->
            String.join " " ((home ++ "." ++ name) :: List.map argument args)

        MFunction _ params result ->
            String.join " -> " (List.map parameter params ++ [ part result ])

        MVar mvarId _ ->
            "a" ++ String.fromInt (Maybe.withDefault 0 (Dict.get (Id.toComparable mvarId) variables))


{-| A path into the value a decision tree tests, like `MonoPath` but without a
record field step. `DtRoot` is the variable being matched, with its type, so
the path carries everything code generation needs to reach the value.
-}
type MonoDtPath
    = DtRoot Name MonoType
    | DtIndex Int ContainerKind MonoType MonoDtPath
    | DtUnbox MonoType MonoDtPath


{-| Returns the type of the value a decision-tree path yields.
-}
dtPathType : MonoDtPath -> MonoType
dtPathType path =
    case path of
        DtRoot _ ty ->
            ty

        DtIndex _ _ ty _ ->
            ty

        DtUnbox ty _ ->
            ty


{-| A decision tree for a `case`, whose leaves hold an `a`.

`Chain` holds one or more tests that must all pass, each on the value at its
path, then the tree to follow when they do and the tree to follow when they do
not. `FanOut` tests the value at one path, and holds a tree for each of its one
or more edge tests, which are `DT.FanTest`s, and a tree to follow when none
passes.

-}
type Decider a
    = Leaf a
    | Chain (NE.Nonempty ( MonoDtPath, DT.Test )) (Decider a) (Decider a)
    | FanOut MonoDtPath (NE.Nonempty ( DT.FanTest, Decider a )) (Decider a)


{-| What a `case` does at a leaf of its decision tree: evaluate the branch body
held `Inline` there, or `Jump` to the branch with that number in the
`MonoCase`'s list of shared branches.
-}
type MonoChoice
    = Inline MonoExpr
    | Jump Int



-- ============================================================================
-- ====== TYPE UTILITIES ======
-- ============================================================================


{-| Returns the type of an expression. For `MonoUnit` it is `MUnit`.
-}
typeOf : MonoExpr -> MonoType
typeOf expr =
    case expr of
        MonoLiteral _ t ->
            t

        MonoVarLocal _ t ->
            t

        MonoVarGlobal _ _ t ->
            t

        MonoVarKernel _ _ _ _ t ->
            t

        MonoList _ _ t ->
            t

        MonoClosure _ _ t ->
            t

        MonoCall _ _ _ t _ ->
            t

        MonoTailCall _ _ t ->
            t

        MonoIf _ _ t ->
            t

        MonoLet _ _ t ->
            t

        MonoDestruct _ _ t ->
            t

        MonoCase _ _ _ _ t ->
            t

        MonoRecordCreate _ t ->
            t

        MonoRecordAccess _ _ t ->
            t

        MonoRecordUpdate _ _ t ->
            t

        MonoTupleCreate _ _ t ->
            t

        MonoUnit ->
            MUnit

        MonoAccessorValue _ _ t ->
            t



-- ============================================================================
-- ====== COMPARISON FUNCTIONS ======
-- ============================================================================


{-| Returns a string that stands for a global, different for different globals.
-}
toComparableGlobal : Global -> String
toComparableGlobal global =
    case global of
        Global home name ->
            let
                (ModuleName.Canonical ( author, project ) modName) =
                    home
            in
            String.concat [ "G", author, "\u{0000}", project, "\u{0000}", modName, "\u{0000}", name ]

        Accessor fieldName ->
            String.concat [ "A", fieldName ]


{-| Returns the spec key of a type as a string.

`MVar _ CNumber` is written as `MInt` is, without its id. Every
`MVar _ CEcoValue` is written alike, whatever its id. Every ⊤ is written alike,
whatever its provenance code; `LVar n` keeps `n`; `LPartial xs` is written as
`LSet xs` is. Two different record types can give the same string, because
field names and field types are written one after the other with nothing
between them; `eqKeySpec` tells them apart.

-}
toComparableMonoType : MonoType -> String
toComparableMonoType monoType =
    String.concat (toComparableFragments True monoType [])


{-| Returns the representative of a type's spec key string: two types get `==`
representatives exactly when `toComparableMonoType` writes them alike, except
for the record ambiguity that function's docstring describes, which the
representatives keep apart.

It makes the merges the string makes and no others: `MVar _ CNumber` becomes
`MInt`; every `MVar _ CEcoValue` gets the id `TypeIds.boxedMVarId`; every ⊤
becomes `topWiden`; and `LPartial xs` becomes `LSet xs`. A type needing none of
them is returned as it is, so it keeps its hash slot; a
composite that is rebuilt is built with the smart constructors, and its
unchanged children are passed through as they are.

-}
specKeyType : MonoType -> MonoType
specKeyType monoType =
    case specKeyTypeChanged monoType of
        Just normalized ->
            normalized

        Nothing ->
            monoType


{-| Returns `specKeyType` of a type, or `Nothing` when that is the type itself.
-}
specKeyTypeChanged : MonoType -> Maybe MonoType
specKeyTypeChanged monoType =
    case monoType of
        MVar id constraint ->
            case constraint of
                CNumber ->
                    Just MInt

                CEcoValue ->
                    if id == TypeIds.boxedMVarId then
                        Nothing

                    else
                        Just (MVar TypeIds.boxedMVarId CEcoValue)

        MList inner ->
            Maybe.map mList (specKeyTypeChanged (Hash.value inner))

        MTuple elems ->
            case specKeyChildrenChanged (tupleToList elems) of
                Nothing ->
                    Nothing

                Just elems1 ->
                    case elems1 of
                        [ a, b ] ->
                            Just (mTuple (T2 a b))

                        [ a, b, c ] ->
                            Just (mTuple (T3 a b c))

                        _ ->
                            Nothing

        MRecord fields ->
            if Dict.foldl (\_ t changed -> changed || specKeyTypeChanged (Hash.value t) /= Nothing) False fields then
                Just (mRecord (Dict.map (\_ t -> specKeyType (Hash.value t)) fields))

            else
                Nothing

        MCustom home name args ->
            Maybe.map (mCustom home name) (specKeyChildrenChanged args)

        MFunction anno args ret ->
            let
                anno1 =
                    specKeyAnno anno

                argsChanged =
                    specKeyChildrenChanged args

                retChanged =
                    specKeyTypeChanged (Hash.value ret)
            in
            if anno1 == anno && argsChanged == Nothing && retChanged == Nothing then
                Nothing

            else
                Just
                    (mFunction anno1
                        (Maybe.withDefault (List.map Hash.value args) argsChanged)
                        (Maybe.withDefault (Hash.value ret) retChanged)
                    )

        _ ->
            Nothing


{-| Returns `specKeyType` of each child, or `Nothing` when that is every child
itself.
-}
specKeyChildrenChanged : List (Hashed MonoType) -> Maybe (List MonoType)
specKeyChildrenChanged children =
    case children of
        [] ->
            Nothing

        child :: rest ->
            case specKeyTypeChanged (Hash.value child) of
                Just child1 ->
                    case specKeyChildrenChanged rest of
                        Just rest1 ->
                            Just (child1 :: rest1)

                        Nothing ->
                            Just (child1 :: List.map Hash.value rest)

                Nothing ->
                    case specKeyChildrenChanged rest of
                        Just rest1 ->
                            Just (Hash.value child :: rest1)

                        Nothing ->
                            Nothing


{-| Returns the representative of an arrow annotation in the spec key string:
`topWiden` for every ⊤, `LSet xs` for `LPartial xs`, and the annotation itself
otherwise.
-}
specKeyAnno : LambdaSetAnno -> LambdaSetAnno
specKeyAnno anno =
    case anno of
        LTop _ ->
            topWiden

        LPartial members ->
            LSet members

        _ ->
            anno


{-| Returns the layout key of a type as a string: `toComparableMonoType` with
every function arrow written alike, so that two types that differ only in
lambda sets give the same string.
-}
toComparableLayoutType : MonoType -> String
toComparableLayoutType monoType =
    String.concat (toComparableFragments False monoType [])


{-| Returns the pieces of the string `toComparableMonoType` builds for `mt`, put in
front of `tail`. With `annoSensitive` set to `False`, every arrow is written
alike, giving the layout key instead (`toComparableLayoutType`).

Arguments, tuple elements and custom-type arguments are written last first,
and record fields in descending order of name. The recursion is as deep as the
type is nested, and walking along a list of children uses no stack.

-}
toComparableFragments : Bool -> MonoType -> List String -> List String
toComparableFragments annoSensitive mt tail =
    case mt of
        MInt ->
            "I" :: tail

        MFloat ->
            "F" :: tail

        MBool ->
            "B" :: tail

        MChar ->
            "C" :: tail

        MString ->
            "S" :: tail

        MUnit ->
            "U" :: tail

        MVar _ constraint ->
            case constraint of
                CEcoValue ->
                    "V" :: "0" :: "\u{0000}" :: "ecovalue" :: tail

                CNumber ->
                    -- Keyed as MInt: a residual number variable is closed to MInt
                    -- (`resolveNumberType`), so the two make one specialization.
                    "I" :: tail

        MList inner ->
            "L(" :: toComparableFragments annoSensitive (Hash.value inner) (")" :: tail)

        MTuple elementTypes ->
            "T"
                :: String.fromInt (tupleArity elementTypes)
                :: "("
                :: toComparableFragmentsRev annoSensitive (tupleToList elementTypes) (")" :: tail)

        MRecord fields ->
            "R("
                :: Dict.foldl
                    (\name ty acc -> name :: toComparableFragments annoSensitive (Hash.value ty) acc)
                    (")" :: tail)
                    fields

        MCustom canonical name args ->
            let
                (ModuleName.Canonical ( author, project ) modName) =
                    canonical
            in
            "X"
                :: author
                :: "\u{0000}"
                :: project
                :: "\u{0000}"
                :: modName
                :: "\u{0000}"
                :: name
                :: "("
                :: toComparableFragmentsRev annoSensitive args (")" :: tail)

        MFunction anno args ret ->
            let
                annoKey =
                    if annoSensitive then
                        case anno of
                            LTop _ ->
                                "A("

                            LVar n ->
                                "Av" ++ String.fromInt n ++ "("

                            LSet members ->
                                "A[" ++ String.join "," (List.map String.fromInt members) ++ "]("

                            LPartial members ->
                                "A[" ++ String.join "," (List.map String.fromInt members) ++ "]("

                    else
                        "A("
            in
            annoKey
                :: toComparableFragmentsRev annoSensitive
                    args
                    ("->" :: toComparableFragments annoSensitive (Hash.value ret) (")" :: tail))


{-| Returns the pieces for each type in `types`, the last type first, put in front
of `tail`.
-}
toComparableFragmentsRev : Bool -> List (Hashed MonoType) -> List String -> List String
toComparableFragmentsRev annoSensitive types tail =
    case types of
        [] ->
            tail

        ty :: rest ->
            toComparableFragmentsRev annoSensitive rest (toComparableFragments annoSensitive (Hash.value ty) tail)



-- ============================================================================
-- ====== FUNCTION SHAPE HELPERS ======
-- ============================================================================


{-| Returns whether the type is a function type.
-}
isFunctionType : MonoType -> Bool
isFunctionType monoType =
    case monoType of
        MFunction _ _ _ ->
            True

        _ ->
            False


{-| Returns the argument types of a function type's first stage, or `[]` for a type
that is not a function.
-}
stageParamTypes : MonoType -> List MonoType
stageParamTypes monoType =
    case monoType of
        MFunction _ argTypes _ ->
            List.map Hash.value argTypes

        _ ->
            []


{-| Returns what a function type's first stage returns, or the type itself when it
is not a function.

For `MFunction [a, b] (MFunction [c] d)` it is `MFunction [c] d`.

-}
stageReturnType : MonoType -> MonoType
stageReturnType monoType =
    case monoType of
        MFunction _ _ result ->
            Hash.value result

        other ->
            other


{-| Returns the first parameter of a function type and the type of what is left when it is given, or
`Nothing` for a type that is not a function.
-}
afterOneArgument : MonoType -> Maybe ( MonoType, MonoType )
afterOneArgument t =
    case t of
        MFunction anno (first :: others) result ->
            Just
                ( Hash.value first
                , if List.isEmpty others then
                    Hash.value result

                  else
                    mFunction anno (List.map Hash.value others) (Hash.value result)
                )

        _ ->
            Nothing


{-| Returns every argument type of a function type, over all its stages in order,
and the result type left after the last stage.
-}
decomposeFunctionType : MonoType -> ( List MonoType, MonoType )
decomposeFunctionType monoType =
    case monoType of
        MFunction _ argTypes result ->
            let
                ( nestedArgs, finalResult ) =
                    decomposeFunctionType (Hash.value result)
            in
            ( List.map Hash.value argTypes ++ nestedArgs, finalResult )

        other ->
            ( [], other )


{-| Returns the type of what is left of a function of type `monoType` once `k`
arguments are applied, counting parameters across its stages. When the `k`th
argument falls inside a stage, the rest of that stage is kept, with its
annotation, rebuilt with `mFunction` so that its stored hash is that of the
shorter stage. A non-function type, or `k` of 0 or less, is returned unchanged.
-}
peelArgs : Int -> MonoType -> MonoType
peelArgs k monoType =
    if k <= 0 then
        monoType

    else
        case monoType of
            MFunction anno argTypes result ->
                let
                    p =
                        List.length argTypes
                in
                if k >= p then
                    peelArgs (k - p) (Hash.value result)

                else
                    mFunction anno (List.map Hash.value (List.drop k argTypes)) (Hash.value result)

            other ->
                other


{-| How a callee takes its arguments.

`FlattenedExternal` is a callee that takes all of them in one flat call: a
kernel function, a constructor, an effect manager's leaf or a global without
code in the graph.

`StageCurried` is any other callee. It takes its arguments stage by stage.

-}
type CallModel
    = FlattenedExternal
    | StageCurried


{-| How code generation is to make a call, which the optimizer decides.

`CallDirectKnownSegmentation` is a call whose callee's current stage has an arity
read from the code that makes the callee, not only from its type. If the call
supplies more arguments than that, the arities of the later stages are known too.

`CallDirectFlat` is a call of a `FlattenedExternal` callee, with no stages. It
may supply fewer arguments than the callee takes, and is then a partial
application.

`CallGenericApply` is a call through a function parameter of a `MonoTailFunc`, or
through a local whose return type is polymorphic, so that the caller's result
type cannot be trusted. `defaultCallInfo` has this kind too.

`CallSegmentationUnknown` is a call for which the arity is known only from the
callee's type, or which supplies more arguments than the known arity while the
later stages are unknown.

A call of either of these two kinds that ABI cloning has not stamped leaves the
runtime to decide when the closure has all its arguments.

-}
type CallKind
    = CallDirectKnownSegmentation
    | CallDirectFlat
    | CallGenericApply
    | CallSegmentationUnknown


{-| How one `MonoCall` is to be made.

`callModel` and `callKind` are described on `CallModel` and `CallKind`.
`stageArities` is the segmentation of the callee's type, and
`remainingStageArities` the arities of the stages that follow the one this call
starts in; each is empty for a flat call, and the second also when those stages
are not known. `initialRemaining` is the number of arguments the callee value
still takes in its current stage, or 0 for a flat call or when it is not known.
`isSingleStageSaturated` is `True` only when the call supplies exactly that many;
it is `False` for a flat call. `evaluatorReturnType` is the `MonoCall`'s own type
for a flat call. For any other it is worked out from the callee's type and its
known stages, and can differ from the call's own type.

`setArity` is the first-stage arity that every closure the callee value can be
agrees on, for a call whose `callKind` leaves the arity to the runtime. It is
advice: code generation uses it only behind a check at run time.

The other fields but `printType` are what ABI cloning has proved, and are
`Nothing` where it has proved nothing. Code generation trusts them without a
check at run time, so a wrong one calls the wrong code.

`closureKind` and `captureAbi` describe the callee value's closure.
`fastEvaluator` is the one closure the callee value must be, which lets code
generation call that closure's code directly. `fastEvaluatorSpec` is set when
that code is emitted as a specialization's function, not under the closure's own
`LambdaId`, and is that SpecId. It is so for a closure that is the top-level body
of a specialization, and for a callee that is a partial application of a global;
in the second case `fastEvaluator` is a made-up id that no closure has.

`fastPapPrefix` is `Just k` when the callee value is a partial application
holding `k` arguments. Then `captureAbi`'s `captureTypes` lists the captures of
the applied closure followed by its first `k` parameter types, and its
`paramTypes` lists the parameters that remain, so the closure's own capture count
is the length of `captureTypes` minus `k`.

`callbackStamp` is the code that the callback argument, not the callee, can only
be. It is for a call of a kernel function in whose place code generation can emit
code that calls the callback directly.

`printType` is a type whose type-table entry the call passes to a kernel function,
where the argument's own type will not do. For `Debug.log` and `Debug.toString`
it is the printed argument's type from before constructor erasure, set when
erasure changed it. For the `Dynamic` kernel functions `from` and `witnessFor` it
is the argument's type or the witnessed type, and is always set.
`Compiler.IR.Mono.Traverse.mapNodeTypes` does not rewrite it.

-}
type alias CallInfo =
    { callModel : CallModel
    , stageArities : List Int
    , isSingleStageSaturated : Bool
    , initialRemaining : Int
    , remainingStageArities : List Int
    , closureKind : MaybeClosureKind
    , captureAbi : Maybe CaptureABI
    , fastEvaluator : Maybe LambdaId
    , fastEvaluatorSpec : Maybe SpecId
    , fastPapPrefix : Maybe Int
    , callKind : CallKind
    , evaluatorReturnType : MonoType
    , printType : Maybe MonoType
    , setArity : Maybe Int
    , callbackStamp : Maybe CallbackStamp
    }


{-| The code that a function passed as a callback can only be, so that code
generation can call it directly. `CallInfo.callbackStamp` holds one for a kernel
call, and `MonoGraph`'s `listCallbacks` one for a `List` function.

`CallbackLambda` is a closure, by its id, with the types of its captures. The
captures are read out of the closure and passed before the arguments. The SpecId
is set when the closure is the top-level body of that specialization, and its code
is then emitted as that specialization's function.

`CallbackSpec` is a specialization of a global, called with the arguments alone.

`CallbackPap` is a partial application of a global's specialization, with the
types of the arguments already supplied. Those are read out of the closure and
passed first.

-}
type CallbackStamp
    = CallbackLambda LambdaId (Maybe SpecId) (List MonoType)
    | CallbackSpec SpecId
    | CallbackPap SpecId (List MonoType)


{-| A placeholder `CallInfo` for a call made before anything is known about how to
make it: a generic call (`CallGenericApply`) with no stages and nothing from
ABI cloning.
-}
defaultCallInfo : CallInfo
defaultCallInfo =
    { callModel = StageCurried
    , stageArities = []
    , isSingleStageSaturated = False
    , initialRemaining = 0
    , remainingStageArities = []
    , closureKind = Nothing
    , captureAbi = Nothing
    , fastEvaluator = Nothing
    , fastEvaluatorSpec = Nothing
    , fastPapPrefix = Nothing
    , callKind = CallGenericApply
    , evaluatorReturnType = MUnit
    , printType = Nothing
    , setArity = Nothing
    , callbackStamp = Nothing
    }


-- ============================================================================
-- ====== TYPED CLOSURE CALLING (ABI CLONING) ======
-- ============================================================================


{-| The number of a closure kind. ABI cloning gives each lambda-set member it
stamps on a call a kind of its own.
-}
type ClosureKindId
    = ClosureKindId Int


{-| What is known about which closure a value is: `Known` names its kind. It is
used as a `MaybeClosureKind`, where `Nothing` means nothing is known.
-}
type ClosureKind
    = Known ClosureKindId


{-| The closure kind of a value when it is known, and `Nothing` when it is not.
-}
type alias MaybeClosureKind =
    Maybe ClosureKind


{-| How a closure is called: the types of its captured values, the types of its
parameters, and its return type. For a partial application, the arguments
already supplied count as captured values, after the closure's own.
-}
type alias CaptureABI =
    { captureTypes : List MonoType
    , paramTypes : List MonoType
    , returnType : MonoType
    }
