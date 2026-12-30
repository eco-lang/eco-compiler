module Compiler.IR.Typed.TypeIntern exposing
    ( Row(..), Types, TypeIds
    , emptyTypes, emptyIds, internType, internRow, row, size
    )

{-| The same type can be on many nodes of a module, and a type table
(`Compiler.IR.Typed.TypeTable`) stores it once. This module gives each distinct
type a number, its _id_, so that a type whose id is known need not be walked
again to find its place in the table.

Types are numbered from the inside out. A `Row` is one type with the types
directly inside it replaced by their ids, and `Types` is an interner of rows
(`Interned`), which gives equal rows one id. A row keeps everything that `==`
compares, the whole arrow slot included, so two types interned into the same
growing interner get one id exactly when they are equal.

`TypeIds` carries ids from the place where types are made to the place where
the table is built. `Compiler.Type.SolverRoots.stampAndInternNodes` makes it
while it writes solver roots into the arrows of a module's types, which is
called _stamping_ them.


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


{-| One canonical type, with each type directly inside it given by its id.

`RLambda` holds the arrow's slot, then the argument and the result.

`RVar` is a type variable.

`RType` is a named type applied to its arguments.

`RRecord` holds, for each field, its name, the index its `Can.FieldType`
carries, and its type. The fields must be in order of name, or equal records
could have different rows. The last part is the extension variable.

`RUnit` is the unit type.

`RTuple` has a third id only for a triple.

`RAlias` is a use of an alias: the alias's module and name, each parameter name
with its argument, whether the body is `Can.Filled` (`True`) or `Can.Holey`
(`False`), and the body.

-}
type Row
    = RLambda TypeIds.ArrowSlot Int Int
    | RVar Name
    | RType ModuleName.Canonical Name (List Int)
    | RRecord (List ( Name, Int, Int )) (Maybe Name)
    | RUnit
    | RTuple Int Int (Maybe Int)
    | RAlias ModuleName.Canonical Name (List ( Name, Int )) Bool Int


{-| The distinct rows of one module, each with its id. Ids count up from 0 in the
order the rows were added.
-}
type alias Types =
    Interner Row


{-| The interned types of one module, and the ids of the types stamped for each
solver variable.

`byVar` is indexed by the variable that stands for all those the solver unified
with it. Each entry lists the types stamped for that variable with their ids.
There can be several, and an entry is empty when none was stamped.

-}
type alias TypeIds =
    { types : Types
    , byVar : Array (List ( Can.Type Name, Int ))
    }


{-| The interner with no rows.
-}
emptyTypes : Types
emptyTypes =
    Interned.empty


{-| The `TypeIds` with no rows and no variables.
-}
emptyIds : TypeIds
emptyIds =
    { types = Interned.empty, byVar = Array.empty }


{-| Returns the number of distinct rows.
-}
size : Types -> Int
size =
    Interned.size


{-| Returns the row with id `gid`, or `Nothing` when `types` has given no such id.
-}
row : Int -> Types -> Maybe Row
row gid types =
    Maybe.map Interned.value (Interned.byId gid types)


{-| Returns the id of `r` and the interner that holds it. The ids inside `r` must
come from `types`.
-}
internRow : Row -> Types -> ( Int, Types )
internRow r types =
    let
        ( i, types1 ) =
            Interned.intern r types
    in
    ( Interned.id i, types1 )


{-| Returns the id of `t` and the interner that holds `t` and every type inside
it.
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
