module Compiler.Type.SolverRoots exposing
    ( AllSchemeRoots, SchemeRootsForDef
    , normalizeNodeVars, normalizeAnnotationVars, normalizeAllSchemeRoots
    , extractBinderRootsFromInferred
    , stampArrowRoots, stampArrowRootsInAnnotation
    , stampAndInternNodes
    )

{-| Code that runs after the type checker needs to know which type variables,
and which function arrows, the solver proved to be the same, but the solver's
union-find store does not outlive the type check. This module reads a snapshot
of that store, taken after solving, and records those answers in data that
does outlive it.

The store and its terms, _point_, _class_ and _root_, are described in
`Compiler.IR.Typed.TypeVars`, and the snapshot in `Compiler.Type.SolverSnapshot`.
Unifying two variables usually puts them in one class, but one holding an alias,
for example, can stay in a class of its own. The variables of a class resolve to
one root, so replacing every variable by its root gives each class one identity.
A root is a point of the store the snapshot was taken from, so roots of
different stores cannot be compared.

The module produces three kinds of result from a snapshot.

  - Variables replaced by their roots, by `normalizeNodeVars` and
    `normalizeAnnotationVars`.
  - _Scheme roots_: for one definition, type variable names of its
    annotation, each mapped to a `Vars.RootedVar`, which is a root together
    with the super-type read from that root's content.
    `normalizeAllSchemeRoots` builds them from variables already known by
    name, and `extractBinderRootsFromInferred` finds them by walking an
    annotation's type.
  - _Arrow root stamps_: where the lockstep walk matches a function arrow with
    a function type of the solver, `stampArrowRoots` writes into the arrow's
    slot the index of the root of the variable the arrow is matched with, as a
    `TypeIds.SolverRoot`. Arrows stamped from variables of the same root get
    the same index. A stamped arrow whose variable's root holds an alias gets
    the alias's root, not that of the function type the alias expands to, so
    two arrows the solver unified can get different indices.
    `Compiler.Core.TypeIds.ArrowSlot` says what the index means, and that it
    means something only together with its module.
    `stampAndInternNodes` stamps a module's node types the same way and
    interns each stamped type (`Compiler.IR.Typed.TypeIntern`), giving the ids
    that `Compiler.IR.Typed.TypeTable.fromIds` can start a type table from.

`extractBinderRootsFromInferred` and the stamping rest on a _lockstep walk_,
which descends a `Can.Type` and a solver variable together, matching the type's
children with the children of the structure at the variable's root, or, where
that root holds an alias, of the structure the alias expands to. A type variable
is matched with whatever root it meets. A type that is not an alias can otherwise
be followed only where it has the shape of the solver's structure; the names of
types are not compared. Where the two differ, for example because the kinds of
type differ, a record field is missing from the structure, a child of the type has no
counterpart among the structure's children, or there is no structure, the walk
goes no further down that branch: it records no scheme roots there, and the
stamp leaves that part of the type as it was, so its arrows keep the slot they
had. An exception, a `Holey` alias whose arguments do not match the solver's in
number, is given at `stampArrowRoots`. Of a `Filled` alias only the body is
walked, with the alias's own variable. Of a `Holey` alias only the arguments are
walked, against the arguments of the solver's alias.

@docs AllSchemeRoots, SchemeRootsForDef
@docs normalizeNodeVars, normalizeAnnotationVars, normalizeAllSchemeRoots
@docs extractBinderRootsFromInferred
@docs stampArrowRoots, stampArrowRootsInAnnotation
@docs stampAndInternNodes

-}

import Array exposing (Array)
import Compiler.Core.Name as Name
import Compiler.Core.TypeIds as TypeIds
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.TypeIntern as TypeIntern
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Type.SolverSnapshot as SolverSnapshot exposing (SolverState)
import Dict exposing (Dict)


