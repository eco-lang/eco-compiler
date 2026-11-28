module Compiler.IR.Typed.TypeIntern exposing
    ( Row(..), Types, TypeIds
    , emptyTypes, emptyIds, internType, internRow, row, size
    )

{-| One module's `Can.Type`s hash-consed bottom-up, so that a type-table builder
(`Compiler.IR.Typed.TypeTable`) finds a type's row by number instead of by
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

-}

import Array exposing (Array)
import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Dict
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
