module Compiler.MonoOpt.EraseWrappers exposing
    ( EraseStats, emptyStats, erase, eraseKeeping, check, renderStats
    , Options, Plan, CtorSpec, ctorSpecOf, plan, planFrom, planNothing, Rewritten, rewriteNodes, finish
    , Erasable, erasableFromList, erasableSize, erasableIsEmpty, isErasable, eraseType, translateKv, consistentWith
    )

{-| A type that only wraps another, such as `type Id = Id String`, need not cost a
heap object. This module erases such types from a monomorphized graph, so that a
value of the type is represented as the value it wraps.

A _wrapper_ is a custom type with one constructor, which has one field, its
_payload_. An _instantiation_ is a type constructor at particular type
arguments, such as `Box String`.

**Choosing.** `plan` decides what to erase, for each instantiation by itself: what is done
with `Box Int`, or with a `Box` of a recursive type, does not decide how a `Box String` is
held. An instantiation is left alone if

  - it is not a wrapper, or its type constructor is kernel-owned
    (`Compiler.IR.Kernel.Visibility.isKernelOwned`);
  - kernel code may depend on its layout (`Compiler.MonoOpt.KernelVisible.isVisibleInstance`);
  - the given meets (`Compiler.Monomorphize.RepresentationMeets`) pair a type
    variable with a type that mentions it. Code that sees the value under the type
    variable does not know the wrapper, so `Debug.toString` used as a function value
    would print the bare payload;
  - it contains itself through wrappers, as in `type T = T (List T)`, where erasing
    would make the type infinite. This follows from the declarations alone;
  - it erases to an Int, Float or Char and `allowUnboxed` is off. Such a payload is held
    raw where the wrapper was a boxed value;
  - a value of it is seen under a second instantiation of the wrapper that is left alone,
    or erased it would be raw where another view expects a boxed value (`consistentWith`).

**Rewriting.** `rewriteNodes` changes the nodes, and `finish` makes the new graph
from them. A call of an erased constructor with its argument becomes the argument,
and a path loses its `MonoUnbox` or `DtUnbox` steps out of an erased type. An
erased constructor's node becomes the identity function at the same SpecId, so
references to it, as in `List.map Id`, stay valid.

**Printing.** `Debug.log` and `Debug.toString` must still print the constructor.
A direct call of one whose printed argument has a type that mentions an erased
one keeps the original type in its `printType`, and the graph's `repr` keeps the
original constructor shapes.

@docs EraseStats, emptyStats, erase, eraseKeeping, check, renderStats
@docs Options, Plan, CtorSpec, ctorSpecOf, plan, planFrom, planNothing, Rewritten, rewriteNodes, finish
@docs Erasable, erasableFromList, erasableSize, erasableIsEmpty, isErasable, eraseType, translateKv, consistentWith

-}

import Array exposing (Array)
import Compiler.Core.Id as Id
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Kernel.Visibility as Visibility
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Compiler.Monomorphize.RepresentationMeets as RepresentationMeets
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash exposing (Hashed)
import Kv exposing (Kv)
import Set exposing (Set)


{-| The counts of one choice of wrappers to erase and of the rewrite that followed.

`erasedCtors` counts the type constructors with an erased instantiation. `erasedKeys` and the
`excluded` fields count instantiations: `erasedKeys` those erased, and each `excluded` field
those left alone for its reason and for none of the `excluded` fields before it. The reason
of `excludedMeetsVar` is that a value is seen under a type variable. That of
`excludedUnboxed` is a payload held raw, or a meet (`consistentWith`). `skippedMoveOnly`
is 0 in the results of this module and is for the caller to fill in.

-}
type alias EraseStats =
    { erasedCtors : Int
    , erasedKeys : Int
    , excludedKv : Int
    , excludedMeetsVar : Int
    , skippedMoveOnly : Int
    , excludedCycle : Int
    , excludedUnboxed : Int
    , ctorCallsRemoved : Int
    , unboxStepsRemoved : Int
    }


{-| Statistics with every count at zero.
-}
emptyStats : EraseStats
emptyStats =
    { erasedCtors = 0, erasedKeys = 0, excludedKv = 0, excludedMeetsVar = 0, skippedMoveOnly = 0, excludedCycle = 0, excludedUnboxed = 0, ctorCallsRemoved = 0, unboxStepsRemoved = 0 }


{-| Returns the statistics as one line of a report.
-}
renderStats : EraseStats -> String
renderStats s =
    "erase-wrappers: erased "
        ++ String.fromInt s.erasedCtors
        ++ " type constructors ("
        ++ String.fromInt s.erasedKeys
        ++ " instantiations); instantiations excluded: kernel-visible "
        ++ String.fromInt s.excludedKv
        ++ ", viewed through a type variable "
        ++ String.fromInt s.excludedMeetsVar
        ++ " (move-only meets skipped "
        ++ String.fromInt s.skippedMoveOnly
        ++ "), cyclic "
        ++ String.fromInt s.excludedCycle
        ++ ", unboxed "
        ++ String.fromInt s.excludedUnboxed
        ++ "; removed "
        ++ String.fromInt s.ctorCallsRemoved
        ++ " constructor calls and "
        ++ String.fromInt s.unboxStepsRemoved
        ++ " unbox steps"


{-| The instantiations being erased, under their layout keys, each with the type as
it was listed and its payload before erasure.

A type found under a layout key need not be equal to the one listed: they can
differ in lambda sets and in type variables, for example. `eraseType` replaces the
type variables in the listed payload by what the type it is given has in their
place, and keeps the payload's lambda sets.

-}
type alias Erasable =
    { types : Mono.LayoutMap ( Mono.MonoType, Mono.MonoType )
    }


{-| An erasure with no types in it.
-}
emptyErasable : Erasable
emptyErasable =
    { types = Mono.layoutMapEmpty }


{-| Returns `e` with the custom type `t` erased to `payload`, or `e` itself when `t`
is not a custom type.
-}
erasableInsert : Mono.MonoType -> Mono.MonoType -> Erasable -> Erasable
erasableInsert t payload e =
    case t of
        Mono.MCustom _ _ _ ->
            { types = Mono.layoutMapInsert t ( t, payload ) e.types }

        _ ->
            e


{-| Returns the erasure of each custom type of the list to the payload paired with
it.
-}
erasableFromList : List ( Mono.MonoType, Mono.MonoType ) -> Erasable
erasableFromList pairs =
    List.foldl (\( t, payload ) acc -> erasableInsert t payload acc) emptyErasable pairs


{-| Returns the type and payload listed for `t`, if `t` is erased.
-}
erasableGet : Erasable -> Mono.MonoType -> Maybe ( Mono.MonoType, Mono.MonoType )
erasableGet e t =
    case t of
        Mono.MCustom _ _ _ ->
            Mono.layoutMapGet t e.types

        _ ->
            Nothing


