module Compiler.IR.Typed.SharedType exposing
    ( Var(..)
    , share, expand, fromNames, nameOf
    )

{-| A typed artifact stores each distinct type once, and decoding it gives every
expression a pointer to that one copy. Elm code cannot see that two values are
one object, so a pass that rewrites types would rewrite the copy again at every
expression. This module lets a decoded type say which row of the type table it
is, so that id assignment (`Compiler.PreMono.AssignMVarIds`) can rewrite a row
once and use the result again.

The mark is a kind of type variable. `Can.Type` takes the type of its variables
as a parameter, and a graph decoded for id assignment has variables of type
`Var`: `Named`, a type variable of the source, or `Shared`, which stands for a
whole type. Code that expects a `Can.Type Name` therefore does not compile when
it is given a type that may hold a `Shared`, and must `expand` it first.

`share` decides which types are marked: those whose form after id assignment is
the same wherever they are met in one module. It is applied to the rows of a
table in order (`Compiler.IR.Typed.TypeTable.sharedDecoder`), so the types inside
a shared type are shared too.

A `Shared` occurs only as the variable of a `Can.TVar`. A record's extension
variable and an alias's parameter names are always `Named`, because only `share`
makes a `Shared`.


# Variables

@docs Var


# Conversions

@docs share, expand, fromNames, nameOf

-}

import Compiler.Core.Name exposing (Name)
import Compiler.Core.TypeIds as TypeIds
import Compiler.IR.Canonical as Can
import Dict
import System.Crash exposing (crash)


{-| The variable of a type that may be shared.

`Named` is a type variable. `Shared n t` stands for the type `t`, which is row `n`
of the type table the type was read with. Types inside `t` can be `Shared` too.

-}
type Var
    = Named Name
    | Shared Int (Can.Type Var)


{-| Returns `t`, the type of row `n` of a type table, marked as `Shared` if it may
be, and unchanged otherwise.

A type may be shared when the ids in it do not depend on where in its module it
is met: it has no type variable, no alias with arguments (id assignment looks the
parameter names up in the scope), and no arrow without a `SolverRoot` (each
occurrence of such an arrow gets an id of its own). `Can.TUnit` could be shared,
but there is nothing to save.

Only the direct parts of `t` are looked at, so they must have been through this
function themselves.

-}
share : Int -> Can.Type Var -> Can.Type Var
share n t =
    let
        ok : Bool
        ok =
            case t of
                Can.TVar _ ->
                    False

                Can.TLambda (TypeIds.SolverRoot _) a b ->
                    isShareable a && isShareable b

                Can.TLambda _ _ _ ->
                    False

                Can.TType _ _ args ->
                    List.all isShareable args

                Can.TRecord fields Nothing ->
                    Dict.foldl (\_ (Can.FieldType _ field) acc -> acc && isShareable field) True fields

                Can.TRecord _ (Just _) ->
                    False

                Can.TUnit ->
                    False

                Can.TTuple a b Nothing ->
                    isShareable a && isShareable b

                Can.TTuple a b (Just c) ->
                    isShareable a && isShareable b && isShareable c

                Can.TAlias _ _ [] (Can.Holey body) ->
                    isShareable body

                Can.TAlias _ _ [] (Can.Filled body) ->
                    isShareable body

                Can.TAlias _ _ _ _ ->
                    False
    in
    if ok then
        Can.TVar (Shared n t)

    else
        t


{-| Tells whether a part of a type, which has been through `share`, allows the
type to be shared.
-}
isShareable : Can.Type Var -> Bool
isShareable part =
    case part of
        Can.TVar (Shared _ _) ->
            True

        Can.TUnit ->
            True

        _ ->
            False


{-| Returns the type with every `Shared` replaced by the type it stands for, which
is the type as it was before `share`.

The result is a tree, as large as the type written out.

-}
expand : Can.Type Var -> Can.Type Name
expand =
    convert
        (\var ->
            case var of
                Named name ->
                    Can.TVar name

                Shared _ t ->
                    expand t
        )
        nameOf


{-| Returns the type with every variable `Named` and nothing `Shared`.
-}
fromNames : Can.Type Name -> Can.Type Var
fromNames =
    convert (\name -> Can.TVar (Named name)) Named


{-| Returns the name of a variable that stands where only a name can: a record's
extension variable or an alias's parameter. Crashes on a `Shared`.
-}
nameOf : Var -> Name
nameOf var =
    case var of
        Named name ->
            name

        Shared n _ ->
            crash ("Compiler.IR.Typed.SharedType: row " ++ String.fromInt n ++ " of a type table stands where only a variable's name can")


{-| Returns the type with `onVar` applied to the variable of each `Can.TVar`, giving
the type to put in its place, and `onName` to each extension variable and alias
parameter.
-}
convert : (a -> Can.Type b) -> (a -> b) -> Can.Type a -> Can.Type b
convert onVar onName tipe =
    let
        go : Can.Type a -> Can.Type b
        go =
            convert onVar onName
    in
    case tipe of
        Can.TLambda slot a b ->
            Can.TLambda slot (go a) (go b)

        Can.TVar var ->
            onVar var

        Can.TType home name args ->
            Can.TType home name (List.map go args)

        Can.TRecord fields ext ->
            Can.TRecord (Dict.map (\_ (Can.FieldType i t) -> Can.FieldType i (go t)) fields) (Maybe.map onName ext)

        Can.TUnit ->
            Can.TUnit

        Can.TTuple a b c ->
            Can.TTuple (go a) (go b) (Maybe.map go c)

        Can.TAlias home name args (Can.Holey body) ->
            Can.TAlias home name (List.map (Tuple.mapBoth onName go) args) (Can.Holey (go body))

        Can.TAlias home name args (Can.Filled body) ->
            Can.TAlias home name (List.map (Tuple.mapBoth onName go) args) (Can.Filled (go body))
