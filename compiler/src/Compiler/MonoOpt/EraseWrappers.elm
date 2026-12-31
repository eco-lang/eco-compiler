module Compiler.MonoOpt.EraseWrappers exposing
    ( EraseStats, choiceStats, renderStats
    , Options, Plan, CtorSpec, ctorSpecOf, plan, planNothing
    , State, startState, rewriteNode
    , Erasable, erasableFromList, erasableSize, erasableIsEmpty, isErasable, eraseType, eraseTypeMaybe, mentions
    )

{-| A type that only wraps another, such as `type Id = Id String`, need not cost a
heap object. This module erases such types from a monomorphized program, so that a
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
  - it contains itself through wrappers, as in `type T = T (List T)`, where erasing
    would make the type infinite. This follows from the declarations alone;
  - it erases to an Int, Float or Char and `allowUnboxed` is off. Such a payload is held
    raw where the wrapper was a boxed value.

Where a value of the type goes in the program is no reason
(`Compiler.MonoOpt.RepresentationChoice.conflicts`).

**Rewriting.** `rewriteNode` changes one node, and `Compiler.MonoOpt.EraseWrappersRun` a whole graph. A call of an erased constructor with its argument becomes the argument,
and a path loses its `MonoUnbox` or `DtUnbox` steps out of an erased type. An
erased constructor's node becomes the identity function at the same SpecId, so
references to it, as in `List.map Id`, stay valid.

**Printing.** `Debug.log` and `Debug.toString` must still print the constructor.
A direct call of one whose printed argument has a type that mentions an erased
one keeps the original type in its `printType`, and the graph's `repr` keeps the
original constructor shapes.

@docs EraseStats, choiceStats, renderStats
@docs Options, Plan, CtorSpec, ctorSpecOf, plan, planNothing
@docs State, startState, rewriteNode
@docs Erasable, erasableFromList, erasableSize, erasableIsEmpty, isErasable, eraseType, eraseTypeMaybe, mentions

-}

import Compiler.Core.Id as Id
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Kernel.Visibility as Visibility
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.KernelVisible as KernelVisible
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash exposing (Hashed)
import Kv exposing (Kv)
import Set exposing (Set)


{-| The counts of one choice of wrappers to erase and of the rewrite that followed.

`erasedCtors` counts the type constructors with an erased instantiation. `erasedKeys` and the
`excluded` fields count instantiations: `erasedKeys` those erased, and each `excluded` field
those left alone for its reason and for none of the `excluded` fields before it. The reason
of `excludedUnboxed` is a payload held raw.

-}
type alias EraseStats =
    { erasedCtors : Int
    , erasedKeys : Int
    , excludedKv : Int
    , excludedCycle : Int
    , excludedUnboxed : Int
    , ctorCallsRemoved : Int
    , unboxStepsRemoved : Int
    }


{-| Statistics with every count at zero.
-}
emptyStats : EraseStats
emptyStats =
    { erasedCtors = 0, erasedKeys = 0, excludedKv = 0, excludedCycle = 0, excludedUnboxed = 0, ctorCallsRemoved = 0, unboxStepsRemoved = 0 }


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
        ++ ", cyclic "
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



-- ====== CHOOSING ======