{-| Returns whether `t` itself is erased. A type that only has an erased type inside
it gives `False`.
-}
isErasable : Erasable -> Mono.MonoType -> Bool
isErasable e t =
    case t of
        Mono.MCustom _ _ _ ->
            Mono.layoutMapMember t e.types

        _ ->
            False


{-| Returns the number of erased instantiations.
-}
erasableSize : Erasable -> Int
erasableSize e =
    Mono.layoutMapSize e.types


{-| Returns whether nothing is erased.
-}
erasableIsEmpty : Erasable -> Bool
erasableIsEmpty e =
    Mono.layoutMapIsEmpty e.types


{-| Returns the erasures of `e` whose type satisfies `keep`.
-}
erasableFilter : (Mono.MonoType -> Bool) -> Erasable -> Erasable
erasableFilter keep e =
    Mono.layoutMapFoldl
        (\t ( _, payload ) acc ->
            if keep t then
                erasableInsert t payload acc

            else
                acc
        )
        emptyErasable
        e.types


{-| A type constructor, whatever its type arguments: its home module, as
`ModuleName.toComparableCanonical` writes it, and its name.
-}
type alias CtorKey =
    ( String, String )


{-| Returns the type constructor of a custom type, and `Nothing` for any other type.
-}
ctorKeyOf : Mono.MonoType -> Maybe CtorKey
ctorKeyOf t =
    case t of
        Mono.MCustom home name _ ->
            Just ( ModuleName.toComparableCanonical home, name )

        _ ->
            Nothing


{-| Returns whether `t` or a type inside it is erased.
-}
mentions : Erasable -> Mono.MonoType -> Bool
mentions e t =
    case t of
        Mono.MCustom _ _ args ->
            isErasable e t || List.any (\child -> mentions e (Hash.value child)) args

        Mono.MList inner ->
            mentions e (Hash.value inner)

        Mono.MTuple shape ->
            List.any (\child -> mentions e (Hash.value child)) (Mono.tupleToList shape)

        Mono.MRecord fields ->
            Dict.foldl (\_ ft acc -> acc || mentions e (Hash.value ft)) False fields

        Mono.MFunction _ params result ->
            mentions e (Hash.value result) || List.any (\child -> mentions e (Hash.value child)) params

        _ ->
            False


{-| Returns `t` with each erased type in it, `t` itself included, replaced by its
payload, in which erased types are replaced too. A type that mentions no erased
type is returned as it is.
-}
eraseType : Erasable -> Mono.MonoType -> Mono.MonoType
eraseType e t =
    if erasableIsEmpty e then
        t

    else
        Maybe.withDefault t (eraseTypeMaybe e t)


{-| Carries a kernel-visibility set over the erasure: the instances are erased and
the type constructors stay as they are. A set computed on the erased graph can
hold more, because the computation then also looks into the payload of a wrapper
that stood for a kernel's type variable.
-}
translateKv : Erasable -> KernelVisible.KvSet -> KernelVisible.KvSet
translateKv e kv =
    KernelVisible.mapInstances (eraseType e) kv


{-| Returns what `eraseType` does, or `Nothing` when `t` mentions no erased type. The
answer spares the caller a second walk to find out whether anything changed.
-}
eraseTypeMaybe : Erasable -> Mono.MonoType -> Maybe Mono.MonoType
eraseTypeMaybe e t =
    case t of
        Mono.MCustom home name args ->
            case erasableGet e t of
                Just ( listed, payload ) ->
                    Just (eraseType e (instantiateLike listed t payload))

                Nothing ->
                    Maybe.map (Mono.mCustom home name) (eraseList e args)

        Mono.MList inner ->
            Maybe.map Mono.mList (eraseTypeMaybe e (Hash.value inner))

        Mono.MTuple shape ->
            case shape of
                Mono.T2 a b ->
                    case ( eraseTypeMaybe e (Hash.value a), eraseTypeMaybe e (Hash.value b) ) of
                        ( Nothing, Nothing ) ->
                            Nothing

                        ( ma, mb ) ->
                            Just (Mono.mTuple (Mono.T2 (Maybe.withDefault (Hash.value a) ma) (Maybe.withDefault (Hash.value b) mb)))

                Mono.T3 a b c ->
                    case ( eraseTypeMaybe e (Hash.value a), eraseTypeMaybe e (Hash.value b), eraseTypeMaybe e (Hash.value c) ) of
                        ( Nothing, Nothing, Nothing ) ->
                            Nothing

                        ( ma, mb, mc ) ->
                            Just (Mono.mTuple (Mono.T3 (Maybe.withDefault (Hash.value a) ma) (Maybe.withDefault (Hash.value b) mb) (Maybe.withDefault (Hash.value c) mc)))

        Mono.MRecord fields ->
            let
                ( changed, fields1 ) =
                    Dict.foldl
                        (\name ft ( ch, acc ) ->
                            case eraseTypeMaybe e (Hash.value ft) of
                                Just ft1 ->
                                    ( True, Dict.insert name (Mono.hashChild ft1) acc )

                                Nothing ->
                                    ( ch, acc )
                        )
                        ( False, fields )
                        fields
            in
            if changed then
                Just (Mono.mRecord (Dict.map (\_ ft -> Hash.value ft) fields1))

            else
                Nothing

        Mono.MFunction anno params result ->
            case ( eraseList e params, eraseTypeMaybe e (Hash.value result) ) of
                ( Nothing, Nothing ) ->
                    Nothing

                ( ps, res ) ->
                    Just (Mono.mFunction anno (Maybe.withDefault (List.map Hash.value params) ps) (Maybe.withDefault (Hash.value result) res))

        _ ->
            Nothing


{-| The answers `eraseTypeMemo` has given, by type, `Nothing` included. The key is
the whole type and not its layout key, because the answer can depend on the lambda
sets and type-variable ids in the type.
-}
type alias EraseMemo =
    Kv (Hashed Mono.MonoType) (Maybe Mono.MonoType)


{-| Returns what `eraseTypeMaybe` does, taking the answer from `memo` if it is there.
The types of a graph repeat, since each use of a variable carries its type. A type
that is neither custom nor made of other types is not remembered: it is never
erased.
-}
eraseTypeMemo : Erasable -> Mono.MonoType -> EraseMemo -> ( Maybe Mono.MonoType, EraseMemo )
eraseTypeMemo e t memo =
    case t of
        Mono.MList _ ->
            eraseTypeRemember e t memo

        Mono.MTuple _ ->
            eraseTypeRemember e t memo

        Mono.MRecord _ ->
            eraseTypeRemember e t memo

        Mono.MCustom _ _ _ ->
            eraseTypeRemember e t memo

        Mono.MFunction _ _ _ ->
            eraseTypeRemember e t memo

        _ ->
            ( Nothing, memo )