{-| The scheme roots of one definition: type variable names of its annotation,
each mapped to a root and that root's super-type. A name can be missing, such as
one the lockstep walk did not reach.

This is a name for a `Dict`, not a new type, so nothing checks that its keys are
the variables of any annotation or that its roots come from one store.

-}
type alias SchemeRootsForDef =
    Dict Name.Name Vars.RootedVar


{-| The scheme roots of a module's definitions, keyed by definition name.

This is a name for a `Dict`, not a new type.

-}
type alias AllSchemeRoots =
    Dict Name.Name SchemeRootsForDef


{-| Returns the super-type in the content of `rootVar`'s cell when that content
is a `FlexSuper` or a `RigidSuper`, and `Nothing` otherwise, which includes a
`rootVar` that is not a root of `state` or is outside it. The answer is read
from the solver, not from the name of any variable.
-}
superOfRoot : SolverState -> Vars.Variable -> Maybe Vars.SuperType
superOfRoot state rootVar =
    let
        (Vars.Pt rootIdx) =
            rootVar
    in
    case lookupContent state rootIdx of
        Just (Vars.FlexSuper s _) ->
            Just s

        Just (Vars.RigidSuper s _) ->
            Just s

        _ ->
            Nothing


{-| Returns the root of `var`'s class together with the super-type recorded on
that root.
-}
rootedVarOf : SolverState -> Vars.Variable -> Vars.RootedVar
rootedVarOf state var =
    let
        rootVar =
            SolverSnapshot.resolveVariable state var
    in
    { var = rootVar, super = superOfRoot state rootVar }


{-| Replaces each variable in `nodeVars` by the root of its class, and keeps
each `Nothing`.
-}
normalizeNodeVars : SolverState -> Array (Maybe Vars.Variable) -> Array (Maybe Vars.Variable)
normalizeNodeVars state nodeVars =
    Array.map (Maybe.map (SolverSnapshot.resolveVariable state)) nodeVars


{-| Replaces each variable in `annotationVars` by the root of its class.
-}
normalizeAnnotationVars : SolverState -> Dict Name.Name Vars.Variable -> Dict Name.Name Vars.Variable
normalizeAnnotationVars state annotationVars =
    Dict.map (\_ var -> SolverSnapshot.resolveVariable state var) annotationVars


{-| Builds scheme roots from variables already known by name: for each
definition in `allRoots`, each type variable name's variable is replaced by
its root and that root's super-type.
-}
normalizeAllSchemeRoots : SolverState -> Dict Name.Name (Dict Name.Name Vars.Variable) -> AllSchemeRoots
normalizeAllSchemeRoots state allRoots =
    Dict.map
        (\_ schemeRoots ->
            Dict.map (\_ var -> rootedVarOf state var) schemeRoots
        )
        allRoots


{-| Returns the scheme roots of a definition, found by a lockstep walk of its
annotation's type against `annotVar`, the solver variable whose structure that
type is expected to share.

A `TVar` the walk reaches maps its name to the root it is matched with. A record
type matched with a `Record1` maps its extension name, if it has one, to the root
of the `Record1`'s extension point. Where that extension is itself a record, this
is the root of that record and not of the variable at the end of the chain. A
name met more than once keeps the root met last. A variable the walk cannot reach
is missing from the result, and the result is empty when the annotation
quantifies no variables.

-}
extractBinderRootsFromInferred :
    SolverState
    -> Can.Annotation Name.Name
    -> Vars.Variable
    -> SchemeRootsForDef
extractBinderRootsFromInferred state (Can.Forall freeVars tipe) annotVar =
    if Dict.isEmpty freeVars then
        Dict.empty

    else
        let
            rootVar =
                SolverSnapshot.resolveVariable state annotVar
        in
        walkTypeForBinders state tipe rootVar Dict.empty


{-| Adds to `acc` the scheme roots found by a lockstep walk of `canType`
against `var`.

A record is matched only against the fields of one `Record1`, by name, so a
field the solver holds further along the record's extension chain is not walked.

-}
walkTypeForBinders :
    SolverState
    -> Can.Type Name.Name
    -> Vars.Variable
    -> SchemeRootsForDef
    -> SchemeRootsForDef