{-| What `choose` decided: the erasure, the type constructors with an erased
instantiation, and how many instantiations were left alone for each reason, as
in `EraseStats`.
-}
type alias Choice =
    { erasable : Erasable
    , ctors : Set CtorKey
    , excludedKv : Int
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
Char may be erased.
-}
type alias Options =
    { allowUnboxed : Bool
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

        notKv =
            Dict.filter (\( home, name ) _ -> not (Visibility.isKernelOwned home name)) groups0
                |> keepInstances (\key _ -> not (KernelVisible.isVisibleInstance kv key))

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
            toErasable
                (if opts.allowUnboxed then
                    acyclic

                 else
                    dropUnboxed acyclic
                )

        erasedCtors =
            Dict.filter (\_ insts -> List.any (\( key, _ ) -> isErasable erasable key) insts) acyclic
                |> Dict.keys
                |> Set.fromList
    in
    { erasable = erasable
    , ctors = erasedCtors
    , excludedKv = countInstances groups0 - countInstances notKv
    , excludedCycle = countInstances notKv - countInstances acyclic
    , excludedUnboxed = countInstances acyclic - erasableSize erasable
    }



-- ====== THE PASS ======


{-| What is to be erased from a graph, decided before any node is changed.

`ctorSpecs` holds the constructors of erased types that have a node, by SpecId. It is asked only when something is
erased. Each has its home module, its shape and the type it builds. `ctorShapes` is the
graph's table of constructor shapes as it will be after the erasure.

-}
type alias Plan =
    { erasable : Erasable
    , choice : Choice
    , ctorSpecs : Reads.SpecTable CtorSpec
    , ctorShapes : Mono.LayoutMap (List Mono.CtorShape)
    }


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


{-| Decides what to erase, by the rules of the module docstring, from the constructor shapes of the program. `kv` must
have been taken from the same program. `ctors` has the constructors among its nodes. They decide nothing: the plan keeps
those of the erased types.
-}
plan :
    Options
    -> KernelVisible.KvSet
    -> Mono.LayoutMap (List Mono.CtorShape)
    -> Reads.SpecTable CtorSpec
    -> Plan
plan opts kv ctorShapes ctors =
    let
        choice =
            choose opts kv ctorShapes

        e =
            choice.erasable
    in
    if erasableIsEmpty e then
        { erasable = e, choice = choice, ctorSpecs = ctors, ctorShapes = ctorShapes }

    else
        { erasable = e
        , choice = choice
        , ctorSpecs =
            Reads.derive
                (\_ (( _, _, built ) as ctor) ->
                    if isErasable e built then
                        Reads.Known ctor

                    else
                        Reads.Absent
                )
                ctors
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


{-| Returns the plan that erases nothing from a program with the constructor shapes
`ctorShapes` and the constructors `ctors`.
-}
planNothing : Mono.LayoutMap (List Mono.CtorShape) -> Reads.SpecTable CtorSpec -> Plan
planNothing ctorShapes ctors =
    { erasable = emptyErasable
    , choice = { erasable = emptyErasable, ctors = Set.empty, excludedKv = 0, excludedCycle = 0, excludedUnboxed = 0 }
    , ctorSpecs = ctors
    , ctorShapes = ctorShapes
    }


{-| Returns the statistics of a choice, with the counts of what was erased still 0.
-}
choiceStats : Choice -> EraseStats
choiceStats choice =
    { emptyStats | excludedKv = choice.excludedKv, excludedCycle = choice.excludedCycle, excludedUnboxed = choice.excludedUnboxed }


{-| What is passed on from node to node: the first lambda index still free, what the erasure has done, the context of
the extra step, and the erased forms of types that have been worked out.
-}
type alias State ctx =
    { nextLambda : Int
    , counts : Counts
    , extra : ctx
    , memo : EraseMemo
    }


{-| Returns the state before the first node, with the first free lambda index and the context of the extra step.
-}
startState : Int -> ctx -> State ctx
startState nextLambda extra =
    { nextLambda = nextLambda
    , counts = { calls = 0, steps = 0, lastRemoved = Nothing, notes = Reads.noNotes }
    , extra = extra
    , memo = Kv.empty
    }


{-| Rewrites the node `specId` by the plan, and lets another rewrite, `extra`, share the traversal. `ownType` is the
type of `specId` in the registry. `Nothing` means that the node stays as it is.

The node of an erased constructor becomes the identity function on the payload.
In any other node that mentions an erased type the expressions are rewritten
bottom-up, with `extra` run on each after the erasure's own step, and the types are
erased afterwards. `extra` therefore sees types from before the erasure, and has
to apply `eraseType` to one it looks up.

A node that mentions no erased type is traversed only if `extraTouches` gives
`True` for it, and then only `extra` is run on it. `extra` is not run on the identity functions.

-}
rewriteNode :
    Plan
    -> (Mono.MonoNode -> Bool)
    -> (ctx -> Mono.MonoExpr -> ( Maybe Mono.MonoExpr, ctx ))
    -> Mono.MonoType
    -> Mono.SpecId
    -> Mono.MonoNode
    -> State ctx
    -> Reads.Noted ( Maybe Mono.MonoNode, State ctx )
rewriteNode p extraTouches extra ownType specId node st =
    let
        e : Erasable
        e =
            p.erasable

        erasing : Bool
        erasing =
            not (erasableIsEmpty e)

        eraseTypes : Mono.MonoNode -> ( Mono.MonoNode, EraseMemo )
        eraseTypes changed =
            Tuple.mapFirst (Maybe.withDefault changed) (Traverse.mapNodeTypesMaybe (eraseTypeMemo e) st.memo changed)

        expressions : () -> Reads.Noted ( Maybe Mono.MonoNode, State ctx )
        expressions () =
            let
                counts : Counts
                counts =
                    st.counts

                mentionsErased : Bool
                mentionsErased =
                    erasing && Traverse.anyNodeType (mentions e) node
            in
            if mentionsErased || extraTouches node then
                let
                    ( node1, ( counts1, extra1 ) ) =
                        rewriteNodeExprs mentionsErased e p.ctorSpecs extra node ( { counts | notes = Reads.noNotes }, st.extra )

                    ( node2, memo1 ) =
                        if mentionsErased then
                            eraseTypes node1

                        else
                            ( node1, st.memo )
                in
                Reads.noted counts1.notes ( Just node2, { st | counts = counts1, extra = extra1, memo = memo1 } )

            else
                Reads.noted Reads.noNotes ( Nothing, st )
    in
    if not erasing then
        expressions ()

    else
        case Reads.ofSpec specId p.ctorSpecs of
            Reads.Known ( home, shape, _ ) ->
                let
                    -- From the registry, to agree with the SpecId's entry there: the
                    -- shape can hold other ids for its type variables.
                    payload : Mono.MonoType
                    payload =
                        case ownType of
                            Mono.MFunction _ [ par ] _ ->
                                Hash.value par

                            _ ->
                                List.head shape.fieldTypes |> Maybe.withDefault Mono.MUnit

                    ( node1, memo1 ) =
                        eraseTypes (identityNode home payload st.nextLambda)
                in
                Reads.noted Reads.noNotes ( Just node1, { st | nextLambda = st.nextLambda + 1, memo = memo1 } )

            Reads.Absent ->
                expressions ()

            Reads.NotLoaded miss ->
                Reads.noted (Reads.note miss Reads.noNotes) ( Nothing, st )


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


{-| How many constructor calls and unbox steps the erasure has removed, and what it asked for in this node and is not
loaded.

`lastRemoved` is set when the latest step of the traversal removed a constructor
call. It holds the argument that took the call's place and the type of the call,
which `setPrintType` needs.

-}
type alias Counts =
    { calls : Int, steps : Int, lastRemoved : Maybe ( Mono.MonoExpr, Mono.MonoType ), notes : Reads.Notes }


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
    -> Reads.SpecTable CtorSpec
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
rewriteExpr : Erasable -> Reads.SpecTable CtorSpec -> Counts -> Mono.MonoExpr -> ( Maybe Mono.MonoExpr, Counts )
rewriteExpr e ctorSpecs cnt expr =
    case expr of
        Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) [ arg ] callType _ ->
            case Reads.ofSpec specId ctorSpecs of
                Reads.Known _ ->
                    ( Just arg, { cnt | calls = cnt.calls + 1, lastRemoved = Just ( arg, callType ) } )

                Reads.Absent ->
                    ( Nothing, cnt )

                Reads.NotLoaded miss ->
                    ( Nothing, { cnt | notes = Reads.note miss cnt.notes } )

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