{-| Returns the answer for `t` in `memo`, or works it out and adds it.
-}
eraseTypeRemember : Erasable -> Mono.MonoType -> EraseMemo -> ( Maybe Mono.MonoType, EraseMemo )
eraseTypeRemember e t memo =
    let
        key =
            Mono.hashChild t
    in
    case Kv.get key memo of
        Just r ->
            ( r, memo )

        Nothing ->
            let
                r =
                    eraseTypeMaybe e t
            in
            ( r, Kv.insert key r memo )


{-| Returns `ts` with each type erased, or `Nothing` when none mentions an erased type.
-}
eraseList : Erasable -> List (Hashed Mono.MonoType) -> Maybe (List Mono.MonoType)
eraseList e ts =
    case ts of
        [] ->
            Nothing

        t :: rest ->
            case ( eraseTypeMaybe e (Hash.value t), eraseList e rest ) of
                ( Nothing, Nothing ) ->
                    Nothing

                ( mt, mr ) ->
                    Just (Maybe.withDefault (Hash.value t) mt :: Maybe.withDefault (List.map Hash.value rest) mr)



{-| Returns `payload`, the payload of the instantiation `listed`, with each type
variable of `listed`'s arguments replaced by what stands at the same position in
`actual`'s arguments. The two types must have one layout key. Lambda sets in
`payload` stay as they are.
-}
instantiateLike : Mono.MonoType -> Mono.MonoType -> Mono.MonoType -> Mono.MonoType
instantiateLike listed actual payload =
    let
        bind a b acc =
            case ( a, b ) of
                ( Mono.MVar id _, _ ) ->
                    Dict.insert (Id.toComparable id) b acc

                ( Mono.MCustom _ _ xs, Mono.MCustom _ _ ys ) ->
                    List.foldl (\( x, y ) d -> bind (Hash.value x) (Hash.value y) d) acc (List.map2 Tuple.pair xs ys)

                ( Mono.MList x, Mono.MList y ) ->
                    bind (Hash.value x) (Hash.value y) acc

                ( Mono.MTuple xs, Mono.MTuple ys ) ->
                    List.foldl (\( x, y ) d -> bind (Hash.value x) (Hash.value y) d) acc (List.map2 Tuple.pair (Mono.tupleToList xs) (Mono.tupleToList ys))

                ( Mono.MRecord xs, Mono.MRecord ys ) ->
                    Dict.foldl
                        (\n x d ->
                            case Dict.get n ys of
                                Just y ->
                                    bind (Hash.value x) (Hash.value y) d

                                Nothing ->
                                    d
                        )
                        acc
                        xs

                ( Mono.MFunction _ ps r, Mono.MFunction _ qs u ) ->
                    List.foldl (\( x, y ) d -> bind (Hash.value x) (Hash.value y) d) (bind (Hash.value r) (Hash.value u) acc) (List.map2 Tuple.pair ps qs)

                _ ->
                    acc

        subst =
            bind listed actual Dict.empty

        apply t =
            case t of
                Mono.MVar id _ ->
                    Dict.get (Id.toComparable id) subst |> Maybe.withDefault t

                Mono.MCustom home name args ->
                    Mono.mCustom home name (List.map (\child -> apply (Hash.value child)) args)

                Mono.MList x ->
                    Mono.mList (apply (Hash.value x))

                Mono.MTuple shape ->
                    Mono.mTuple (Mono.tupleMap (\child -> apply (Hash.value child)) shape)

                Mono.MRecord fields ->
                    Mono.mRecord (Dict.map (\_ ft -> apply (Hash.value ft)) fields)

                Mono.MFunction anno ps r ->
                    Mono.mFunction anno (List.map (\child -> apply (Hash.value child)) ps) (apply (Hash.value r))

                _ ->
                    t
    in
    if Dict.isEmpty subst || listed == actual then
        payload

    else
        apply payload


-- ====== CONSISTENCY WITH THE MEETS (E1b) ======


{-| Returns the part of the erasure `tentative` that conflicts with none of `meets`,
which must have been taken on the graph before erasure. Instantiations are
taken out of the erasure until no meet conflicts. A meet conflicts when

  - its sides are two instantiations of one wrapper, of which one is erased and the
    other is not. One view would expect a heap object where the other has the bare
    payload; or
  - it is an interior meet, and the erasure gives its sides different slot kinds
    where they had the same one. An example is a `Quantity Float` that becomes a
    raw Float as the element of a list whose elements another view reads boxed. A
    whole value can be boxed on its way from one view to the other, so a root meet
    does not conflict in this way.

-}
consistentWith : List RepresentationMeets.Meet -> Erasable -> Erasable
consistentWith meets tentative =
    let
        round e =
            let
                isErased t =
                    isErasable e t

                sameCtor a b =
                    case ( a, b ) of
                        ( Mono.MCustom h1 n1 _, Mono.MCustom h2 n2 _ ) ->
                            h1 == h2 && n1 == n2

                        _ ->
                            False

                kindAfter t =
                    RepresentationMeets.slotKindOf (eraseType e t)

                drops m =
                    let
                        mixed =
                            sameCtor m.a m.b && (isErased m.a /= isErased m.b)

                        -- A meet whose slot kinds differ without the erasure is not its doing.
                        kindClash =
                            not m.root
                                && kindAfter m.a /= kindAfter m.b
                                && RepresentationMeets.slotKindOf m.a == RepresentationMeets.slotKindOf m.b
                    in
                    if mixed then
                        List.filter isErased [ m.a, m.b ]

                    else if kindClash then
                        List.filter (\t -> mentions e t) [ m.a, m.b ]
                            |> List.concatMap (erasedWithin e)

                    else
                        []

                toDrop =
                    List.concatMap drops meets |> Mono.layoutSetFromList
            in
            if Mono.layoutSetSize toDrop == 0 then
                e

            else
                round (erasableFilter (\t -> not (Mono.layoutSetMember t toDrop)) e)
    in
    round tentative


{-| Returns the erased types that occur in `t`, `t` itself included.
-}
erasedWithin : Erasable -> Mono.MonoType -> List Mono.MonoType
erasedWithin e t =
    let
        here =
            case t of
                Mono.MCustom _ _ _ ->
                    if isErasable e t then
                        [ t ]

                    else
                        []

                _ ->
                    []

        inner =
            case t of
                Mono.MCustom _ _ args ->
                    List.concatMap (\child -> erasedWithin e (Hash.value child)) args

                Mono.MList x ->
                    erasedWithin e (Hash.value x)

                Mono.MTuple shape ->
                    List.concatMap (\child -> erasedWithin e (Hash.value child)) (Mono.tupleToList shape)

                Mono.MRecord fields ->
                    List.concatMap (\child -> erasedWithin e (Hash.value child)) (Dict.values fields)

                Mono.MFunction _ ps r ->
                    List.concatMap (\child -> erasedWithin e (Hash.value child)) (r :: ps)

                _ ->
                    []
    in
    here ++ inner