walkTypeForBinders state canType var acc =
    let
        rootVar =
            SolverSnapshot.resolveVariable state var

        (Vars.Pt rootIdx) =
            rootVar
    in
    case canType of
        Can.TVar name ->
            Dict.insert name { var = rootVar, super = superOfRoot state rootVar } acc

        Can.TLambda _ argType resType ->
            case lookupFlatType state rootIdx of
                Just (Vars.Fun1 argVar resVar) ->
                    acc
                        |> walkTypeForBinders state argType argVar
                        |> walkTypeForBinders state resType resVar

                _ ->
                    acc

        Can.TType _ _ args ->
            case lookupFlatType state rootIdx of
                Just (Vars.App1 _ _ childVars) ->
                    walkTypeListForBinders state args childVars acc

                _ ->
                    acc

        Can.TRecord fields maybeExt ->
            case lookupFlatType state rootIdx of
                Just (Vars.Record1 fieldVars extVar) ->
                    let
                        accAfterFields =
                            Dict.foldl
                                (\fieldName (Can.FieldType _ fieldType) a ->
                                    case Dict.get fieldName fieldVars of
                                        Just fieldVar ->
                                            walkTypeForBinders state fieldType fieldVar a

                                        Nothing ->
                                            a
                                )
                                acc
                                fields
                    in
                    case maybeExt of
                        Just extName ->
                            Dict.insert extName (rootedVarOf state extVar) accAfterFields

                        Nothing ->
                            accAfterFields

                _ ->
                    acc

        Can.TTuple a b rest ->
            case lookupFlatType state rootIdx of
                Just (Vars.Tuple1 aVar bVar restVars) ->
                    acc
                        |> walkTypeForBinders state a aVar
                        |> walkTypeForBinders state b bVar
                        |> (\acc2 ->
                                case ( rest, restVars ) of
                                    ( Just c, Just cVar ) ->
                                        walkTypeForBinders state c cVar acc2

                                    _ ->
                                        acc2
                           )

                _ ->
                    acc

        Can.TUnit ->
            acc

        Can.TAlias _ _ _ (Can.Filled innerType) ->
            -- The filled body is the type the alias's own variable stands for.
            walkTypeForBinders state innerType var acc

        Can.TAlias _ _ args (Can.Holey _) ->
            -- The holey body's variables are the alias's parameters, not the
            -- annotation's, so only the arguments are walked.
            case lookupContent state rootIdx of
                Just (Vars.Alias _ _ solverAliasArgs _) ->
                    List.foldl
                        (\( ( _, canArg ), ( _, solverVar ) ) a ->
                            walkTypeForBinders state canArg solverVar a
                        )
                        acc
                        (List.map2 Tuple.pair args solverAliasArgs)

                _ ->
                    acc


