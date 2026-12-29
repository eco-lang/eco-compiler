module Compiler.IR.Canonical.TypeIntern exposing
    ( Row(..), Types, TypeIds
    , emptyTypes, emptyIds, internType, internRow, row, size
    , AliasIds, internTypeShared
    )

{-| One module's `Can.Type`s hash-consed bottom-up, so that a type-table builder
(`Compiler.IR.Canonical.TypeTable`) finds a type's row by number instead of by
walking the type.

Each distinct type is a `Row`: its constructor with each child type replaced by
the child's id, the number the `Types` interner (`Interned`) gave it. Two types
get one id exactly when they are equal under `==`, since a row keeps everything
`==` compares: the whole arrow slot (not `Can.arrowSlotToInt` of it), a record
field's index, the extension variable, alias argument names, and whether an
alias body is `Holey` or `Filled`.

`TypeIds` is what the arrow-root stamping (`SolverRoots.stampAndInternNodes`)
hands the typed-graph encoder: the interner, and for each root solver variable,
indexed by the variable, every stamped type made for it with its id.


# Rows

@docs Row, Types, TypeIds


# Interning

@docs emptyTypes, emptyIds, internType, internRow, row, size
@docs AliasIds, internTypeShared

-}

import Array exposing (Array)
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Dict exposing (Dict)
import Interned exposing (Interner)


{-| A type with its children as ids. Records list their fields in field-name order.
-}
type Row
    = RLambda TypeIds.ArrowSlot Int Int
    | RVar Name
    | RType ModuleName.Canonical Name (List Int)
    | RRecord (List ( Name, Int, Int )) (Maybe Name)
    | RUnit
    | RTuple Int Int (Maybe Int)
    | RAlias ModuleName.Canonical Name (List ( Name, Int )) Bool Int


{-| The interner of one module's rows.
-}
type alias Types =
    Interner Row


{-| The interner, and each root solver variable's first stamped type with its id.
-}
type alias TypeIds =
    { types : Types
    , byVar : Array (List ( Can.Type Name, Int ))
    }


{-| No rows.
-}
emptyTypes : Types
emptyTypes =
    Interned.empty


{-| No rows and no variables.
-}
emptyIds : TypeIds
emptyIds =
    { types = Interned.empty, byVar = Array.empty }


{-| The number of distinct rows.
-}
size : Types -> Int
size =
    Interned.size


{-| The row with id `gid`. Every id the interner gave has one.
-}
row : Int -> Types -> Maybe Row
row gid types =
    Maybe.map Interned.value (Interned.byId gid types)


{-| Interns `r`, whose children are already interned.
-}
internRow : Row -> Types -> ( Int, Types )
internRow r types =
    let
        ( i, types1 ) =
            Interned.intern r types
    in
    ( Interned.id i, types1 )


{-| Interns `t` and all its subtypes, children first, and returns its id.
-}
internType : Can.Type Name -> Types -> ( Int, Types )
internType t types =
    case t of
        Can.TLambda slot a b ->
            let
                ( ia, t1 ) =
                    internType a types

                ( ib, t2 ) =
                    internType b t1
            in
            internRow (RLambda slot ia ib) t2

        Can.TVar n ->
            internRow (RVar n) types

        Can.TType home name args ->
            let
                ( rev, t1 ) =
                    List.foldl (\a ( acc, tt ) -> let ( i, tt1 ) = internType a tt in ( i :: acc, tt1 )) ( [], types ) args
            in
            internRow (RType home name (List.reverse rev)) t1

        Can.TRecord fields ext ->
            let
                ( rev, t1 ) =
                    Dict.foldl (\k (Can.FieldType fi ft) ( acc, tt ) -> let ( i, tt1 ) = internType ft tt in ( ( k, fi, i ) :: acc, tt1 )) ( [], types ) fields
            in
            internRow (RRecord (List.reverse rev) ext) t1

        Can.TUnit ->
            internRow RUnit types

        Can.TTuple a b cs ->
            let
                ( ia, t1 ) =
                    internType a types

                ( ib, t2 ) =
                    internType b t1
            in
            case cs of
                Just c ->
                    let
                        ( ic, t3 ) =
                            internType c t2
                    in
                    internRow (RTuple ia ib (Just ic)) t3

                Nothing ->
                    internRow (RTuple ia ib Nothing) t2

        Can.TAlias home name args at ->
            let
                ( rev, t1 ) =
                    List.foldl (\( n, a ) ( acc, tt ) -> let ( i, tt1 ) = internType a tt in ( ( n, i ) :: acc, tt1 )) ( [], types ) args

                ( filled, body ) =
                    case at of
                        Can.Holey x ->
                            ( False, x )

                        Can.Filled x ->
                            ( True, x )

                ( ib, t2 ) =
                    internType body t1
            in
            internRow (RAlias home name (List.reverse rev) filled ib) t2