-- ====== CHOOSING ======


{-| Returns the custom types that occur in `t`, `t` itself included.
-}
customsWithin : Mono.MonoType -> List Mono.MonoType
customsWithin t =
    case t of
        Mono.MCustom _ _ args ->
            t :: List.concatMap (\child -> customsWithin (Hash.value child)) args

        Mono.MList x ->
            customsWithin (Hash.value x)

        Mono.MTuple shape ->
            List.concatMap (\child -> customsWithin (Hash.value child)) (Mono.tupleToList shape)

        Mono.MRecord fields ->
            List.concatMap (\child -> customsWithin (Hash.value child)) (Dict.values fields)

        Mono.MFunction _ ps r ->
            List.concatMap (\child -> customsWithin (Hash.value child)) (r :: ps)

        _ ->
            []


{-| What `choose` decided: the erasure, the type constructors with an erased
instantiation, and how many instantiations were left alone for each reason, as
in `EraseStats`.
-}
type alias Choice =
    { erasable : Erasable
    , ctors : Set CtorKey
    , excludedKv : Int
    , excludedMeetsVar : Int
    , excludedCycle : Int
    , excludedUnboxed : Int
    }


{-| Returns whether `t` is Int, Float or Char, the types a heap field holds raw.
-}
isPrimitive : Mono.MonoType -> Bool
isPrimitive t =
    case t of
        Mono.MInt ->
            True

        Mono.MFloat ->
            True

        Mono.MChar ->
            True

        _ ->
            False


{-| Returns the wrappers of `ctorShapes`, grouped by type constructor, each with its
payload. A type constructor with an instantiation that is not a wrapper is left
out.
-}
wrapperGroups : Mono.LayoutMap (List Mono.CtorShape) -> Dict CtorKey (List ( Mono.MonoType, Mono.MonoType ))
wrapperGroups ctorShapes =
    let
        ( groups, notWrappers ) =
            Mono.layoutMapFoldl
                (\key shapes ( acc, bad ) ->
                    case ctorKeyOf key of
                        Just ck ->
                            case shapes of
                                [ { fieldTypes } ] ->
                                    case fieldTypes of
                                        [ payload ] ->
                                            ( Dict.update ck (\m -> Just (( key, payload ) :: Maybe.withDefault [] m)) acc, bad )

                                        _ ->
                                            ( acc, Set.insert ck bad )

                                _ ->
                                    ( acc, Set.insert ck bad )

                        Nothing ->
                            ( acc, bad )
                )
                ( Dict.empty, Set.empty )
                ctorShapes
    in
    Dict.filter (\ck _ -> not (Set.member ck notWrappers)) groups


{-| Returns the instantiations in `groups` that lead back to themselves, through the
wrappers that occur in their payload, in those wrappers' payloads, and so on. Such
are `type T = T (List T)`, and two wrappers that hold each other. Instantiations are
compared, not type constructors: `Box (Box String)` holds `Box String`, which is
no cycle.
-}
cyclic : Dict CtorKey (List ( Mono.MonoType, Mono.MonoType )) -> Mono.LayoutSet
cyclic groups =
    let
        insts : Mono.LayoutMap Mono.MonoType
        insts =
            Dict.foldl
                (\_ pairs acc -> List.foldl (\( key, payload ) a -> Mono.layoutMapInsert key payload a) acc pairs)
                Mono.layoutMapEmpty
                groups

        collect t acc =
            case t of
                Mono.MCustom _ _ args ->
                    List.foldl (\child a -> collect (Hash.value child) a)
                        (if Mono.layoutMapMember t insts then
                            Mono.layoutSetInsert t acc

                         else
                            acc
                        )
                        args

                Mono.MList inner ->
                    collect (Hash.value inner) acc

                Mono.MTuple shape ->
                    List.foldl (\child a -> collect (Hash.value child) a) acc (Mono.tupleToList shape)

                Mono.MRecord fields ->
                    List.foldl (\child a -> collect (Hash.value child) a) acc (Dict.values fields)

                Mono.MFunction _ params result ->
                    List.foldl (\child a -> collect (Hash.value child) a) (collect (Hash.value result) acc) params

                _ ->
                    acc

        succ : Mono.LayoutMap (List Mono.MonoType)
        succ =
            Mono.layoutMapMap (\_ payload -> Mono.layoutMapFoldl (\t () acc -> t :: acc) [] (collect payload Mono.layoutSetEmpty)) insts

        successors t =
            Mono.layoutMapGet t succ |> Maybe.withDefault []

        reaches : Mono.MonoType -> Bool
        reaches target =
            let
                go stack seen =
                    case stack of
                        [] ->
                            False

                        k :: rest ->
                            if Mono.eqKeyLayout k target then
                                True

                            else if Mono.layoutSetMember k seen then
                                go rest seen

                            else
                                go (successors k ++ rest) (Mono.layoutSetInsert k seen)
            in
            go (successors target) Mono.layoutSetEmpty
    in
    Mono.layoutMapFoldl
        (\k _ acc ->
            if reaches k then
                Mono.layoutSetInsert k acc

            else
                acc
        )
        Mono.layoutSetEmpty
        insts


{-| Returns the erasure of all the wrappers of `groups`.
-}
toErasable : Dict CtorKey (List ( Mono.MonoType, Mono.MonoType )) -> Erasable
toErasable groups =
    Dict.foldl
        (\_ insts acc -> List.foldl (\( key, payload ) a -> erasableInsert key payload a) acc insts)
        emptyErasable
        groups


{-| What the choice depends on besides the types: whether a wrapper of an Int, Float or
Char may be erased, and the meets of the graph.
-}
type alias Options =
    { allowUnboxed : Bool
    , meets : List RepresentationMeets.Meet
    }


{-| Returns the instantiations in `groups` for which `keep` holds, without the type
constructors that have none left.
-}
keepInstances : (Mono.MonoType -> Mono.MonoType -> Bool) -> Dict CtorKey (List ( Mono.MonoType, Mono.MonoType )) -> Dict CtorKey (List ( Mono.MonoType, Mono.MonoType ))
keepInstances keep groups =
    Dict.map (\_ insts -> List.filter (\( key, payload ) -> keep key payload) insts) groups
        |> Dict.filter (\_ insts -> not (List.isEmpty insts))


{-| Returns the number of instantiations in `groups`.
-}
countInstances : Dict CtorKey (List ( Mono.MonoType, Mono.MonoType )) -> Int
countInstances groups =
    Dict.foldl (\_ insts n -> n + List.length insts) 0 groups