{-| Returns `canType` with the slot of each function arrow that a lockstep walk
against `var` matches with a `Fun1` set to `TypeIds.SolverRoot` of the index of
the arrow's root.

A stamped arrow's index is that of the root of the variable it is matched with,
so arrows stamped from variables of the same root get the same index. Where that
root holds an alias, the `Fun1` is found by following the alias, but the index
is still the alias's root, so two arrows the solver unified can get different
indices. An arrow not matched with a `Fun1` keeps the slot it had. Within a
record, only the fields of one `Record1` are matched, by name, so a field the
solver holds further along the record's extension chain is not stamped. Of a
`Filled` alias only the body is stamped, not the arguments. Of a `Holey` alias
only the arguments are stamped, paired by position with the arguments of the
solver's alias; if the two lists differ in length, the arguments beyond the
shorter one are dropped from the result.

The index means something only together with the module whose solve produced
it, as `Compiler.Core.TypeIds.ArrowSlot` describes.

-}
stampArrowRoots : SolverState -> Can.Type Name.Name -> Vars.Variable -> Can.Type Name.Name
stampArrowRoots state canType var =
    let
        rootVar =
            SolverSnapshot.resolveVariable state var

        (Vars.Pt rootIdx) =
            rootVar
    in
    case canType of
        Can.TVar _ ->
            canType

        Can.TLambda _ argType resType ->
            case lookupFlatType state rootIdx of
                Just (Vars.Fun1 argVar resVar) ->
                    Can.TLambda (TypeIds.SolverRoot rootIdx)
                        (stampArrowRoots state argType argVar)
                        (stampArrowRoots state resType resVar)

                _ ->
                    canType

        Can.TType home name args ->
            case lookupFlatType state rootIdx of
                Just (Vars.App1 _ _ childVars) ->
                    Can.TType home name (stampArrowRootsList state args childVars)

                _ ->
                    canType

        Can.TRecord fields maybeExt ->
            case lookupFlatType state rootIdx of
                Just (Vars.Record1 fieldVars _) ->
                    Can.TRecord
                        (Dict.map
                            (\fieldName (Can.FieldType idx fieldType) ->
                                case Dict.get fieldName fieldVars of
                                    Just fieldVar ->
                                        Can.FieldType idx (stampArrowRoots state fieldType fieldVar)

                                    Nothing ->
                                        Can.FieldType idx fieldType
                            )
                            fields
                        )
                        maybeExt

                _ ->
                    canType

        Can.TTuple a b rest ->
            case lookupFlatType state rootIdx of
                Just (Vars.Tuple1 aVar bVar restVars) ->
                    Can.TTuple
                        (stampArrowRoots state a aVar)
                        (stampArrowRoots state b bVar)
                        (case ( rest, restVars ) of
                            ( Just c, Just cVar ) ->
                                Just (stampArrowRoots state c cVar)

                            _ ->
                                rest
                        )

                _ ->
                    canType

        Can.TUnit ->
            canType

        Can.TAlias home name args (Can.Filled innerType) ->
            -- The filled body is the type the alias's own variable stands for.
            Can.TAlias home name args (Can.Filled (stampArrowRoots state innerType var))

        Can.TAlias home name args (Can.Holey innerType) ->
            case lookupContent state rootIdx of
                Just (Vars.Alias _ _ solverAliasArgs _) ->
                    Can.TAlias home
                        name
                        (List.map2
                            (\( argName, canArg ) ( _, solverVar ) -> ( argName, stampArrowRoots state canArg solverVar ))
                            args
                            solverAliasArgs
                        )
                        (Can.Holey innerType)

                _ ->
                    canType


{-| Stamps each type in `types` as `stampArrowRoots` does, against the variable
at the same position in `vars`. Types beyond the end of `vars` are returned
unstamped.
-}
stampArrowRootsList : SolverState -> List (Can.Type Name.Name) -> List Vars.Variable -> List (Can.Type Name.Name)
stampArrowRootsList state types vars =
    case ( types, vars ) of
        ( t :: ts, v :: vs ) ->
            stampArrowRoots state t v :: stampArrowRootsList state ts vs

        _ ->
            types


{-| Returns the annotation with its type stamped as `stampArrowRoots` stamps a
type, against `annotVar`. The quantified names are unchanged.
-}
stampArrowRootsInAnnotation : SolverState -> Can.Annotation Name.Name -> Vars.Variable -> Can.Annotation Name.Name
stampArrowRootsInAnnotation state (Can.Forall freeVars tipe) annotVar =
    Can.Forall freeVars (stampArrowRoots state tipe annotVar)


{-| Adds to `acc` the scheme roots found by walking each type in `types`
against the variable at the same position in `vars`, as far as both lists go.
-}
walkTypeListForBinders :
    SolverState
    -> List (Can.Type Name.Name)
    -> List Vars.Variable
    -> SchemeRootsForDef
    -> SchemeRootsForDef