{-| The interned id of each alias without arguments that `internTypeShared` has
met, by the alias's home, its name, and 1 for a `Filled` body or 0 for a `Holey`
one.
-}
type alias AliasIds =
    Dict ( String, String, Int ) Int


{-| Interns `t` as `internType` does, except that the body of an alias without
arguments is walked only the first time the alias is met: every later use gets
the id of the first without being looked at.

An alias whose body uses another alias twice doubles in expanded size at each
level, so `internType` can take time exponential in the depth of the aliases.
This walk takes time linear in the size of the distinct bodies.

It is right only where every use of such an alias, with the same `Holey` or
`Filled` form, has an equal body. A use with another body would silently get
the id of the first. `Compiler.IR.Canonical.Interface.fromModule` gives an
interface that property. The types of a typed graph do not have it (their arrow
slots differ from use to use), so they are interned with `internType`.

-}
internTypeShared : Can.Type Name -> ( AliasIds, Types ) -> ( Int, ( AliasIds, Types ) )
internTypeShared t (( aliasIds, types ) as st) =
    case t of
        Can.TLambda slot a b ->
            let
                ( ia, st1 ) =
                    internTypeShared a st

                ( ib, st2 ) =
                    internTypeShared b st1
            in
            internRowShared (RLambda slot ia ib) st2

        Can.TVar n ->
            internRowShared (RVar n) st

        Can.TType home name args ->
            let
                ( rev, st1 ) =
                    List.foldl
                        (\a ( acc, s ) ->
                            let
                                ( i, s1 ) =
                                    internTypeShared a s
                            in
                            ( i :: acc, s1 )
                        )
                        ( [], st )
                        args
            in
            internRowShared (RType home name (List.reverse rev)) st1

        Can.TRecord fields ext ->
            let
                ( rev, st1 ) =
                    Dict.foldl
                        (\k (Can.FieldType fi ft) ( acc, s ) ->
                            let
                                ( i, s1 ) =
                                    internTypeShared ft s
                            in
                            ( ( k, fi, i ) :: acc, s1 )
                        )
                        ( [], st )
                        fields
            in
            internRowShared (RRecord (List.reverse rev) ext) st1

        Can.TUnit ->
            internRowShared RUnit st

        Can.TTuple a b cs ->
            let
                ( ia, st1 ) =
                    internTypeShared a st

                ( ib, st2 ) =
                    internTypeShared b st1
            in
            case cs of
                Just c ->
                    let
                        ( ic, st3 ) =
                            internTypeShared c st2
                    in
                    internRowShared (RTuple ia ib (Just ic)) st3

                Nothing ->
                    internRowShared (RTuple ia ib Nothing) st2

        Can.TAlias home name [] at ->
            let
                ( filled, body ) =
                    aliasBody at

                key : ( String, String, Int )
                key =
                    ( ModuleName.toComparableCanonical home
                    , name
                    , if filled then
                        1

                      else
                        0
                    )
            in
            case Dict.get key aliasIds of
                Just i ->
                    ( i, st )

                Nothing ->
                    let
                        ( ib, st1 ) =
                            internTypeShared body ( aliasIds, types )

                        ( i, ( aliasIds2, types2 ) ) =
                            internRowShared (RAlias home name [] filled ib) st1
                    in
                    ( i, ( Dict.insert key i aliasIds2, types2 ) )

        Can.TAlias home name args at ->
            let
                ( rev, st1 ) =
                    List.foldl
                        (\( n, a ) ( acc, s ) ->
                            let
                                ( i, s1 ) =
                                    internTypeShared a s
                            in
                            ( ( n, i ) :: acc, s1 )
                        )
                        ( [], st )
                        args

                ( filled, body ) =
                    aliasBody at

                ( ib, st2 ) =
                    internTypeShared body st1
            in
            internRowShared (RAlias home name (List.reverse rev) filled ib) st2


{-| Interns `r`, whose children are already interned, leaving the alias ids as
they are.
-}
internRowShared : Row -> ( AliasIds, Types ) -> ( Int, ( AliasIds, Types ) )
internRowShared r ( aliasIds, types ) =
    let
        ( i, types1 ) =
            internRow r types
    in
    ( i, ( aliasIds, types1 ) )


{-| Returns whether an alias's body is `Filled`, and the body.
-}
aliasBody : Can.AliasType Name -> ( Bool, Can.Type Name )
aliasBody at =
    case at of
        Can.Holey body ->
            ( False, body )

        Can.Filled body ->
            ( True, body )