{-| Chooses the wrappers of `ctorShapes` to erase, by the rules of the module
docstring.
-}
choose : Options -> KernelVisible.KvSet -> Mono.LayoutMap (List Mono.CtorShape) -> Choice
choose opts kv ctorShapes =
    let
        groups0 =
            wrapperGroups ctorShapes

        meetsVar : Mono.LayoutSet
        meetsVar =
            List.foldl
                (\m acc ->
                    case ( m.a, m.b ) of
                        ( Mono.MVar _ _, other ) ->
                            List.foldl Mono.layoutSetInsert acc (customsWithin other)

                        ( other, Mono.MVar _ _ ) ->
                            List.foldl Mono.layoutSetInsert acc (customsWithin other)

                        _ ->
                            acc
                )
                Mono.layoutSetEmpty
                opts.meets

        notKvOnly =
            Dict.filter (\( home, name ) _ -> not (Visibility.isKernelOwned home name)) groups0
                |> keepInstances (\key _ -> not (KernelVisible.isVisibleInstance kv key))

        notKv =
            keepInstances (\key _ -> not (Mono.layoutSetMember key meetsVar)) notKvOnly

        -- Of all the wrappers, so that whether a type is on a cycle does not depend on
        -- which others are left alone for another reason.
        cyc : Mono.LayoutSet
        cyc =
            cyclic groups0

        acyclic =
            keepInstances (\key _ -> not (Mono.layoutSetMember key cyc)) notKv

        dropUnboxed groups =
            let
                e =
                    toErasable groups

                kept =
                    keepInstances (\_ payload -> not (isPrimitive (eraseType e payload))) groups
            in
            if countInstances kept == countInstances groups then
                groups

            else
                dropUnboxed kept

        erasable : Erasable
        erasable =
            consistentWith opts.meets
                (toErasable
                    (if opts.allowUnboxed then
                        acyclic

                     else
                        dropUnboxed acyclic
                    )
                )

        erasedCtors =
            Dict.filter (\_ insts -> List.any (\( key, _ ) -> isErasable erasable key) insts) acyclic
                |> Dict.keys
                |> Set.fromList
    in
    { erasable = erasable
    , ctors = erasedCtors
    , excludedKv = countInstances groups0 - countInstances notKvOnly
    , excludedMeetsVar = countInstances notKvOnly - countInstances notKv
    , excludedCycle = countInstances notKv - countInstances acyclic
    , excludedUnboxed = countInstances acyclic - erasableSize erasable
    }



-- ====== THE PASS ======


{-| Erases the wrappers of `graph` that the options and `kv` allow, by the rules of
the module docstring, and returns the graph with what was done. `kv` and the
options' meets must have been taken from `graph`.
-}
erase :
    Options
    -> KernelVisible.KvSet
    -> Mono.MonoGraph
    -> ( Mono.MonoGraph, EraseStats )
erase opts kv graph =
    let
        ( g1, stats, _ ) =
            eraseKeeping opts kv graph
    in
    ( g1, stats )


{-| Does what `erase` does, and also returns the erasure, with which facts about the
old graph can be carried over to the new one (`eraseType`).
-}
eraseKeeping :
    Options
    -> KernelVisible.KvSet
    -> Mono.MonoGraph
    -> ( Mono.MonoGraph, EraseStats, Erasable )
eraseKeeping opts kv graph =
    let
        p =
            plan opts kv graph
    in
    if erasableIsEmpty p.erasable then
        ( graph, choiceStats p.choice, p.erasable )

    else
        let
            ( g1, stats ) =
                finish p (rewriteNodes p (\_ -> False) (\x _ -> ( Nothing, x )) () graph) graph
        in
        ( g1, stats, p.erasable )


{-| What is to be erased from a graph, decided before any node is changed.

`ctorSpecs` holds the constructors of erased types that have a node, by SpecId,
each with its home module, its shape and the type it builds. `ctorShapes` is the
graph's table of constructor shapes as it will be after the erasure.

-}
type alias Plan =
    { erasable : Erasable
    , choice : Choice
    , ctorSpecs : Dict Int CtorSpec
    , ctorShapes : Mono.LayoutMap (List Mono.CtorShape)
    }


{-| Decides what to erase from `graph`, by the rules of the module docstring, without
changing it. The arguments are those of `erase`.
-}
plan :
    Options
    -> KernelVisible.KvSet
    -> Mono.MonoGraph
    -> Plan
plan opts kv (Mono.MonoGraph g) =
    planFrom opts kv g.ctorShapes (Array.map (Maybe.andThen ctorSpecOf) g.nodes)


{-| A node that is a constructor: its home module, its shape and the type it builds.
-}
type alias CtorSpec =
    ( ModuleName.Canonical, Mono.CtorShape, Mono.MonoType )


{-| Returns the constructor a node is, if it is a `MonoCtor`.
-}
ctorSpecOf : Mono.MonoNode -> Maybe CtorSpec
ctorSpecOf node =
    case node of
        Mono.MonoCtor home shape t ->
            Just ( home, shape, t )

        _ ->
            Nothing


{-| Decides what `plan` does, from the constructor shapes of a graph and the
constructors among its nodes, by SpecId.
-}
planFrom :
    Options
    -> KernelVisible.KvSet
    -> Mono.LayoutMap (List Mono.CtorShape)
    -> Array (Maybe CtorSpec)
    -> Plan
planFrom opts kv ctorShapes ctors =
    let
        choice =
            choose opts kv ctorShapes

        e =
            choice.erasable
    in
    if erasableIsEmpty e then
        { erasable = e, choice = choice, ctorSpecs = Dict.empty, ctorShapes = ctorShapes }

    else
        { erasable = e
        , choice = choice
        , ctorSpecs =
            Array.foldl
                (\maybeCtor ( acc, i ) ->
                    case maybeCtor of
                        Just (( _, _, t ) as ctor) ->
                            if isErasable e t then
                                ( Dict.insert i ctor acc, i + 1 )

                            else
                                ( acc, i + 1 )

                        Nothing ->
                            ( acc, i + 1 )
                )
                ( Dict.empty, 0 )
                ctors
                |> Tuple.first
        , ctorShapes =
            Mono.layoutMapFoldl
                (\key shapes acc ->
                    if isErasable e key then
                        acc

                    else
                        let
                            key1 =
                                eraseType e key
                        in
                        if Mono.layoutMapMember key1 acc then
                            acc

                        else
                            Mono.layoutMapInsert key1
                                (List.map (\s -> { s | fieldTypes = List.map (eraseType e) s.fieldTypes }) shapes)
                                acc
                )
                Mono.layoutMapEmpty
                ctorShapes
        }


{-| Returns the plan that erases nothing from a graph with the constructor shapes
`ctorShapes`.
-}
planNothing : Mono.LayoutMap (List Mono.CtorShape) -> Plan
planNothing ctorShapes =
    { erasable = emptyErasable
    , choice = { erasable = emptyErasable, ctors = Set.empty, excludedKv = 0, excludedMeetsVar = 0, excludedCycle = 0, excludedUnboxed = 0 }
    , ctorSpecs = Dict.empty
    , ctorShapes = ctorShapes
    }