walkTypeListForBinders state types vars acc =
    case ( types, vars ) of
        ( t :: ts, v :: vs ) ->
            walkTypeListForBinders state ts vs (walkTypeForBinders state t v acc)

        _ ->
            acc


{-| Returns the content of the descriptor in the cell at `rootIdx`, or
`Nothing` when that cell is a `Chain` or `rootIdx` is outside `state`.
-}
lookupContent : SolverState -> Int -> Maybe Vars.Content
lookupContent state rootIdx =
    case Array.get rootIdx state.cells of
        Just (Vars.Root _ props) ->
            Just props.content

        _ ->
            Nothing


{-| Returns the structure held at `rootIdx`, following an alias to the root of
its expansion as many times as it takes. Returns `Nothing` when the content
reached is neither a structure nor an alias, or when a cell reached is a
`Chain` or outside `state`.
-}
lookupFlatType : SolverState -> Int -> Maybe Vars.FlatType
lookupFlatType state rootIdx =
    case lookupContent state rootIdx of
        Just (Vars.Structure flatType) ->
            Just flatType

        Just (Vars.Alias _ _ _ innerVar) ->
            let
                (Vars.Pt innerIdx) =
                    SolverSnapshot.resolveVariable state innerVar
            in
            lookupFlatType state innerIdx

        _ ->
            Nothing


-- STAMPING AND INTERNING


{-| The state of `stampAndInternNodes`: the module's interned types, and what has
been stamped so far.

`memo` is indexed by root variable. Each entry `( input, stamped, id )` holds a
type given for that variable, the stamped type made from it, and the stamped
type's interned id.

-}
type alias StampIntern =
    { types : TypeIntern.Types
    , memo : Array (List ( Can.Type Name.Name, Can.Type Name.Name, Int ))
    }


{-| Returns the node types with each one that has a variable stamped as
`stampArrowRoots` stamps it, and the `TypeIds` the typed-graph encoder interns
into. That holds the interned stamped types, and for each root variable the
types stamped against it with their ids, the parts of a node's type included. A
type without a variable is returned as it is and is not interned.

A type equal to one already stamped against the same root of `state` is not
stamped again: it gets the stamped type and the id made then. Stamping depends
only on the type and the variable's root, so the result is the one
`stampArrowRoots` would give.

-}
stampAndInternNodes : SolverState -> Array (Maybe (Can.Type Name.Name)) -> Array (Maybe Vars.Variable) -> ( Array (Maybe (Can.Type Name.Name)), TypeIntern.TypeIds )
stampAndInternNodes state nodeTypes nodeVars =
    let
        ( revOut, st ) =
            Array.foldl
                (\maybeType ( ( i, acc ), s ) ->
                    case ( maybeType, Maybe.withDefault Nothing (Array.get i nodeVars) ) of
                        ( Just t, Just v ) ->
                            let
                                ( out, _, s1 ) =
                                    stampIntern state t v s
                            in
                            ( ( i + 1, Just out :: acc ), s1 )

                        _ ->
                            ( ( i + 1, maybeType :: acc ), s )
                )
                ( ( 0, [] ), { types = TypeIntern.emptyTypes, memo = Array.repeat (Array.length state.cells) [] } )
                nodeTypes
    in
    ( Array.fromList (List.reverse (Tuple.second revOut))
    , { types = st.types, byVar = Array.map (List.map (\( _, out, gid ) -> ( out, gid ))) st.memo }
    )


{-| Returns the stamped type and id of the first of `entries` stamped from a
type equal to `t`.
-}
memoFind : Can.Type Name.Name -> List ( Can.Type Name.Name, Can.Type Name.Name, Int ) -> Maybe ( Can.Type Name.Name, Int )
memoFind t entries =
    case entries of
        [] ->
            Nothing

        ( input, out, gid ) :: rest ->
            if input == t then
                Just ( out, gid )

            else
                memoFind t rest


