module Compiler.IR.Mono exposing
    ( AnnoCoverage, CallInfo, CallKind(..), CallModel(..), CaptureABI, ClosureInfo
    , ClosureKind(..), ClosureKindId(..), Constraint(..), ContainerKind(..), CtorShape, Decider(..)
    , Global(..), LambdaId(..), LambdaSetAnno(..), LayoutMap, Literal(..), MainInfo(..)
    , MaybeClosureKind, MemberOrigin(..), MonoChoice(..), MonoDef(..), MonoDestructor(..), MonoDtPath(..)
    , MonoExpr(..), MonoGraph(..), MonoNode(..), MonoPath(..), MonoType(..), PortRegistration
    , TupleShape(..), tupleArity, tupleContainerKind, tupleIndexedMap, tupleMap, tupleMap2, tupleMapAccum, tupleMapAccumR, tupleOf, tupleToList
    , SpecId, SpecKey(..), SpecKeyMap, SpecMap, SpecializationRegistry
    , ReprInfo, NullableInfo, NullWord, emptyNullWord, nullWordMaxIndex, TagForm(..), emptyReprInfo
    , annoCoverage, annoCovers, arrowAnnosInOrder, clearLssTables, collectAnnoMembers
    , containsAnyMVar, decomposeFunctionType, peelArgs, defaultCallInfo, dtPathType, emptyAnnoCoverage
    , enrichAnnotations, enrichAnnotationsTopOnly, eqKeyLayout, eqKeySpec, eqLayout, eqModuloTopLabel
    , getMonoPathType, hasTopAnno, hasVarAnno, headAnno, isFunctionType, isTopAnno
    , portCarriesBytes, payloadSchema, flagsSchema
    , joinAnnotationsChanged, joinCollisionCells, layoutHashOf, layoutMapEmpty, layoutMapFoldl, layoutMapGet
    , layoutMapInsert, layoutMapMap, layoutMapMember, layoutMapValues, layoutMapSize, layoutMapIsEmpty
    , LayoutSet, layoutSetEmpty, layoutSetInsert, layoutSetMember, layoutSetFromList, layoutSetUnion, layoutSetSize
    , hashChild, mCustom, mFunction
    , mList, mRecord, mTuple, monoTypeToDebugString, nodeType, overlayAnnotations
    , recoverStoredSets, resolveNumberType, resultTypeOf, shallowLayoutKey, singletonHeadMember
    , specHashOf, specKeyMapEmpty, specKeyMapGet, specKeyMapInsert, specKeyMapIsEmpty, specKeyMapToList, specKeyType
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

{-| The native back end compiles a program in which every definition the
program uses appears once for each type it is used at, and every value has a
type that fixes its runtime representation. This module defines that program,
the monomorphized IR, and the types it is written in.

A _specialization_ is one definition at one type. A monomorphizer, either
`Compiler.Monomorphize.Subst.Monomorphize` (the substitution engine) or
`Compiler.Monomorphize.Solver.Monomorphize` (the solver engine), numbers each one with a
`SpecId`, records it in the `SpecializationRegistry` under its `SpecKey`, and
stores its code as a `MonoNode` in the `MonoGraph`, at the SpecId's index of
the node array. Expressions (`MonoExpr`) refer to other specializations by
SpecId.

A `MonoType` is the type of a value at run time. It is specialized to the
types the program uses, but it is not always free of type variables. An
`MVar _ CEcoValue` is a variable whose value is always boxed, and it may reach
code generation. An `MVar _ CNumber` is a `number` variable that is not yet
decided. It must not reach code generation: `Compiler.Monomorphize.Prune`
closes each one to `MInt` with `resolveNumberType`.

Most of the file serves three ideas.

The first is keying. Many tables are keyed by `MonoType`, and building a
comparable string from a large type at every lookup is costly. Every composite
`MonoType` (a list, tuple, record, custom type or function) therefore carries a
_packed hash_ in its first field: two hashes, each in `[0, 2^26)`, packed as
layout hash times 2^26 plus spec hash. They are computed from the children's
hashes when the type is built, so a composite must be built with `mList`,
`mTuple`, `mRecord`, `mCustom` or `mFunction`. The constructors are exposed,
so nothing prevents a hand-built `MList 0 t`, which carries a wrong hash, is
not `==` to the same type built properly, and can be missed by every map keyed
by a `MonoType`. There are two keys on `MonoType`. The
_spec key_ (`eqKeySpec`, `specHashOf`, `toComparableMonoType`, and the
`SpecMap` and `SpecKeyMap` maps) tells arrows apart by their lambda sets. The
_layout key_ (`eqKeyLayout`, `layoutHashOf`, and the `LayoutMap` maps)
ignores lambda sets. Both keys treat `MVar _ CNumber` as `MInt`, treat every
`MVar _ CEcoValue` alike whatever its id, and ignore a ⊤'s provenance code.
Types with equal keys have equal hashes, but not the other way round, so every
hash hit is confirmed with the key equality. `==` is finer than either key. The
maps key a `Kv` by a projection of the type (`specKeyOf`, `layoutKeyOf`), a
type normalized so that `==` on projections is exactly the key equality.

The second is lambda sets. Every arrow of a function type carries a
`LambdaSetAnno` saying which function values can flow through it, so that a
call through an arrow known to carry one function can be made directly. The
annotations form a lattice, described on `LambdaSetAnno`; this module has its
join (`unionAnno`, `joinAnnotations`, `joinAnnotationsChanged`), its widening
to ⊤ (`widenSets`), merges that copy annotations from one type onto another of
the same shape (`overlayAnnotations`, `enrichAnnotations`,
`recoverStoredSets`), and helpers that count annotations for reports.

The third is function staging. A curried function type is a chain of
`MFunction`s, each taking one or more arguments. A _segmentation_ lists how
many arguments each stage takes, so `\a b -> \c -> e` has segmentation
`[2, 1]`. The helpers near the end of the file read and rebuild
segmentations, and `CallInfo` records on each `MonoCall` how the call is to be
made.


# Types

@docs AnnoCoverage, CallInfo, CallKind, CallModel, CaptureABI, ClosureInfo
@docs ClosureKind, ClosureKindId, Constraint, ContainerKind, CtorShape, Decider
@docs Global, LambdaId, LambdaSetAnno, LayoutMap, Literal, MainInfo
@docs MaybeClosureKind, MemberOrigin, MonoChoice, MonoDef, MonoDestructor, MonoDtPath
@docs MonoExpr, MonoGraph, MonoNode, MonoPath, MonoType, PortRegistration
@docs TupleShape, tupleArity, tupleContainerKind, tupleIndexedMap, tupleMap, tupleMap2, tupleMapAccum, tupleMapAccumR, tupleOf, tupleToList
@docs SpecId, SpecKey, SpecKeyMap, SpecMap, SpecializationRegistry
@docs ReprInfo, NullableInfo, NullWord, emptyNullWord, nullWordMaxIndex, TagForm, emptyReprInfo


# Functions

@docs annoCoverage, annoCovers, arrowAnnosInOrder, clearLssTables, collectAnnoMembers
@docs containsAnyMVar, decomposeFunctionType, peelArgs, defaultCallInfo, dtPathType, emptyAnnoCoverage
@docs enrichAnnotations, enrichAnnotationsTopOnly, eqKeyLayout, eqKeySpec, eqLayout, eqModuloTopLabel
@docs getMonoPathType, hasTopAnno, hasVarAnno, headAnno, isFunctionType, isTopAnno
@docs portCarriesBytes, payloadSchema, flagsSchema
@docs joinAnnotationsChanged, joinCollisionCells, layoutHashOf, layoutMapEmpty, layoutMapFoldl, layoutMapGet
@docs layoutMapInsert, layoutMapMap, layoutMapMember, layoutMapValues, layoutMapSize, layoutMapIsEmpty
@docs LayoutSet, layoutSetEmpty, layoutSetInsert, layoutSetMember, layoutSetFromList, layoutSetUnion, layoutSetSize
@docs hashChild, mCustom, mFunction
@docs mList, mRecord, mTuple, monoTypeToDebugString, nodeType, overlayAnnotations
@docs recoverStoredSets, resolveNumberType, resultTypeOf, shallowLayoutKey, singletonHeadMember
@docs specHashOf, specKeyMapEmpty, specKeyMapGet, specKeyMapInsert, specKeyMapIsEmpty, specKeyMapToList, specKeyType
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
import Data.BitSet as BitSet exposing (BitSet)
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash exposing (Hashed)
import Kv exposing (Kv)



-- ============================================================================
-- ====== MONOMORPHIC TYPES ======
-- ============================================================================


{-| The type of a value at run time, after monomorphization.

`MInt`, `MFloat`, `MBool`, `MChar`, `MString` and `MUnit` are the built-in
types of those names.

`MList`, `MTuple`, `MRecord`, `MCustom` and `MFunction` are the composite
types. The `Int` each carries first is its packed hash, described in the
module docstring, and is correct only in a type built with the matching smart
constructor (`mList`, `mTuple`, `mRecord`, `mCustom`, `mFunction`).

Every child type of a composite is held as a `Hashed MonoType` (built with
`hashChild`), so that hashing a node, as a `Kv` key does, reads each child's
stored hash instead of walking it, and costs only the node's own fields. The
smart constructors take plain children and wrap them; code that reads a child
unwraps it with `Hash.value`.

`MTuple` carries its two or three element types in order. `MRecord` carries its field types
by name; it says nothing about the order or layout of the fields at run time,
which code generation decides. `MCustom` carries the type's home module, its
name and its type arguments.

`MFunction` is one stage of a function: it takes all of its argument types at
once and returns its result type, which may be another `MFunction`. Its
`LambdaSetAnno` says which function values can flow through this arrow.
Monomorphization gives each source arrow one argument, so `a -> b -> c` is
`MFunction _ _ [ a ] (MFunction _ _ [ b ] c)`; later passes may regroup the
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
    | MList Int (Hashed MonoType)
    | MTuple Int (TupleShape (Hashed MonoType))
    | MRecord Int (Dict Name (Hashed MonoType))
    | MCustom Int ModuleName.Canonical Name (List (Hashed MonoType))
    | MFunction Int LambdaSetAnno (List (Hashed MonoType)) (Hashed MonoType)
    | MVar MVarId Constraint


{-| What an open type variable in a `MonoType` may stand for, which decides
whether it may reach code generation.

`CEcoValue` marks a variable not known to be a number. Its value is always
boxed, so its type does not change the layout of anything that holds it, and
it may reach code generation, which treats it as a boxed value. A variable
constrained to `comparable`, `appendable` or `compappend` is also
`CEcoValue`.

`CNumber` marks a `number` variable that has not yet been decided between
`Int` and `Float`. It must not reach code generation.
`Compiler.Monomorphize.Prune` closes every one it finds to `MInt` with
`resolveNumberType`, along with any `CEcoValue` variable that was found to be
a number after it was stamped, and crashes if one survives. Nothing during
specialization defaults it.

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


{-| Applies `f` to each element from first to last, threading `acc` through.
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


{-| Applies `f` to each element from last to first, threading `acc` through.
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


{-| The bound of each of the two hashes a composite `MonoType` carries, 2^26.
Both hashes are in `[0, hashBase)`, so two of them pack into one number below
2^52, which a JavaScript number and a 64-bit integer both hold exactly.
-}
hashBase : Int
hashBase =
    67108864


{-| Packs a layout hash and a spec hash into the one number a composite
`MonoType` carries: `layoutH * hashBase + specH`. Both must be in
`[0, hashBase)` for `layoutHashOf` and `specHashOf` to recover them.
-}
packHashes : Int -> Int -> Int
packHashes layoutH specH =
    layoutH * hashBase + specH


{-| Returns hash `h` with `x` mixed into it, in `[0, hashBase)`. `x` may be any
`Int`, including a negative one.
-}
mixHash : Int -> Int -> Int
mixHash h x =
    modBy hashBase (h * 33 + modBy hashBase x + 7)


{-| Returns the layout hash of a type: the hash of its layout key, which
ignores lambda sets. Types equal under `eqKeyLayout` have equal layout hashes.

For a composite type it is the upper half of the packed hash; for any other
type it is a small number standing for the leaf, as `leafKeyTag` gives.

-}
layoutHashOf : MonoType -> Int
layoutHashOf mt =
    case mt of
        MList h _ ->
            h // hashBase

        MTuple h _ ->
            h // hashBase

        MRecord h _ ->
            h // hashBase

        MCustom h _ _ _ ->
            h // hashBase

        MFunction h _ _ _ ->
            h // hashBase

        _ ->
            leafKeyTag mt


{-| Returns the spec hash of a type: the hash of its spec key, which tells
arrows apart by their lambda sets. Types equal under `eqKeySpec` have equal
spec hashes.

For a composite type it is the lower half of the packed hash; for any other
type it is the same leaf number `layoutHashOf` gives.

-}
specHashOf : MonoType -> Int
specHashOf mt =
    case mt of
        MList h _ ->
            modBy hashBase h

        MTuple h _ ->
            modBy hashBase h

        MRecord h _ ->
            modBy hashBase h

        MCustom h _ _ _ ->
            modBy hashBase h

        MFunction h _ _ _ ->
            modBy hashBase h

        _ ->
            leafKeyTag mt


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


{-| Returns the hash of an arrow's annotation, which `mFunction` mixes into
the spec hash.

It must never separate two annotations that the spec key treats as one
(`toComparableFragments`, `annoKeyEq`). If it did, two types with one spec
key would have different spec hashes, breaking what `specHashOf` promises; a
table that bucketed on it would hold two entries for one key. Nothing in the
types catches this. Merging two annotations that the key separates costs only a
bucket collision. (The spec-keyed maps here do not bucket on it: they key a
`Kv` by `specKeyOf`, whose `==` is exact.)

So every ⊤ hashes alike, whatever its provenance code; `LVar n` hashes by `n`,
not as ⊤; and `LPartial xs` hashes as `LSet xs`.

-}
annoHash : LambdaSetAnno -> Int
annoHash anno =
    case anno of
        LTop _ ->
            3

        LVar n ->
            mixHash 17 n

        LSet members ->
            List.foldl (\m h -> mixHash h m) 5 members

        LPartial members ->
            List.foldl (\m h -> mixHash h m) 5 members


{-| Wraps a child type for a composite node, as `Hash.hashed`. Each of the
six nullary leaves is wrapped once, in a top-level constant, so wrapping one
allocates nothing.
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


hashedMInt : Hashed MonoType
hashedMInt =
    Hash.hashed MInt


hashedMFloat : Hashed MonoType
hashedMFloat =
    Hash.hashed MFloat


hashedMBool : Hashed MonoType
hashedMBool =
    Hash.hashed MBool


hashedMChar : Hashed MonoType
hashedMChar =
    Hash.hashed MChar


hashedMString : Hashed MonoType
hashedMString =
    Hash.hashed MString


hashedMUnit : Hashed MonoType
hashedMUnit =
    Hash.hashed MUnit


{-| Builds the list type of `inner`, with its packed hash.
-}
mList : MonoType -> MonoType
mList inner =
    Hash.value
        (Hash.hashed
            (MList
                (packHashes (mixHash 11 (layoutHashOf inner)) (mixHash 11 (specHashOf inner)))
                (hashChild inner)
            )
        )


{-| Builds the tuple type of `elementTypes`, with its packed hash.
-}
mTuple : TupleShape MonoType -> MonoType
mTuple shape =
    let
        elementTypes =
            tupleToList shape

        seed =
            mixHash 12 (tupleArity shape)
    in
    Hash.value
        (Hash.hashed
            (MTuple
                (packHashes
                    (List.foldl (\t h -> mixHash h (layoutHashOf t)) seed elementTypes)
                    (List.foldl (\t h -> mixHash h (specHashOf t)) seed elementTypes)
                )
                (tupleMap hashChild shape)
            )
        )


{-| Builds the record type with `fields`, with its packed hash. Only the
length of each field name enters the hash; the key equalities compare the
names themselves.
-}
mRecord : Dict Name MonoType -> MonoType
mRecord fields =
    let
        seed =
            mixHash 13 (Dict.size fields)

        fold hashOf =
            Dict.foldl
                (\name t h -> mixHash (mixHash h (String.length name)) (hashOf t))
                seed
                fields
    in
    Hash.value
        (Hash.hashed
            (MRecord (packHashes (fold layoutHashOf) (fold specHashOf)) (Dict.map (\_ t -> hashChild t) fields))
        )


{-| Builds the custom type `name` from module `canonical`, applied to `args`,
with its packed hash.

Only the lengths of the author, project, module and type names enter the hash,
so that building a type never walks a string. Two types whose names have the
same lengths share a bucket, and the key equalities, which compare the names,
tell them apart.

-}
mCustom : ModuleName.Canonical -> Name -> List MonoType -> MonoType
mCustom canonical name args =
    let
        (ModuleName.Canonical ( author, project ) modName) =
            canonical

        seed =
            mixHash
                (mixHash
                    (mixHash (mixHash (mixHash 14 (String.length name)) (String.length modName))
                        (String.length project)
                    )
                    (String.length author)
                )
                (List.length args)
    in
    Hash.value
        (Hash.hashed
            (MCustom
                (packHashes
                    (List.foldl (\t h -> mixHash h (layoutHashOf t)) seed args)
                    (List.foldl (\t h -> mixHash h (specHashOf t)) seed args)
                )
                canonical
                name
                (List.map hashChild args)
            )
        )


{-| Builds the function stage that takes `args` and returns `ret`, with lambda
set `anno` on its arrow, and with its packed hash. `anno` enters the spec hash
only, so two arrows that differ only in their lambda sets have the same layout
hash.
-}
mFunction : LambdaSetAnno -> List MonoType -> MonoType -> MonoType
mFunction anno args ret =
    let
        arity =
            mixHash 15 (List.length args)

        layoutSeed =
            mixHash arity (layoutHashOf ret)

        specSeed =
            mixHash (mixHash arity (specHashOf ret)) (annoHash anno)
    in
    Hash.value
        (Hash.hashed
            (MFunction
                (packHashes
                    (List.foldl (\t h -> mixHash h (layoutHashOf t)) layoutSeed args)
                    (List.foldl (\t h -> mixHash h (specHashOf t)) specSeed args)
                )
                anno
                (List.map hashChild args)
                (hashChild ret)
            )
        )


{-| Returns whether two types have the same spec key, the key that tells arrows
apart by their lambda sets. It builds nothing and stops at the first
difference. The spec-keyed maps do not call it: they compare `specKeyOf`
projections with `==`, which agrees with it exactly.

It is meant to agree with comparing `toComparableMonoType` strings, and it
does except in two cases. An `LPartial` arrow in a pair of types that are not
`==` matches neither an equal `LPartial` nor the `LSet` with the same members,
because `annoKeyEq` has no `LPartial` case, although the string and the hash
treat all three alike. And two different record types can share a string,
because the string runs field names and field types together (`{ bIaUb : Int }`
and `{ b : Int, bIa : () }` both give `R(bIaUbI)`); `eqKeySpec` tells them
apart.

-}
eqKeySpec : MonoType -> MonoType -> Bool
eqKeySpec a b =
    identicalOr True a b


{-| Returns whether two types have the same layout key, the key that ignores
lambda sets. The layout-keyed maps do not call it: they compare `layoutKeyOf`
projections with `==`, which agrees with it exactly.

`eqLayout` also ignores lambda sets but is finer than this: it compares leaves
with `==`, so it tells apart `MVar` ids, and `MVar _ CNumber` from `MInt`,
which the key treats as one.

-}
eqKeyLayout : MonoType -> MonoType -> Bool
eqKeyLayout a b =
    -- Equal layout keys have equal layout hashes, which a composite carries: most differing pairs
    -- are told apart here, without `==` or the walk.
    layoutHashOf a == layoutHashOf b && identicalOr False a b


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
        ( MList _ xa, MList _ xb ) ->
            eqKeyWith annoSensitive (Hash.value xa) (Hash.value xb)

        ( MTuple _ xsa, MTuple _ xsb ) ->
            eqKeyList annoSensitive (tupleToList xsa) (tupleToList xsb)

        ( MRecord _ fieldsA, MRecord _ fieldsB ) ->
            eqFieldsBy (eqKeyWith annoSensitive) fieldsA fieldsB

        ( MCustom _ homeA nameA argsA, MCustom _ homeB nameB argsB ) ->
            nameA == nameB && homeA == homeB && eqKeyList annoSensitive argsA argsB

        ( MFunction _ annoA argsA retA, MFunction _ annoB argsB retB ) ->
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

It is meant to decide exactly what `toComparableFragments` and `annoHash`
decide, but it has no `LPartial` case: it returns `False` for any pair that
includes an `LPartial`, even `LPartial xs` against itself or against `LSet xs`,
which the string key and the hash treat as equal.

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

It is opaque, and so are `SpecMap` and `SpecKeyMap`: each is built and read only
with its own family of functions (`layoutMap*` here), so a layout-keyed map
cannot be read with the spec key by mistake. Under the hood each is a
`KeyedTable`: a `Kv` keyed by the `Hashed` projection of the key type,
`layoutKeyOf` here, which is `==` for two types exactly when `eqKeyLayout`
holds between them.

-}
type LayoutMap v
    = LayoutMap (KeyedTable (Hashed MonoType) MonoType v)


{-| A table keyed by `MonoType` under the spec key, which tells arrows apart by
their lambda sets, as `toComparableMonoType` does. Build and read it with the
`specMap*` functions; it is a `KeyedTable` keyed by `specKeyOf`, which is `==`
for two types exactly when `eqKeySpec` holds between them.
-}
type SpecMap v
    = SpecMap (KeyedTable (Hashed MonoType) MonoType v)


{-| The store under the three `MonoType`-keyed maps: a `Kv` keyed by a
projection `pk` of each key, whose `==` is the map's key equality, holding for
each entry the key it was first inserted with (`k`), its value, and a sequence
number.

The `Int` is the next sequence number. Every insert takes one, and an insert
that replaces the value of a key already present keeps the entry's own number
and stored key, so sorting the entries on their numbers gives insertion order,
a key removed and inserted again counting as new. A `Kv` iterates in hash
order, so every iteration sorts.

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


{-| The number of entries.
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
    Kv.foldl (\_ entry acc -> entry :: acc) [] kv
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
and every `MVar _ CEcoValue` given the id `firstMVarId`, rebuilt with the smart
constructors. Two types have `==` layout keys exactly when `eqKeyLayout` holds
between them. A type that is already its own key is returned as it is, which
allocates nothing.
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
`MInt` and every `MVar _ CEcoValue` given the id `firstMVarId`, rebuilt with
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
                    if id == TypeIds.firstMVarId then
                        KeySame

                    else
                        KeyChanged (MVar TypeIds.firstMVarId CEcoValue)

        MList _ x ->
            case normKey annoSensitive (Hash.value x) of
                KeyChanged inner ->
                    KeyChanged (mList inner)

                other ->
                    other

        MTuple _ shape ->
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

        MRecord _ fields ->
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

        MCustom _ home name args ->
            let
                results =
                    List.map (\x -> normKey annoSensitive (Hash.value x)) args
            in
            fromNormRank (normRankList results 0)
                (\() -> mCustom home name (List.map2 keyOr args results))

        MFunction _ anno args ret ->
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


{-| The highest of `acc` and the ranks of `results`.
-}
normRankList : List KeyNorm -> Int -> Int
normRankList results acc =
    List.foldl (\r m -> max (normRank r) m) acc results


{-| The `KeyNorm` of a node of rank `rank`, calling `rebuild` only for rank 1.
-}
fromNormRank : Int -> (() -> MonoType) -> KeyNorm
fromNormRank rank rebuild =
    if rank == 0 then
        KeySame

    else if rank == 1 then
        KeyChanged (rebuild ())

    else
        KeyPartial


{-| The key of child `x` given its `KeyNorm`: the changed type, or the child
itself.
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


{-| Folds `step` over the entries of a layout-keyed map, in insertion order, a
key removed and inserted again counting as new.
-}
layoutMapFoldl : (MonoType -> v -> b -> b) -> b -> LayoutMap v -> b
layoutMapFoldl step init (LayoutMap m) =
    tableFoldl step init m


{-| Returns the map with each value replaced by `f` of its key and value.
-}
layoutMapMap : (MonoType -> a -> b) -> LayoutMap a -> LayoutMap b
layoutMapMap f (LayoutMap m) =
    LayoutMap (tableMap f m)


{-| Returns the values of a layout-keyed map, in insertion order, a key
removed and inserted again counting as new.
-}
layoutMapValues : LayoutMap v -> List v
layoutMapValues (LayoutMap m) =
    tableValues m


{-| The number of entries of a layout-keyed map.
-}
layoutMapSize : LayoutMap v -> Int
layoutMapSize (LayoutMap m) =
    tableSize m


{-| Returns whether a layout-keyed map has no entries.
-}
layoutMapIsEmpty : LayoutMap v -> Bool
layoutMapIsEmpty (LayoutMap m) =
    tableIsEmpty m


{-| A set of types under the layout key: a `LayoutMap` with nothing stored.
Membership costs a projection of the type to its layout key (`layoutKeyOf`,
which allocates only for a type that is not its own key) and a `Kv` lookup,
where a `Set String` of `toComparableLayoutType` keys builds the whole key
string each time.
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


{-| The set of the types of a list.
-}
layoutSetFromList : List MonoType -> LayoutSet
layoutSetFromList ts =
    List.foldl layoutSetInsert layoutSetEmpty ts


{-| The types of either set; the second set's types are added to the first.
-}
layoutSetUnion : LayoutSet -> LayoutSet -> LayoutSet
layoutSetUnion a b =
    layoutMapFoldl (\t () acc -> layoutSetInsert t acc) a b


{-| The number of types in the set.
-}
layoutSetSize : LayoutSet -> Int
layoutSetSize =
    layoutMapSize


{-| A table keyed by `SpecKey`. Two keys are the same entry when their globals are
`==` and their types have the same spec key, so two arrows that differ only in
their lambda sets give different entries. It is opaque, built and read with the
`specKeyMap*` functions only. It is a `KeyedTable` keyed by the global paired
with `specKeyOf` of the type, which is `==` exactly when the globals are `==`
and `eqKeySpec` holds between the types.
-}
type SpecKeyMap v
    = SpecKeyMap (KeyedTable ( Global, Hashed MonoType ) SpecKey v)


{-| Returns the projected key of a `SpecKey`: its global and the spec key of
its type.
-}
specKeyKey : SpecKey -> ( Global, Hashed MonoType )
specKeyKey (SpecKey global monoType) =
    ( global, specKeyOf monoType )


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

Test hook: no production code builds output from it.
`MonoGraphIntegrity` checks the registry through it.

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
why. The code is for counting only: the spec key, `annoHash`, `annoKeyEq`,
`annoCovers` and `eqModuloTopLabel` all ignore it, though `==` does not.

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
No join (`unionAnno`, `joinAnnotations`) and no `enrichAnnotations` merge turns
an `LPartial` back into an `LSet`; `overlayAnnotations` replaces it with
whatever the source holds. `singletonHeadMember` never treats one as a single
known function. The spec key and `annoHash` treat `LPartial xs` as `LSet xs`;
`annoKeyEq` does not (see `eqKeySpec`).

-}
type LambdaSetAnno
    = LTop Int
    | LVar Int
    | LSet (List Int)
    | LPartial (List Int)


{-| The ⊤ provenance code 0, labelled `poison`.

Each `tk*` constant is one provenance code, and `topKindLabel` gives the label
reports print for it. Where two ⊤s are joined, `unionAnno` keeps the lower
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
⊤ and every set variable this code, `headAnno` returns it for a type that is
not a function, and `topOfKind` reads any code it does not know as this one.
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


{-| The ⊤ with provenance code `tkPoison`. Each `top*` constant is the ⊤ with the
matching `tk*` code, built once so that writing a ⊤ need not build a new one.
-}
topPoison : LambdaSetAnno
topPoison =
    LTop 0


{-| The ⊤ with provenance code `tkConflict`.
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


{-| The ⊤ with provenance code `tkAbi`.
-}
topAbi : LambdaSetAnno
topAbi =
    LTop 4


{-| The ⊤ with provenance code `tkDeclZonk`.
-}
topDeclZonk : LambdaSetAnno
topDeclZonk =
    LTop 5


{-| The ⊤ with provenance code `tkDeclStoreC`.
-}
topDeclStoreC : LambdaSetAnno
topDeclStoreC =
    LTop 6


{-| The ⊤ with provenance code `tkDeclStoreS`.
-}
topDeclStoreS : LambdaSetAnno
topDeclStoreS =
    LTop 7


{-| The ⊤ with provenance code `tkDeclOther`.
-}
topDeclOther : LambdaSetAnno
topDeclOther =
    LTop 8


{-| The ⊤ with provenance code `tkSynth`.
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
counted twice. The count stops as soon as it passes `limit`, so a large type
costs no more than `limit` steps.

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
            MFunction _ _ args result ->
                typeNodesGoList args (typeNodesGo (Hash.value result) (budget - 1))

            MList _ inner ->
                typeNodesGo (Hash.value inner) (budget - 1)

            MTuple _ elems ->
                typeNodesGoList (tupleToList elems) (budget - 1)

            MRecord _ fields ->
                Dict.foldl (\_ t b -> typeNodesGoStep (Hash.value t) b) (budget - 1) fields

            MCustom _ _ _ args ->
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

Two types give equal lists exactly when their arrows, met in this order, carry
equal annotations, which is what a capture signature compares
(`Compiler.Monomorphize.Solver.Engine.renderCaptureSig`).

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
        MFunction _ anno args result ->
            arrowAnnosGo (Hash.value result) (List.foldl (\t a -> arrowAnnosGo (Hash.value t) a) (anno :: acc) args)

        MList _ inner ->
            arrowAnnosGo (Hash.value inner) acc

        MTuple _ elems ->
            List.foldl (\t a -> arrowAnnosGo (Hash.value t) a) acc (tupleToList elems)

        MRecord _ fields ->
            Dict.foldl (\_ t a -> arrowAnnosGo (Hash.value t) a) acc fields

        MCustom _ _ _ args ->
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
        MFunction _ anno args result ->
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

        MList _ inner ->
            collectAnnoGo (Hash.value inner) acc

        MTuple _ elems ->
            List.foldl (\t a -> collectAnnoGo (Hash.value t) a) acc (tupleToList elems)

        MRecord _ fields ->
            Dict.foldl (\_ t a -> collectAnnoGo (Hash.value t) a) acc fields

        MCustom _ _ _ args ->
            List.foldl (\t a -> collectAnnoGo (Hash.value t) a) acc args

        _ ->
            acc


{-| Counts of a program's arrow annotations, by what they say about the lambda
set: `k1` one-member `LSet`s, `kN` larger `LSet`s, `var` set variables, `top`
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
at the same position in `annoSource`, so that a set known on either side is
kept. The structure comes from `structural`, and where the two types differ in
shape (a different constructor, number of arguments, field names or custom
type), that part of `structural` is kept as it is.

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

Unlike `unionAnno`, a ⊤ does not absorb a set here, and a set does not become
an `LPartial` by meeting a set variable.

-}
enrichAnnotations : MonoType -> MonoType -> MonoType
enrichAnnotations =
    enrichAnnotationsWith enrichAnno


{-| Returns what `enrichAnnotations` returns, except that an `LVar` in `structural`
is kept whatever `annoSource` holds there. Members are therefore written only
onto an arrow that already had a set, an `LPartial` or ⊤, never onto an `LVar`.
-}
enrichAnnotationsTopOnly : MonoType -> MonoType -> MonoType
enrichAnnotationsTopOnly =
    enrichAnnotationsWith
        (\a b ->
            case a of
                LVar _ ->
                    a

                _ ->
                    enrichAnno a b
        )


{-| Returns `structural` with each arrow's annotation replaced by `merge` of it and
the annotation at the same position in `annoSource`, walking the two types
together. Where their shapes differ, that part of `structural` is kept as it
is.
-}
enrichAnnotationsWith : (LambdaSetAnno -> LambdaSetAnno -> LambdaSetAnno) -> MonoType -> MonoType -> MonoType
enrichAnnotationsWith merge structural annoSource =
    case ( structural, annoSource ) of
        ( MFunction _ annoA argsA retA, MFunction _ annoB argsB retB ) ->
            if List.length argsA == List.length argsB then
                mFunction (merge annoA annoB)
                    (List.map2 (\a b -> enrichAnnotationsWith merge (Hash.value a) (Hash.value b)) argsA argsB)
                    (enrichAnnotationsWith merge (Hash.value retA) (Hash.value retB))

            else
                structural

        ( MList _ xa, MList _ xb ) ->
            mList (enrichAnnotationsWith merge (Hash.value xa) (Hash.value xb))

        ( MTuple _ xsa, MTuple _ xsb ) ->
            case tupleMap2 (\a b -> enrichAnnotationsWith merge (Hash.value a) (Hash.value b)) xsa xsb of
                Just xs ->
                    mTuple xs

                Nothing ->
                    structural

        ( MRecord _ fieldsA, MRecord _ fieldsB ) ->
            if sameFieldKeys fieldsA fieldsB then
                mRecord (Dict.map (\k ta -> enrichAnnotationsWith merge (Hash.value ta) (Hash.value (Maybe.withDefault ta (Dict.get k fieldsB)))) fieldsA)

            else
                structural

        ( MCustom _ homeA nameA argsA, MCustom _ homeB nameB argsB ) ->
            if homeA == homeB && nameA == nameB && List.length argsA == List.length argsB then
                mCustom homeA nameA (List.map2 (\a b -> enrichAnnotationsWith merge (Hash.value a) (Hash.value b)) argsA argsB)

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


{-| Returns whether any arrow in the type carries an `LVar` or an `LPartial`: an
annotation that leaves room for functions not yet recorded.
-}
hasVarAnno : MonoType -> Bool
hasVarAnno monoType =
    case monoType of
        MFunction _ anno args result ->
            (case anno of
                LVar _ ->
                    True

                LPartial _ ->
                    True

                _ ->
                    False
            )
                || hasVarAnno (Hash.value result)
                || List.any (\t -> hasVarAnno (Hash.value t)) args

        MList _ inner ->
            hasVarAnno (Hash.value inner)

        MTuple _ elems ->
            List.any (\t -> hasVarAnno (Hash.value t)) (tupleToList elems)

        MRecord _ fields ->
            Dict.foldl (\_ t a -> a || hasVarAnno (Hash.value t)) False fields

        MCustom _ _ _ args ->
            List.any (\t -> hasVarAnno (Hash.value t)) args

        _ ->
            False


{-| Returns whether any arrow in the type carries ⊤.
-}
hasTopAnno : MonoType -> Bool
hasTopAnno monoType =
    case monoType of
        MFunction _ anno args result ->
            isTopAnno anno || hasTopAnno (Hash.value result) || List.any (\t -> hasTopAnno (Hash.value t)) args

        MList _ inner ->
            hasTopAnno (Hash.value inner)

        MTuple _ elems ->
            List.any (\t -> hasTopAnno (Hash.value t)) (tupleToList elems)

        MRecord _ fields ->
            Dict.foldl (\_ t a -> a || hasTopAnno (Hash.value t)) False fields

        MCustom _ _ _ args ->
            List.any (\t -> hasTopAnno (Hash.value t)) args

        _ ->
            False


{-| Returns `joined` with each ⊤ annotation replaced by the `LSet` at the same
position in `stored`, together with the number of annotations replaced. Every
other annotation and all structure come from `joined`.

The two types are walked together. Where they differ in constructor, the part
of `joined` is kept, but custom types are not compared by name, so two
different custom types have their arguments paired. Record fields missing from
`stored` are kept. Lists of
arguments, tuple elements and custom-type arguments are paired by position
without comparing lengths, so where `stored` has fewer, the extra ones of
`joined` are dropped from the result. Nothing here checks that a set in
`stored` is right for `joined`; that is for the caller to know.

-}
recoverStoredSets : MonoType -> MonoType -> ( MonoType, Int )
recoverStoredSets joined stored =
    case ( joined, stored ) of
        ( MFunction _ annoJ argsJ resJ, MFunction _ annoS argsS resS ) ->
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

        ( MList _ xj, MList _ xs ) ->
            let
                ( x1, n ) =
                    recoverStoredSets (Hash.value xj) (Hash.value xs)
            in
            ( mList x1, n )

        ( MTuple _ xsJ, MTuple _ xsS ) ->
            case tupleMap2 (\a b -> recoverStoredSets (Hash.value a) (Hash.value b)) xsJ xsS of
                Just results ->
                    ( mTuple (tupleMap Tuple.first results)
                    , List.sum (List.map Tuple.second (tupleToList results))
                    )

                Nothing ->
                    ( joined, 0 )

        ( MRecord _ fj, MRecord _ fs ) ->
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

        ( MCustom _ home name xsJ, MCustom _ _ _ xsS ) ->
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
                ( MFunction _ annoA argsA resA, MFunction _ annoB argsB resB ) ->
                    let
                        acc1 =
                            cellOf (posName depth nested) annoA annoB ++ acc

                        accArgs =
                            List.foldl (\( x, y ) accX -> go 0 True (Hash.value x) (Hash.value y) accX)
                                acc1
                                (List.map2 Tuple.pair argsA argsB)
                    in
                    go (depth + 1) nested (Hash.value resA) (Hash.value resB) accArgs

                ( MList _ xa, MList _ xb ) ->
                    go 0 True (Hash.value xa) (Hash.value xb) acc

                ( MTuple _ xsA, MTuple _ xsB ) ->
                    List.foldl (\( x, y ) accX -> go 0 True (Hash.value x) (Hash.value y) accX) acc (List.map2 Tuple.pair (tupleToList xsA) (tupleToList xsB))

                ( MRecord _ fa, MRecord _ fb ) ->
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

                ( MCustom _ _ _ xsA, MCustom _ _ _ xsB ) ->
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
        MFunction _ anno args result ->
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

        MList _ inner ->
            annoCoverage (Hash.value inner) acc

        MTuple _ elems ->
            List.foldl (\t a -> annoCoverage (Hash.value t) a) acc (tupleToList elems)

        MRecord _ fields ->
            Dict.foldl (\_ t a -> annoCoverage (Hash.value t) a) acc fields

        MCustom _ _ _ args ->
            List.foldl (\t a -> annoCoverage (Hash.value t) a) acc args

        _ ->
            acc


{-| Returns whether two types are `==` once every `LVar` and every ⊤ is taken to
be the same annotation, whatever its number or provenance code.

This is looser than the spec key, which tells `LVar` apart from ⊤ and one
`LVar` from another, and it is meant for asking whether anything changed.
`LSet` and `LPartial` annotations, and every leaf, still compare with `==`, so
`MVar` ids count.

`a == b` is tried first. The types are only rebuilt with `normalizeTopLabels`
when one of them has an annotation it would change, as `hasUnknownAnno`
reports.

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
        MFunction _ anno args result ->
            isVarAnno anno
                || List.any (\t -> hasUnknownAnno (Hash.value t)) args
                || hasUnknownAnno (Hash.value result)

        MList _ inner ->
            hasUnknownAnno (Hash.value inner)

        MTuple _ elems ->
            List.any (\t -> hasUnknownAnno (Hash.value t)) (tupleToList elems)

        MRecord _ fields ->
            Dict.foldl (\_ t acc -> acc || hasUnknownAnno (Hash.value t)) False fields

        MCustom _ _ _ args ->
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
        MFunction _ anno args result ->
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

        MList _ inner ->
            mList (normalizeTopLabels (Hash.value inner))

        MTuple _ elems ->
            mTuple (tupleMap (\t -> normalizeTopLabels (Hash.value t)) elems)

        MRecord _ fields ->
            mRecord (Dict.map (\_ t -> normalizeTopLabels (Hash.value t)) fields)

        MCustom _ home name args ->
            mCustom home name (List.map (\t -> normalizeTopLabels (Hash.value t)) args)

        _ ->
            monoType


{-| Returns the type with every arrow's annotation replaced by `topWiden`, so that
it keeps only its layout. Since the spec key treats every ⊤ alike, two types
with the same layout key have the same spec key once widened.

`Compiler.IR.Mono.Intern.widenSets` computes the same type, and the two must change
together: a type widened by one and looked up by the other would get a
different key, with no error from the compiler.

-}
widenSets : MonoType -> MonoType
widenSets monoType =
    case monoType of
        MFunction _ _ args result ->
            mFunction topWiden (List.map (\t -> widenSets (Hash.value t)) args) (widenSets (Hash.value result))

        MList _ inner ->
            mList (widenSets (Hash.value inner))

        MTuple _ elems ->
            mTuple (tupleMap (\t -> widenSets (Hash.value t)) elems)

        MRecord _ fields ->
            mRecord (Dict.map (\_ t -> widenSets (Hash.value t)) fields)

        MCustom _ home name args ->
            mCustom home name (List.map (\t -> widenSets (Hash.value t)) args)

        _ ->
            monoType


{-| Returns whether two types are the same apart from the annotations on their
arrows. It walks both and stops at the first difference, building nothing.

It is finer than `eqKeyLayout`: leaves are compared with `==`, so `MVar` ids
count, and `MVar _ CNumber` differs from `MInt`.

-}
eqLayout : MonoType -> MonoType -> Bool
eqLayout a b =
    case ( a, b ) of
        ( MFunction _ _ argsA retA, MFunction _ _ argsB retB ) ->
            eqLayoutList argsA argsB && eqLayout (Hash.value retA) (Hash.value retB)

        ( MList _ xa, MList _ xb ) ->
            eqLayout (Hash.value xa) (Hash.value xb)

        ( MTuple _ xsa, MTuple _ xsb ) ->
            eqLayoutList (tupleToList xsa) (tupleToList xsb)

        ( MRecord _ fieldsA, MRecord _ fieldsB ) ->
            eqFieldsBy eqLayout fieldsA fieldsB

        ( MCustom _ homeA nameA argsA, MCustom _ homeB nameB argsB ) ->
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

            MList _ inner ->
                "L(" ++ shallowLayoutKey (depth - 1) (Hash.value inner) ++ ")"

            MTuple _ elems ->
                "T" ++ String.fromInt (tupleArity elems) ++ "(" ++ String.join "," (List.map (\t -> shallowLayoutKey (depth - 1) (Hash.value t)) (tupleToList elems)) ++ ")"

            MRecord _ fields ->
                "R" ++ String.fromInt (Dict.size fields) ++ "(" ++ String.join "," (Dict.keys fields) ++ ")"

            MCustom _ _ name args ->
                "X" ++ name ++ String.fromInt (List.length args) ++ "(" ++ String.join "," (List.map (\t -> shallowLayoutKey (depth - 1) (Hash.value t)) args) ++ ")"

            MFunction _ _ args ret ->
                "A" ++ String.fromInt (List.length args) ++ "(" ++ String.join "," (List.map (\t -> shallowLayoutKey (depth - 1) (Hash.value t)) args) ++ "->" ++ shallowLayoutKey (depth - 1) (Hash.value ret) ++ ")"


{-| Returns the annotation on the type's outermost arrow, or `topLegacy` for a type
that is not a function.
-}
headAnno : MonoType -> LambdaSetAnno
headAnno monoType =
    case monoType of
        MFunction _ anno _ _ ->
            anno

        _ ->
            topLegacy


{-| Returns `joinAnnotations a b`, paired with whether it differs from `a`. When
the flag is `False` the type returned is `==` to `a`, and when it is `True` only
the parts that changed are rebuilt.

The flag has to be exact. One that is falsely `False` keeps an annotation
narrower than the join, so code can rely on a set that is missing members; one
that is falsely `True` reports a change that did not happen, so a loop that
repeats until nothing changes may never stop. It depends on
`annoCovers annoA annoB` deciding `unionAnno annoA annoB == annoA`, and on the
widening fallback comparing its result with `a`.

There is one difference from `joinAnnotations`. Where a ⊤ in `a` meets a ⊤
with a lower provenance code in `b`, `a`'s ⊤ is kept and no change reported,
where `joinAnnotations` takes the lower code.

-}
joinAnnotationsChanged : MonoType -> MonoType -> ( Bool, MonoType )
joinAnnotationsChanged a b =
    if a == b then
        -- A type joined with itself is itself, so equal inputs need no walk.
        ( False, a )

    else
        case ( a, b ) of
            ( MFunction _ annoA argsA retA, MFunction _ annoB argsB retB ) ->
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

            ( MList _ xa, MList _ xb ) ->
                case joinAnnotationsChanged (Hash.value xa) (Hash.value xb) of
                    ( True, x ) ->
                        ( True, mList x )

                    ( False, _ ) ->
                        ( False, a )

            ( MTuple _ xsa, MTuple _ xsb ) ->
                case tupleMap2 (\x y -> joinAnnotationsChanged (Hash.value x) (Hash.value y)) xsa xsb of
                    Just results ->
                        if List.any Tuple.first (tupleToList results) then
                            ( True, mTuple (tupleMap Tuple.second results) )

                        else
                            ( False, a )

                    Nothing ->
                        joinWidened a

            ( MRecord _ fieldsA, MRecord _ fieldsB ) ->
                if sameFieldKeys fieldsA fieldsB then
                    case joinFieldsChanged fieldsA fieldsB of
                        ( True, fields ) ->
                            ( True, mRecord (Dict.map (\_ t -> Hash.value t) fields) )

                        ( False, _ ) ->
                            ( False, a )

                else
                    joinWidened a

            ( MCustom _ homeA nameA argsA, MCustom _ homeB nameB argsB ) ->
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

It must agree with `unionAnno`, because `joinAnnotationsChanged` reports a
change exactly when this returns `False`. It does in every case but one: any ⊤
covers any other ⊤ here, but `unionAnno` keeps the lower provenance code, so
`unionAnno (LTop 5) (LTop 1)` is `LTop 1`, not `a`.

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
`structural` itself, and when it is `True` only the parts that changed are
rebuilt.
-}
overlayAnnotationsChanged : MonoType -> MonoType -> ( Bool, MonoType )
overlayAnnotationsChanged structural annoSource =
    if structural == annoSource then
        ( False, structural )

    else
        case ( structural, annoSource ) of
            ( MFunction _ annoA argsA retA, MFunction _ annoB argsB retB ) ->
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

            ( MList _ xa, MList _ xb ) ->
                case overlayAnnotationsChanged (Hash.value xa) (Hash.value xb) of
                    ( True, x ) ->
                        ( True, mList x )

                    ( False, _ ) ->
                        ( False, structural )

            ( MTuple _ xsa, MTuple _ xsb ) ->
                case tupleMap2 (\x y -> overlayAnnotationsChanged (Hash.value x) (Hash.value y)) xsa xsb of
                    Just results ->
                        if List.any Tuple.first (tupleToList results) then
                            ( True, mTuple (tupleMap Tuple.second results) )

                        else
                            ( False, structural )

                    Nothing ->
                        ( False, structural )

            ( MRecord _ fieldsA, MRecord _ fieldsB ) ->
                if sameFieldKeys fieldsA fieldsB then
                    case overlayFieldsChanged fieldsA fieldsB of
                        ( True, fields ) ->
                            ( True, mRecord (Dict.map (\_ t -> Hash.value t) fields) )

                        ( False, _ ) ->
                            ( False, structural )

                else
                    ( False, structural )

            ( MCustom _ homeA nameA argsA, MCustom _ homeB nameB argsB ) ->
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
admits. It is what one specialization commits to when it has to serve uses
whose annotations differ.

    ⊤ p,      ⊤ q       -> ⊤ with the lower of p and q
    ⊤,        anything  -> that ⊤
    LVar i,   LVar i    -> LVar i
    LVar i,   LVar j    -> topConflict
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

        MList _ inner ->
            typeHasResidualNumber isNumber (Hash.value inner)

        MTuple _ elems ->
            anyResidualNumber isNumber (tupleToList elems)

        MRecord _ fields ->
            Dict.foldl (\_ t acc -> acc || typeHasResidualNumber isNumber (Hash.value t)) False fields

        MCustom _ _ _ args ->
            anyResidualNumber isNumber args

        MFunction _ _ args result ->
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
here is a residual number variable, and a leaf type never reaches it.

-}
resolveNumberTypeRebuild : (MVarId -> Bool) -> MonoType -> MonoType
resolveNumberTypeRebuild isNumber monoType =
    case monoType of
        MVar _ _ ->
            MInt

        MList _ inner ->
            mList (resolveNumberType isNumber (Hash.value inner))

        MTuple _ elems ->
            mTuple (tupleMap (\t -> resolveNumberType isNumber (Hash.value t)) elems)

        MRecord _ fields ->
            mRecord (Dict.map (\_ t -> resolveNumberType isNumber (Hash.value t)) fields)

        MCustom _ home name args ->
            mCustom home name (List.map (\t -> resolveNumberType isNumber (Hash.value t)) args)

        MFunction _ anno args result ->
            mFunction anno (List.map (\t -> resolveNumberType isNumber (Hash.value t)) args) (resolveNumberType isNumber (Hash.value result))

        _ ->
            monoType


{-| Returns what a function type gives once every stage has been applied, or the
type itself when it is not a function. For
`MFunction _ _ [ MInt ] (MFunction _ _ [ MInt ] MInt)` it is `MInt`.
-}
resultTypeOf : MonoType -> MonoType
resultTypeOf monoType =
    case monoType of
        MFunction _ _ _ result ->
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

        MList _ t ->
            containsAnyMVar (Hash.value t)

        MFunction _ _ args result ->
            containsAnyMVarList args || containsAnyMVar (Hash.value result)

        MTuple _ elems ->
            containsAnyMVarList (tupleToList elems)

        MRecord _ fields ->
            Dict.foldl (\_ t acc -> acc || containsAnyMVar (Hash.value t)) False fields

        MCustom _ _ _ args ->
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


{-| What a specialization is filed under: a global and the type it is used at.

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
`Nothing`. `countByGlobal` counts the specializations created for each global;
it is only read and updated per global, never listed.

`mapping` and `countByGlobal` may be empty in a finished graph, where only
`reverseMapping` is kept (`clearLssTables` empties them too).

-}
type alias SpecializationRegistry =
    { nextId : Int
    , mapping : SpecKeyMap SpecId
    , reverseMapping : Array (Maybe ( Global, MonoType ))
    , countByGlobal : Kv Global Int
    }



-- ============================================================================
-- ====== CONSTRUCTOR SHAPES ======
-- ============================================================================


{-| One constructor of a custom type as code generation needs it: its name, its
tag, and the types of its fields in order. It says nothing about layout, which
code generation works out from it.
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
where there is none. `main` is the program's `main`, and
`flagsDecoder` the specialization of its flags decoder, if it has one.
`ctorShapes` gives, for each custom type, the shapes of its constructors.
`nextLambdaIndex` is the number the next closure made will get.

`callEdges`, `specHasEffects` and `specValueUsed` are derived from the nodes
when the graph is built, and not every later pass keeps them up to date; a
pass may empty them. `callEdges` holds, at each SpecId's index, the SpecIds its
node refers to.

`lssMemberOrigins`, `lssMemberKinds` and `lssBlockedMembers` are tables about
lambda-set members. They are empty when the program was monomorphized by the
substitution engine.

-}
type MonoGraph
    = MonoGraph
        { nodes : Array (Maybe MonoNode)
        , main : MainInfo
        , registry : SpecializationRegistry
        , ctorShapes : LayoutMap (List CtorShape)
        , nextLambdaIndex : Int
        , callEdges : Array (Maybe (List Int))
        , specHasEffects : BitSet -- SpecIds whose node refers to a Debug kernel function
        , specValueUsed : BitSet -- SpecIds some node refers to, and main's
        , ports : List PortRegistration
        , flagsDecoder : Maybe SpecId
        , flagsSchema : String -- the flags' `payloadSchema` (PORT_009), "" without a flags decoder
        , lssMemberOrigins : Dict Int MemberOrigin -- for members that are not lambdas
        , lssMemberKinds : Dict Int String -- member id to its interned key, for reports
        , lssBlockedMembers : Dict Int () -- members ABI cloning must not stamp
        , repr : ReprInfo -- what the representation passes changed (plans/constructor-representation-levels.md)
        }


{-| What the representation passes of plans/constructor-representation-levels.md
changed in a graph, for the code generator and the type table.

`printShapes` is the graph's `ctorShapes` from before `EraseWrappers`, and
`erasedKeys` every custom type it erased, by its type from before erasure: the
type table describes those as wrappers (MONO_031), so that `Debug.toString`
still prints the constructor. `nullable` holds every `Maybe`-shaped type
`NullableMaybe` represents as its payload, with its constructor names
(MONO_033, REP_CONSTANT_003). `kernelVisible` lists the kernel-visible type
constructors (MONO_032), by home and name, for the constructor census, and
`tagCensus` the F1 tagged-word form of each constructor of every
multi-constructor type (`Compiler.MonoOpt.TaggedUnions.censusLabels`); both are
filled only when the census is on. `tagged` holds every tagged union
(`Compiler.MonoOpt.TaggedUnions`) with the form of each constructor, by name.
All are empty while the passes are off.

-}
type alias ReprInfo =
    { printShapes : LayoutMap (List CtorShape)
    , erasedKeys : LayoutMap ()
    , nullable : LayoutMap NullableInfo
    , kernelVisible : List ( String, String )
    , tagCensus : LayoutMap (List ( Name, String ))
    , tagged : LayoutMap (List ( Name, TagForm ))
    }


{-| How a constructor of a tagged union is represented
(plans/constructor-representation-followups.md F1, MONO_035, HEAP_086): every
word of the type carries the constructor's declaration index in bits 43-52.
`TagNullary` is the constructor's null-cons word, which holds its index already;
`TagBare` is its one boxed field's word, tagged (`eco.tag_word`), with no heap
object; `TagBoxed` is a heap `Custom` as usual, its pointer tagged.
-}
type TagForm
    = TagNullary
    | TagBare
    | TagBoxed


{-| How a nullable type is represented: its value with no fields (`nullCtor`)
is the constant word `nullWord`, and its value with one field (`valueCtor`) is
the field itself. A value is the null constructor exactly when it is that word
(`eco.is_word`).
-}
type alias NullableInfo =
    { nullCtor : Name
    , valueCtor : Name
    , nullWord : NullWord
    }


{-| The null word of a nullable type (plans/constructor-representation-followups.md
F2, HEAP_085): `(index << 43) | 0b1_00 | constant`, where `constant` is 3 for a
null-cons word (`nullCons`, `index` the nullary constructor's declaration
index) and 2 otherwise: the Empty constant at `index` 0, and the spare word of
level `index` above it.
-}
type alias NullWord =
    { nullCons : Bool
    , index : Int
    }


{-| The Empty constant as a null word: `Maybe`'s `Nothing` when its payload can
never be Empty.
-}
emptyNullWord : NullWord
emptyNullWord =
    { nullCons = False, index = 0 }


{-| The largest `NullWord.index`: the 10 bits of `HPointer.null_cons_idx`.
-}
nullWordMaxIndex : Int
nullWordMaxIndex =
    1023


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
`lssMemberKinds`, `lssBlockedMembers`, the registry's `mapping` and
`countByGlobal`, and the `specHasEffects` and `specValueUsed` sets.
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
`OriginCtor` a constructor used as one, each by its home module and name.
`OriginKernel` is a kernel function, by its prefix (`Elm` or `Eco`), home and
name. `OriginAccessor` is the accessor function for the named record field.

`OriginPap` is a partial application of a global, by its home module and name,
with the number of arguments already supplied. It names the partial application so that it can be counted
and so that a call through it can read the supplied arguments back out of the
closure. It must not be turned into a direct call of the global's
specialization, which would lose those arguments.

-}
type MemberOrigin
    = OriginGlobal ModuleName.Canonical Name
    | OriginKernel Name Name Name
    | OriginCtor ModuleName.Canonical Name
    | OriginAccessor Name
    | OriginPap ModuleName.Canonical Name Int


{-| A port the program uses, found during monomorphization.

`name` is the port's name, which is unique within a program. `key` is the
`toComparableGlobal` of the port's global, so that a port used at several types
is registered once. For an incoming port, `decoderSpecId` is the
specialization that holds the decoder for the values it receives; it is
`Nothing` for an outgoing one and for a bytes port.

`bytes` marks a _bytes port_, one whose whole payload is `Bytes`
(`portCarriesBytes`). It has no JSON codec: an outgoing one puts the Bytes
value itself in its effect leaf, and the runtime hands the host the bytes as
they are (PORT_008).

`schema` is the `payloadSchema` of an incoming JSON port's payload type, which
the runtime checks a host's sends against (PORT_009); it is empty for any other
port.

-}
type alias PortRegistration =
    { name : String
    , key : String
    , incoming : Bool
    , decoderSpecId : Maybe SpecId
    , bytes : Bool
    , schema : String
    }


{-| Returns the descriptor of a port or flags payload type, which the runtime
checks host JSON against before handing it to the program (PORT_009):

    i Int    f Float    b Bool    s String    u unit (null)    v anything
    M<x> Maybe    L<x> List    A<x> Array    (<x><y>) and (<x><y><z>) tuples
    {<n>:<name><x>...} a record: per field, in name order, the length of the
    name, `:`, the name and its type

`Json.Value` is `v`, and so is any type that is not a JSON payload type, which
the runtime then lets through unchecked. For a program's flags of type `()`,
which decode from any JSON, the caller gives `v` itself.

-}
payloadSchema : MonoType -> String
payloadSchema monoType =
    case monoType of
        MInt ->
            "i"

        MFloat ->
            "f"

        MBool ->
            "b"

        MString ->
            "s"

        MUnit ->
            "u"

        MList _ element ->
            "L" ++ payloadSchema (Hash.value element)

        MTuple _ shape ->
            "(" ++ String.concat (List.map (\t -> payloadSchema (Hash.value t)) (tupleToList shape)) ++ ")"

        MRecord _ fields ->
            "{"
                ++ String.concat
                    (List.map
                        (\( name, fieldType ) -> String.fromInt (String.length name) ++ ":" ++ name ++ payloadSchema (Hash.value fieldType))
                        (Dict.toList fields)
                    )
                ++ "}"

        MCustom _ home name [ arg ] ->
            if home == ModuleName.maybe && name == "Maybe" then
                "M" ++ payloadSchema (Hash.value arg)

            else if home == ModuleName.array && name == "Array" then
                "A" ++ payloadSchema (Hash.value arg)

            else
                "v"

        _ ->
            "v"


{-| Returns the `payloadSchema` of a program's flags, given the type of its
flags decoder, `Json.Decode.Decoder flags`: `v` when the decoder does not read
the host's JSON (`fromJson` False) or the flags are `()`, which decode from any
JSON, and the flags type's descriptor otherwise.
-}
flagsSchema : Bool -> MonoType -> String
flagsSchema fromJson decoderType =
    case ( fromJson, decoderType ) of
        ( True, MCustom _ _ _ [ flags ] ) ->
            if Hash.value flags == MUnit then
                "v"

            else
                payloadSchema (Hash.value flags)

        _ ->
            "v"


{-| Returns whether a port whose parameter type is `paramType` is a bytes port,
one whose whole payload is `Bytes`: for an outgoing port (`incoming` False) the
parameter is `Bytes`, and for an incoming port the parameter is a tagger whose
argument is `Bytes`.
-}
portCarriesBytes : Bool -> MonoType -> Bool
portCarriesBytes incoming paramType =
    let
        isBytes t =
            case t of
                MCustom _ home name [] ->
                    home == ModuleName.bytes && name == "Bytes"

                _ ->
                    False
    in
    if incoming then
        case paramType of
            MFunction _ _ (arg :: _) _ ->
                isBytes (Hash.value arg)

            _ ->
                False

    else
        isBytes paramType


{-| The program's `main`. `StaticMain` holds the SpecId of its specialization. A
flags decoder, when there is one, is not part of this: it is `MonoGraph`'s
`flagsDecoder`.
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

`MonoDefine` is a value or function given by an expression.

`MonoTailFunc` is a function with named, typed parameters and a body. Its type
is the type of the whole function, not of its result. A tail-recursive
definition becomes one, and so does a record accessor used as a function.

`MonoCtor` is a constructor, with its home module and its shape (which holds
its name). `MonoEnum` is a constructor with no fields, with its home module, its
name and its tag.

`MonoExtern` is a definition whose code is not in the graph, such as a kernel
function.

`MonoManagerLeaf` is a leaf of an effect manager, with the manager's home
module.

`MonoPortIncoming` and `MonoPortOutgoing` are ports, each with the expression
that implements it.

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
branch. `MonoLet` binds a local definition around its body, and `MonoDestruct`
binds one part of a value, as `MonoDestructor` describes, around its body.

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

`lambdaId` identifies this closure. `srcLambda` is the lambda in the source it
was made from, and several closures may share one when code has been copied.
`lssMember` is the member that stands for this closure in lambda sets, or
`Nothing` when it has none. `captures` are the values the closure captures, each
with the name it is known by inside the body and a flag that code generation
reads as whether the capture is stored unboxed.

`closureKind` and `captureAbi` describe how the closure is called, for ABI
cloning; each is `Nothing` when that is not known.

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
`MonoIndex` reads the field at a position of a container of the given kind,
`MonoField` reads a record field by name, and `MonoUnbox` reads the one value
a wrapper holds.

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

        MList _ _ ->
            "mList ..."

        MTuple _ _ ->
            "mTuple ..."

        MRecord _ _ ->
            "mRecord ..."

        MCustom _ _ name _ ->
            "mCustom " ++ name ++ " ..."

        MFunction _ _ _ _ ->
            "mFunction ..."

        MVar mvarId _ ->
            "MVar#" ++ String.fromInt (Id.toComparable mvarId)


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
representatives keep apart. A table keyed by `hashChild (specKeyType t)` in a
`Kv` therefore holds one entry per spec key string without building the string.

It makes the merges the string makes and no others: `MVar _ CNumber` becomes
`MInt`; every `MVar _ CEcoValue` gets the id `TypeIds.firstMVarId`; every ⊤
becomes `topWiden`; and `LPartial xs` becomes `LSet xs`. A type needing none of
them is returned as it is, so it keeps its hash slot and nothing is built; a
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
                    if id == TypeIds.firstMVarId then
                        Nothing

                    else
                        Just (MVar TypeIds.firstMVarId CEcoValue)

        MList _ inner ->
            Maybe.map mList (specKeyTypeChanged (Hash.value inner))

        MTuple _ elems ->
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

        MRecord _ fields ->
            if Dict.foldl (\_ t changed -> changed || specKeyTypeChanged (Hash.value t) /= Nothing) False fields then
                Just (mRecord (Dict.map (\_ t -> specKeyType (Hash.value t)) fields))

            else
                Nothing

        MCustom _ home name args ->
            Maybe.map (mCustom home name) (specKeyChildrenChanged args)

        MFunction _ anno args ret ->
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
lambda sets (`eqKeyLayout`) give the same string. The representation passes of
plans/constructor-representation-levels.md key their tables with it.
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

        MList _ inner ->
            "L(" :: toComparableFragments annoSensitive (Hash.value inner) (")" :: tail)

        MTuple _ elementTypes ->
            "T"
                :: String.fromInt (tupleArity elementTypes)
                :: "("
                :: toComparableFragmentsRev annoSensitive (tupleToList elementTypes) (")" :: tail)

        MRecord _ fields ->
            "R("
                :: Dict.foldl
                    (\name ty acc -> name :: toComparableFragments annoSensitive (Hash.value ty) acc)
                    (")" :: tail)
                    fields

        MCustom _ canonical name args ->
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

        MFunction _ anno args ret ->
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
        MFunction _ _ _ _ ->
            True

        _ ->
            False


{-| Returns the argument types of a function type's first stage, or `[]` for a type
that is not a function.
-}
stageParamTypes : MonoType -> List MonoType
stageParamTypes monoType =
    case monoType of
        MFunction _ _ argTypes _ ->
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
        MFunction _ _ _ result ->
            Hash.value result

        other ->
            other


{-| Returns every argument type of a function type, over all its stages in order,
and the result type left after the last stage.
-}
decomposeFunctionType : MonoType -> ( List MonoType, MonoType )
decomposeFunctionType monoType =
    case monoType of
        MFunction _ _ argTypes result ->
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
            MFunction _ anno argTypes result ->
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


{-| How a callee takes its arguments. `FlattenedExternal` takes all of them in one
flat call, and `StageCurried` takes them stage by stage, as its type's
segmentation groups them.
-}
type CallModel
    = FlattenedExternal
    | StageCurried


{-| How code generation is to make a call, which the optimizer decides.

`CallDirectKnownSegmentation` is a call whose callee's stages are known, so the
arguments can be applied knowing how many each stage takes.
`CallDirectFlat` is a flat call of an external or kernel function, with no
stages.

`CallGenericApply` is a call through a value whose closure is not known well
enough to call directly, or whose return type is polymorphic, so the caller's
result type cannot be trusted. The call is made in the generic way, and the
runtime decides from the closure itself when it has all its arguments.

`CallSegmentationUnknown` is a call whose callee is known but whose stages are
not, for example when they are known only from its type. It too leaves the
runtime to decide when the closure has all its arguments.

-}
type CallKind
    = CallDirectKnownSegmentation
    | CallDirectFlat
    | CallGenericApply
    | CallSegmentationUnknown


{-| How one `MonoCall` is to be made.

`callModel` and `callKind` are described on `CallModel` and `CallKind`.
`stageArities` is the callee's segmentation, and `remainingStageArities` the
stages that follow the one this call starts in. `initialRemaining` is the
number of arguments code generation is told the callee value still takes at
this call, or 0 when it is not known. `isSingleStageSaturated` is `True` only
when the call supplies exactly the arguments the callee value still takes in
its current stage, as the optimizer knows that arity; it is `False` when that
arity is not known.
`evaluatorReturnType` is the return type of the function a saturating call
actually invokes, which differs from the `MonoCall`'s own type when the call
supplies more arguments than one stage takes.

The other fields are what ABI cloning has found out about the callee value, and
are `Nothing` until it has. `closureKind` and `captureAbi` describe its closure.
`fastEvaluator` is the one closure the callee value must be, when that is
known, which lets code generation call that closure's code directly.
`fastEvaluatorSpec` is set when that closure is the top-level body of a
specialization: it is then emitted as that specialization's function, not
under its own `LambdaId`, and this is that SpecId. It is `Nothing` for a closure
nested inside an expression, which is emitted under its `LambdaId`.

`fastPapPrefix` is `Just k` when the callee value is a partial application of
the `fastEvaluator` closure holding `k` arguments. Then `captureAbi`'s
`captureTypes` lists the closure's own captures followed by its first `k`
parameter types, and its `paramTypes` lists the parameters that remain, so the
closure's own capture count is the length of `captureTypes` minus `k`.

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

    -- Set only when `fastEvaluator` is a specialization's top-level closure.
    , fastEvaluatorSpec : Maybe SpecId
    , fastPapPrefix : Maybe Int
    , callKind : CallKind
    , evaluatorReturnType : MonoType

    -- For a call of `Debug.log` or `Debug.toString`: the printed argument's type
    -- from before `EraseWrappers`, when erasure changed it, so that the type
    -- table can still describe the wrappers (MONO_031). Not rewritten by
    -- `Traverse.mapNodeTypes`.
    , printType : Maybe MonoType

    -- For a generic call (`CallSegmentationUnknown`, `CallGenericApply`): the
    -- first-stage arity every member of the callee's lambda set agrees on
    -- (`MemberArity.setArity`). Advisory: code generation uses it only behind
    -- run-time guards (CGEN_094).
    , setArity : Maybe Int
    }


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
    }


-- ============================================================================
-- ====== TYPED CLOSURE CALLING (ABI CLONING) ======
-- ============================================================================


{-| The number of a closure kind, which ABI cloning gives each kind it finds.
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
parameters, and its return type.
-}
type alias CaptureABI =
    { captureTypes : List MonoType
    , paramTypes : List MonoType
    , returnType : MonoType
    }