{-| Returns the statistics of a choice, with the counts of what was erased still 0.
-}
choiceStats : Choice -> EraseStats
choiceStats choice =
    { emptyStats | excludedKv = choice.excludedKv, excludedMeetsVar = choice.excludedMeetsVar, excludedCycle = choice.excludedCycle, excludedUnboxed = choice.excludedUnboxed }


{-| The outcome of `rewriteNodes`, from which `finish` makes a graph.

`nextLambda` is the first lambda index still free, after those given to the
identity functions. `extra` is the final context of the extra step, and `visited`
holds the SpecIds of the nodes that were rewritten or replaced.

-}
type alias Rewritten ctx =
    { nodes : Array (Maybe Mono.MonoNode)
    , nextLambda : Int
    , counts : Counts
    , extra : ctx
    , visited : Set Int
    }


{-| Rewrites the nodes of the graph by the plan, and lets another rewrite, `extra`,
share the traversal of each node.

The node of an erased constructor becomes the identity function on the payload.
In any other node that mentions an erased type the expressions are rewritten
bottom-up, with `extra` run on each after the erasure's own step, and the types are
erased afterwards. `extra` therefore sees types from before the erasure, and has
to apply `eraseType` to one it looks up.

A node that mentions no erased type is traversed only if `extraTouches` gives
`True` for it, and then only `extra` is run on it. The remaining nodes are kept as
they are. `extra` is not run on the identity functions.

-}
rewriteNodes : Plan -> (Mono.MonoNode -> Bool) -> (ctx -> Mono.MonoExpr -> ( Maybe Mono.MonoExpr, ctx )) -> ctx -> Mono.MonoGraph -> Rewritten ctx
rewriteNodes p extraTouches extra ctx0 (Mono.MonoGraph g) =
    let
        e =
            p.erasable

        erasing =
            not (erasableIsEmpty e)

        eraseTypes node memo =
            if erasing then
                Tuple.mapFirst (Maybe.withDefault node) (Traverse.mapNodeTypesMaybe (eraseTypeMemo e) memo node)

            else
                ( node, memo )

        mentionsErased node =
            erasing && Traverse.anyNodeType (mentions e) node

        ( nodes, ( _, lam, ( counts, ctx, ( visited, _ ) ) ) ) =
            Array.foldl
                (\maybeNode ( acc, ( i, l, ( cnt, x, ( vis, memo ) ) ) ) ->
                    let
                        st =
                            ( cnt, x )
                    in
                    case ( maybeNode, Dict.get i p.ctorSpecs ) of
                        ( Just _, Just ( home, shape, _ ) ) ->
                            let
                                -- From the registry, to agree with the SpecId's entry there: the
                                -- shape can hold other ids for its type variables.
                                payload =
                                    case Array.get i g.registry.reverseMapping |> Maybe.andThen identity of
                                        Just ( _, Mono.MFunction _ [ par ] _ ) ->
                                            Hash.value par

                                        _ ->
                                            List.head shape.fieldTypes |> Maybe.withDefault Mono.MUnit
                            in
                            let
                                ( node1, memo1 ) =
                                    eraseTypes (identityNode home payload l) memo
                            in
                            ( Array.push (Just node1) acc, ( i + 1, l + 1, ( cnt, x, ( Set.insert i vis, memo1 ) ) ) )

                        ( Just node, Nothing ) ->
                            if mentionsErased node then
                                let
                                    ( node1, ( cnt1, x1 ) ) =
                                        rewriteNodeExprs True e p.ctorSpecs extra node st

                                    ( node2, memo1 ) =
                                        eraseTypes node1 memo
                                in
                                ( Array.push (Just node2) acc, ( i + 1, l, ( cnt1, x1, ( Set.insert i vis, memo1 ) ) ) )

                            else if extraTouches node then
                                let
                                    ( node1, ( cnt1, x1 ) ) =
                                        rewriteNodeExprs False e p.ctorSpecs extra node st
                                in
                                ( Array.push (Just node1) acc, ( i + 1, l, ( cnt1, x1, ( Set.insert i vis, memo ) ) ) )

                            else
                                ( Array.push maybeNode acc, ( i + 1, l, ( cnt, x, ( vis, memo ) ) ) )

                        ( Nothing, _ ) ->
                            ( Array.push Nothing acc, ( i + 1, l, ( cnt, x, ( vis, memo ) ) ) )
                )
                ( Array.empty, ( 0, g.nextLambdaIndex, ( { calls = 0, steps = 0, lastRemoved = Nothing }, ctx0, ( Set.empty, Kv.empty ) ) ) )
                g.nodes
    in
    { nodes = nodes, nextLambda = lam, counts = counts, extra = ctx, visited = visited }


{-| Returns the graph with the rewritten nodes in it, and what was done.

If the plan erases something, more than the nodes changes. The
constructor shapes are those of the plan, the types in the registry are erased, and
the call edges of the visited nodes are computed again. A lambda-set member that
was an erased constructor is recorded as a global. The graph's `repr` gets the
erased types, and the original constructor shapes unless it has some already.

-}
finish : Plan -> Rewritten ctx -> Mono.MonoGraph -> ( Mono.MonoGraph, EraseStats )
finish p rewritten (Mono.MonoGraph g) =
    let
        e =
            p.erasable
    in
    if erasableIsEmpty e then
        ( Mono.MonoGraph { g | nodes = rewritten.nodes }, choiceStats p.choice )

    else
        let
            erasedKeys =
                Mono.layoutMapFoldl
                    (\key _ acc ->
                        if isErasable e key then
                            Mono.layoutMapInsert key () acc

                        else
                            acc
                    )
                    g.repr.erasedKeys
                    g.ctorShapes

            erasedCtorNames : Set ( String, String )
            erasedCtorNames =
                Dict.values p.ctorSpecs
                    |> List.map (\( home, shape, _ ) -> ( ModuleName.toComparableCanonical home, shape.name ))
                    |> Set.fromList

            registry =
                g.registry

            repr =
                g.repr

            stats =
                choiceStats p.choice
        in
        ( Mono.MonoGraph
            { g
                | nodes = rewritten.nodes
                , nextLambdaIndex = rewritten.nextLambda
                , ctorShapes = p.ctorShapes
                , callEdges =
                    Array.indexedMap
                        (\i edges ->
                            if Set.member i rewritten.visited then
                                Array.get i rewritten.nodes |> Maybe.andThen identity |> Maybe.map Traverse.specEdgesOfNode

                            else
                                edges
                        )
                        g.callEdges
                , registry =
                    { registry
                        | reverseMapping =
                            Array.map
                                (\entry ->
                                    case entry of
                                        Just ( gl, t ) ->
                                            case eraseTypeMaybe e t of
                                                Just t1 ->
                                                    Just ( gl, t1 )

                                                Nothing ->
                                                    entry

                                        Nothing ->
                                            entry
                                )
                                registry.reverseMapping
                    }
                , lssMemberOrigins =
                    Dict.map
                        (\_ origin ->
                            case origin of
                                Mono.OriginCtor home name ->
                                    if Set.member ( ModuleName.toComparableCanonical home, name ) erasedCtorNames then
                                        Mono.OriginGlobal home name

                                    else
                                        origin

                                _ ->
                                    origin
                        )
                        g.lssMemberOrigins
                , repr =
                    { repr
                        | printShapes =
                            if Mono.layoutMapValues repr.printShapes |> List.isEmpty then
                                changedShapes p.ctorShapes g.ctorShapes

                            else
                                repr.printShapes
                        , erasedKeys = erasedKeys
                    }
            }
        , { stats
            | erasedCtors = Set.size p.choice.ctors
            , erasedKeys = erasableSize e
            , ctorCallsRemoved = rewritten.counts.calls
            , unboxStepsRemoved = rewritten.counts.steps
          }
        )