{-| Returns `stampArrowRoots state canType var`, its interned id, and the state
with it interned and, where the variable's root has a cell, remembered for it.
-}
stampIntern : SolverState -> Can.Type Name.Name -> Vars.Variable -> StampIntern -> ( Can.Type Name.Name, Int, StampIntern )
stampIntern state canType var st =
    let
        (Vars.Pt rootIdx) =
            SolverSnapshot.resolveVariable state var
    in
    case memoFind canType (Maybe.withDefault [] (Array.get rootIdx st.memo)) of
        Just ( out, gid ) ->
            ( out, gid, st )

        Nothing ->
            let
                ( out, gid, st1 ) =
                    stampInternMiss state canType rootIdx var st
            in
            -- A root past the store's end (one with no cell) is not remembered.
            case Array.get rootIdx st1.memo of
                Just entries ->
                    ( out, gid, { st1 | memo = Array.set rootIdx (( canType, out, gid ) :: entries) st1.memo } )

                Nothing ->
                    ( out, gid, st1 )


{-| Returns `t`, a type the stamping leaves as it is, with its interned id and
the state with it interned structurally.
-}
plain : Can.Type Name.Name -> StampIntern -> ( Can.Type Name.Name, Int, StampIntern )
plain t st =
    let
        ( gid, types1 ) =
            TypeIntern.internType t st.types
    in
    ( t, gid, { st | types = types1 } )