{-| Returns the entries of `before` that `after`, the table once wrapper types are erased,
does not have in the same form: the erased types, and those that mention one. A type the
erasure does not concern has no entry, so that whether the program has an erased wrapper at
all shows only in the types that mention one.
-}
changedShapes : Mono.LayoutMap (List Mono.CtorShape) -> Mono.LayoutMap (List Mono.CtorShape) -> Mono.LayoutMap (List Mono.CtorShape)
changedShapes after before =
    let
        sameShape : Mono.CtorShape -> Mono.CtorShape -> Bool
        sameShape a b =
            a.name == b.name && a.tag == b.tag && sameList Mono.eqKeyLayout a.fieldTypes b.fieldTypes

        sameList : (a -> a -> Bool) -> List a -> List a -> Bool
        sameList same xs ys =
            List.length xs == List.length ys && List.all identity (List.map2 same xs ys)
    in
    Mono.layoutMapFoldl
        (\key shapes acc ->
            case Mono.layoutMapGet key after of
                Just shapes1 ->
                    if sameList sameShape shapes shapes1 then
                        acc

                    else
                        Mono.layoutMapInsert key shapes acc

                Nothing ->
                    Mono.layoutMapInsert key shapes acc
        )
        Mono.layoutMapEmpty
        before


{-| Returns a definition of the identity function on `payload`, whose closure has the
lambda id of `home` and `lambdaIndex`.
-}
identityNode : ModuleName.Canonical -> Mono.MonoType -> Int -> Mono.MonoNode
identityNode home payload lambdaIndex =
    let
        fnType =
            Mono.mFunction Mono.topSynth [ payload ] payload

        param =
            "erased_wrapper_value"
    in
    Mono.MonoDefine
        (Mono.MonoClosure
            { lambdaId = Mono.AnonymousLambda home lambdaIndex
            , srcLambda = Nothing
            , lssMember = Nothing
            , captures = []
            , params = [ ( param, payload ) ]
            , closureKind = Nothing
            , captureAbi = Nothing
            }
            (Mono.MonoVarLocal param payload)
            fnType
        )
        fnType


{-| How many constructor calls and unbox steps the erasure has removed.

`lastRemoved` is set when the latest step of the traversal removed a constructor
call. It holds the argument that took the call's place and the type of the call,
which `setPrintType` needs.

-}
type alias Counts =
    { calls : Int, steps : Int, lastRemoved : Maybe ( Mono.MonoExpr, Mono.MonoType ) }


{-| Rewrites the expressions in the body of a definition, a tail function or a port,
and returns any other node as it is. Types are left for the caller to erase. When
`erasing` is `False` only `extra` is run.

A `Debug` call needs the type its printed argument had before the erasure. The
argument still has it, except when it was itself a call of an erased constructor and
has just been replaced by its payload. The printed argument is the last thing the
traversal visits before the call, so the removal is then in `lastRemoved`, which
every step of the erasure clears or sets anew.

-}
rewriteNodeExprs :
    Bool
    -> Erasable
    -> Dict Int a
    -> (ctx -> Mono.MonoExpr -> ( Maybe Mono.MonoExpr, ctx ))
    -> Mono.MonoNode
    -> ( Counts, ctx )
    -> ( Mono.MonoNode, ( Counts, ctx ) )
rewriteNodeExprs erasing e ctorSpecs extra node st =
    let
        step ( cnt, x ) ex =
            let
                ( m1, cnt1 ) =
                    if erasing then
                        let
                            m0 =
                                setPrintType e cnt.lastRemoved ex

                            ( mr, c1 ) =
                                rewriteExpr e ctorSpecs { cnt | lastRemoved = Nothing } (Maybe.withDefault ex m0)
                        in
                        ( case mr of
                            Just _ ->
                                mr

                            Nothing ->
                                m0
                        , c1
                        )

                    else
                        ( Nothing, cnt )

                ( m2, x1 ) =
                    extra x (Maybe.withDefault ex m1)
            in
            ( case m2 of
                Just _ ->
                    m2

                Nothing ->
                    m1
            , ( cnt1, x1 )
            )

        go expr c =
            Traverse.traverseExpr step c expr
    in
    case node of
        Mono.MonoDefine expr t ->
            let
                ( expr1, c1 ) =
                    go expr st
            in
            ( Mono.MonoDefine expr1 t, c1 )

        Mono.MonoTailFunc params expr t ->
            let
                ( expr1, c1 ) =
                    go expr st
            in
            ( Mono.MonoTailFunc params expr1 t, c1 )

        Mono.MonoPortIncoming expr t ->
            let
                ( expr1, c1 ) =
                    go expr st
            in
            ( Mono.MonoPortIncoming expr1 t, c1 )

        Mono.MonoPortOutgoing expr t ->
            let
                ( expr1, c1 ) =
                    go expr st
            in
            ( Mono.MonoPortOutgoing expr1 t, c1 )

        _ ->
            ( node, st )


{-| Records the printed argument's original type as the `printType` of a direct call
of the kernel `Debug.log` or `Debug.toString`, if that type mentions an erased one
and the call has no `printType` yet. Otherwise returns `Nothing`.

`lastRemoved` gives the original type of an argument that was a call of an erased
constructor, as `Counts` describes.

-}
setPrintType : Erasable -> Maybe ( Mono.MonoExpr, Mono.MonoType ) -> Mono.MonoExpr -> Maybe Mono.MonoExpr
setPrintType e lastRemoved expr =
    case expr of
        Mono.MonoCall region ((Mono.MonoVarKernel _ _ "Debug" name _) as fn) args t ci ->
            let
                printed =
                    case ( name, args ) of
                        ( "log", [ _, value ] ) ->
                            Just value

                        ( "toString", [ value ] ) ->
                            Just value

                        _ ->
                            Nothing
            in
            case printed of
                Just value ->
                    let
                        vt =
                            case lastRemoved of
                                Just ( produced, originalType ) ->
                                    if produced == value then
                                        originalType

                                    else
                                        Mono.typeOf value

                                Nothing ->
                                    Mono.typeOf value
                    in
                    if ci.printType == Nothing && mentions e vt then
                        Just (Mono.MonoCall region fn args t { ci | printType = Just vt })

                    else
                        Nothing

                Nothing ->
                    Nothing

        _ ->
            Nothing