{-| Returns `out`, a stamped type whose row (its children's ids) is `r`, with
the id of `r` and the state with `r` interned.
-}
row : TypeIntern.Row -> Can.Type Name.Name -> StampIntern -> ( Can.Type Name.Name, Int, StampIntern )
row r out st =
    let
        ( gid, types1 ) =
            TypeIntern.internRow r st.types
    in
    ( out, gid, { st | types = types1 } )


{-| Stamps and interns `canType` against the variable `var`, whose root has
index `rootIdx` and nothing remembered for `canType`: each case stamps as the
same case of `stampArrowRoots` does, and interns the stamped node from its
children's ids. A part `stampArrowRoots` leaves as it is is interned
structurally.
-}
stampInternMiss : SolverState -> Can.Type Name.Name -> Int -> Vars.Variable -> StampIntern -> ( Can.Type Name.Name, Int, StampIntern )
stampInternMiss state canType rootIdx var st =
    case canType of
        Can.TVar n ->
            row (TypeIntern.RVar n) canType st

        Can.TLambda _ argType resType ->
            case lookupFlatType state rootIdx of
                Just (Vars.Fun1 argVar resVar) ->
                    let
                        ( a, ia, st1 ) =
                            stampIntern state argType argVar st

                        ( r, ir, st2 ) =
                            stampIntern state resType resVar st1

                        slot =
                            TypeIds.SolverRoot rootIdx
                    in
                    row (TypeIntern.RLambda slot ia ir) (Can.TLambda slot a r) st2

                _ ->
                    plain canType st

        Can.TType home name args ->
            case lookupFlatType state rootIdx of
                Just (Vars.App1 _ _ childVars) ->
                    let
                        ( outArgs, ids, st1 ) =
                            stampInternList state args childVars st
                    in
                    row (TypeIntern.RType home name ids) (Can.TType home name outArgs) st1

                _ ->
                    plain canType st

        Can.TRecord fields maybeExt ->
            case lookupFlatType state rootIdx of
                Just (Vars.Record1 fieldVars _) ->
                    let
                        ( ( outFields, revIds ), st1 ) =
                            Dict.foldl
                                (\fieldName (Can.FieldType idx fieldType) ( ( accF, accI ), s ) ->
                                    let
                                        ( ft, fid, s1 ) =
                                            case Dict.get fieldName fieldVars of
                                                Just fieldVar ->
                                                    stampIntern state fieldType fieldVar s

                                                Nothing ->
                                                    plain fieldType s
                                    in
                                    ( ( Dict.insert fieldName (Can.FieldType idx ft) accF, ( fieldName, idx, fid ) :: accI ), s1 )
                                )
                                ( ( Dict.empty, [] ), st )
                                fields
                    in
                    row (TypeIntern.RRecord (List.reverse revIds) maybeExt) (Can.TRecord outFields maybeExt) st1

                _ ->
                    plain canType st

        Can.TTuple a b rest ->
            case lookupFlatType state rootIdx of
                Just (Vars.Tuple1 aVar bVar restVars) ->
                    let
                        ( oa, ia, st1 ) =
                            stampIntern state a aVar st

                        ( ob, ib, st2 ) =
                            stampIntern state b bVar st1
                    in
                    case ( rest, restVars ) of
                        ( Just c, Just cVar ) ->
                            let
                                ( oc, ic, st3 ) =
                                    stampIntern state c cVar st2
                            in
                            row (TypeIntern.RTuple ia ib (Just ic)) (Can.TTuple oa ob (Just oc)) st3

                        ( Just c, Nothing ) ->
                            let
                                ( oc, ic, st3 ) =
                                    plain c st2
                            in
                            row (TypeIntern.RTuple ia ib (Just ic)) (Can.TTuple oa ob (Just oc)) st3

                        ( Nothing, _ ) ->
                            row (TypeIntern.RTuple ia ib Nothing) (Can.TTuple oa ob Nothing) st2

                _ ->
                    plain canType st

        Can.TUnit ->
            row TypeIntern.RUnit canType st

        Can.TAlias home name args (Can.Filled innerType) ->
            let
                ( revArgs, st1 ) =
                    List.foldl (\( n, a ) ( acc, s ) -> let ( _, ia, s1 ) = plain a s in ( ( n, ia ) :: acc, s1 )) ( [], st ) args

                ( inner, ii, st2 ) =
                    stampIntern state innerType var st1
            in
            row (TypeIntern.RAlias home name (List.reverse revArgs) True ii) (Can.TAlias home name args (Can.Filled inner)) st2

        Can.TAlias home name args (Can.Holey innerType) ->
            case lookupContent state rootIdx of
                Just (Vars.Alias _ _ solverAliasArgs _) ->
                    let
                        pairs =
                            List.map2 Tuple.pair args solverAliasArgs

                        ( revOut, st1 ) =
                            List.foldl
                                (\( ( argName, canArg ), ( _, solverVar ) ) ( acc, s ) ->
                                    let
                                        ( oa, ia, s1 ) =
                                            stampIntern state canArg solverVar s
                                    in
                                    ( ( argName, oa, ia ) :: acc, s1 )
                                )
                                ( [], st )
                                pairs

                        outArgs =
                            List.reverse revOut

                        ( _, ib, st2 ) =
                            plain innerType st1
                    in
                    row (TypeIntern.RAlias home name (List.map (\( n, _, i ) -> ( n, i )) outArgs) False ib)
                        (Can.TAlias home name (List.map (\( n, o, _ ) -> ( n, o )) outArgs) (Can.Holey innerType))
                        st2

                _ ->
                    plain canType st


{-| Stamps and interns each of `types` against the variable at the same
position in `vars`, as `stampArrowRootsList` does; types beyond the end of
`vars` are interned as they are. Returns the types and their ids in order.
-}
stampInternList : SolverState -> List (Can.Type Name.Name) -> List Vars.Variable -> StampIntern -> ( List (Can.Type Name.Name), List Int, StampIntern )
stampInternList state types vars st =
    case ( types, vars ) of
        ( t :: ts, v :: vs ) ->
            let
                ( o, i, st1 ) =
                    stampIntern state t v st

                ( os, is, st2 ) =
                    stampInternList state ts vs st1
            in
            ( o :: os, i :: is, st2 )

        _ ->
            let
                ( revIds, st1 ) =
                    List.foldl (\t ( acc, s ) -> let ( _, i, s1 ) = plain t s in ( i :: acc, s1 )) ( [], st ) types
            in
            ( types, List.reverse revIds, st1 )