{-| Returns the erased form of one expression whose children are already rewritten,
or `Nothing` if it does not change, and the updated counts. A call of an erased
constructor becomes its argument, and the paths in a `MonoDestruct` or in the
decision tree of a `case` lose their steps out of erased types.
-}
rewriteExpr : Erasable -> Dict Int a -> Counts -> Mono.MonoExpr -> ( Maybe Mono.MonoExpr, Counts )
rewriteExpr e ctorSpecs cnt expr =
    case expr of
        Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) [ arg ] callType _ ->
            if Dict.member specId ctorSpecs then
                ( Just arg, { cnt | calls = cnt.calls + 1, lastRemoved = Just ( arg, callType ) } )

            else
                ( Nothing, cnt )

        Mono.MonoDestruct (Mono.MonoDestructor name path ty) inner t ->
            let
                ( path1, n ) =
                    erasePath e path 0
            in
            if n > 0 then
                ( Just (Mono.MonoDestruct (Mono.MonoDestructor name path1 ty) inner t), { cnt | steps = cnt.steps + n } )

            else
                ( Nothing, cnt )

        Mono.MonoCase label scrut decider jumps t ->
            let
                ( decider1, n ) =
                    eraseDecider e decider 0
            in
            if n > 0 then
                ( Just (Mono.MonoCase label scrut decider1 jumps t), { cnt | steps = cnt.steps + n } )

            else
                ( Nothing, cnt )

        _ ->
            ( Nothing, cnt )


{-| Returns `path` without its `MonoUnbox` steps out of erased types, and `n` increased
by the number removed.
-}
erasePath : Erasable -> Mono.MonoPath -> Int -> ( Mono.MonoPath, Int )
erasePath e path n =
    case path of
        Mono.MonoIndex i kind ty inner ->
            let
                ( inner1, n1 ) =
                    erasePath e inner n
            in
            ( Mono.MonoIndex i kind ty inner1, n1 )

        Mono.MonoField name ty inner ->
            let
                ( inner1, n1 ) =
                    erasePath e inner n
            in
            ( Mono.MonoField name ty inner1, n1 )

        Mono.MonoUnbox ty inner ->
            let
                ( inner1, n1 ) =
                    erasePath e inner n
            in
            if isErasable e (Mono.getMonoPathType inner) then
                ( inner1, n1 + 1 )

            else
                ( Mono.MonoUnbox ty inner1, n1 )

        Mono.MonoRoot _ _ ->
            ( path, n )


{-| Returns a decision tree's path without its `DtUnbox` steps out of erased types, and
`n` increased by the number removed.
-}
eraseDtPath : Erasable -> Mono.MonoDtPath -> Int -> ( Mono.MonoDtPath, Int )
eraseDtPath e path n =
    case path of
        Mono.DtIndex i kind ty inner ->
            let
                ( inner1, n1 ) =
                    eraseDtPath e inner n
            in
            ( Mono.DtIndex i kind ty inner1, n1 )

        Mono.DtUnbox ty inner ->
            let
                ( inner1, n1 ) =
                    eraseDtPath e inner n
            in
            if isErasable e (Mono.dtPathType inner) then
                ( inner1, n1 + 1 )

            else
                ( Mono.DtUnbox ty inner1, n1 )

        Mono.DtRoot _ _ ->
            ( path, n )


{-| Returns a decision tree with the paths of its tests changed as `eraseDtPath` does,
and `n` increased by the number of steps removed. The value of a leaf is not looked
at.
-}
eraseDecider : Erasable -> Mono.Decider a -> Int -> ( Mono.Decider a, Int )
eraseDecider e decider n =
    case decider of
        Mono.Leaf _ ->
            ( decider, n )

        Mono.Chain tests success failure ->
            let
                ( tests1, n1 ) =
                    NE.foldr
                        (\( p, test ) ( acc, k ) ->
                            let
                                ( p1, k1 ) =
                                    eraseDtPath e p k
                            in
                            ( ( p1, test ) :: acc, k1 )
                        )
                        ( [], n )
                        tests

                ( success1, n2 ) =
                    eraseDecider e success n1

                ( failure1, n3 ) =
                    eraseDecider e failure n2
            in
            case tests1 of
                first :: rest ->
                    ( Mono.Chain (NE.Nonempty first rest) success1 failure1, n3 )

                [] ->
                    ( decider, n )

        Mono.FanOut path edges fallback ->
            let
                ( path1, n1 ) =
                    eraseDtPath e path n

                ( edges1, n2 ) =
                    NE.foldr
                        (\( test, d ) ( acc, k ) ->
                            let
                                ( d1, k1 ) =
                                    eraseDecider e d k
                            in
                            ( ( test, d1 ) :: acc, k1 )
                        )
                        ( [], n1 )
                        edges

                ( fallback1, n3 ) =
                    eraseDecider e fallback n2
            in
            case edges1 of
                first :: rest ->
                    ( Mono.FanOut path1 (NE.Nonempty first rest) fallback1, n3 )

                [] ->
                    ( decider, n )



-- ====== CHECK (MONO_031) ======


{-| Checks that the nodes of a graph no longer mention the types its
`repr.erasedKeys` lists, and returns one message for each node that does. The types
looked at are those of `Traverse.anyNodeType`, so a call's `printType`, which keeps
an erased type on purpose, is not among them.
-}
check : Mono.MonoGraph -> List String
check (Mono.MonoGraph g) =
    let
        e : Erasable
        e =
            Mono.layoutMapFoldl (\key _ acc -> erasableInsert key Mono.MUnit acc) emptyErasable g.repr.erasedKeys
    in
    if erasableIsEmpty e then
        []

    else
        Array.foldl
            (\maybeNode ( acc, i ) ->
                case maybeNode of
                    Just node ->
                        if Traverse.anyNodeType (mentions e) node then
                            ( ("MONO_031 violation (spec " ++ String.fromInt i ++ "): a type still mentions an erased wrapper") :: acc, i + 1 )

                        else
                            ( acc, i + 1 )

                    Nothing ->
                        ( acc, i + 1 )
            )
            ( [], 0 )
            g.nodes
            |> Tuple.first
            |> List.reverse
