module Compiler.Type.Open exposing (open, fromCanType)

{-| Makes solver variables from finished types: from a written type, and from a
_ground_ type of `Compiler.Type.State.Ground`, one level at a time.

A solver variable whose content is `Vars.Ground` stands for a whole finished
type. Unification compares contents constructor by constructor, so before it can
look inside such a variable the content has to be _opened_: replaced by the
type's outermost constructor, over new variables for its parts. Those parts are
`Vars.Ground` again wherever they have parts of their own, so a large type is
opened only as far as something looks.

Opening changes nothing the solver can observe. The variable ends up with the
content it would have had if the type had been written out in variables from the
start.

Both functions take the list of variables made so far and return it with theirs
added at the front, newest first. The caller gives the new variables a rank, as
it does every variable unification makes.

@docs open, fromCanType

-}

import Compiler.Core.Name exposing (Name)
import Compiler.IR.Canonical as Can
import Compiler.IR.Typed.TypeVars as Vars
import Compiler.Type.State.Ground as Ground
import Compiler.Type.State.IO as IO
import Compiler.Type.Type as Type
import Compiler.Type.UnionFind as UF
import Dict exposing (Dict)
import Utils.Main as Utils


{-| Replaces the content of `variable`, whose descriptor is `desc` and whose
content is the ground type `id`, by the type's outermost level. The rank, mark
and copy stay as they are.

An alias's arguments are made first, and its body is then built over those same
variables, as `fromCanType` builds a written use of the alias: what the solver
learns of an argument it learns of the body.

-}
open : Vars.Variable -> Vars.Descriptor -> Int -> List Vars.Variable -> IO.State -> ( List Vars.Variable, IO.State )
open variable desc id vars s0 =
    let
        ground : Int -> List Vars.Variable -> IO.State -> ( Vars.Variable, List Vars.Variable, IO.State )
        ground i vs s =
            make desc.rank (Ground.contentOf i s.ground) vs s

        ( content, vars1, s1 ) =
            case Ground.child id s0.ground of
                Ground.ChildType home name args ->
                    let
                        ( argVars, vs, s ) =
                            traverse ground args vars s0
                    in
                    ( Vars.Structure (Vars.App1 home name argVars), vs, s )

                Ground.ChildRecord fields ->
                    let
                        ( fieldVars, vs1, s2 ) =
                            traverse (named ground) fields vars s0

                        ( ext, vs2, s3 ) =
                            make desc.rank (Vars.Structure Vars.EmptyRecord1) vs1 s2
                    in
                    ( Vars.Structure (Vars.Record1 (Dict.fromList fieldVars) ext), vs2, s3 )

                Ground.ChildUnit ->
                    ( Vars.Structure Vars.Unit1, vars, s0 )

                Ground.ChildTuple a b maybeC ->
                    let
                        ( aVar, vs1, s2 ) =
                            ground a vars s0

                        ( bVar, vs2, s3 ) =
                            ground b vs1 s2
                    in
                    case maybeC of
                        Nothing ->
                            ( Vars.Structure (Vars.Tuple1 aVar bVar Nothing), vs2, s3 )

                        Just c ->
                            let
                                ( cVar, vs3, s4 ) =
                                    ground c vs2 s3
                            in
                            ( Vars.Structure (Vars.Tuple1 aVar bVar (Just cVar)), vs3, s4 )

                Ground.ChildAlias home name args body maybeSource ->
                    let
                        ( argVars, vs1, s2 ) =
                            traverse (named ground) args vars s0

                        ( bodyVar, vs2, s3 ) =
                            case maybeSource of
                                Just source ->
                                    fromCanType desc.rank (Dict.fromList argVars) source vs1 s2

                                Nothing ->
                                    ground body vs1 s2
                    in
                    ( Vars.Alias home name argVars bodyVar, vs2, s3 )
    in
    ( vars1, UF.setS variable (IO.makeDescriptor content desc.rank desc.mark desc.copy) s1 )


{-| Returns a variable for the written type `tipe`, with its type variables taken
from `flexVars` and each structure a new variable at `rank`.

A use of a ground alias is one variable, `Vars.Ground`. Any other alias use is
written out: the arguments first, then the body, which for a `Holey` one has only
the alias's own arguments in scope. A type variable or record extension missing
from `flexVars` crashes.

-}
fromCanType : Int -> Dict Name Vars.Variable -> Can.Type Name -> List Vars.Variable -> IO.State -> ( Vars.Variable, List Vars.Variable, IO.State )
fromCanType rank flexVars tipe vars s0 =
    let
        go : Can.Type Name -> List Vars.Variable -> IO.State -> ( Vars.Variable, List Vars.Variable, IO.State )
        go =
            fromCanType rank flexVars
    in
    case tipe of
        Can.TLambda _ argument result ->
            let
                ( argVar, vars1, s1 ) =
                    go argument vars s0

                ( resultVar, vars2, s2 ) =
                    go result vars1 s1
            in
            make rank (Vars.Structure (Vars.Fun1 argVar resultVar)) vars2 s2

        Can.TVar name ->
            ( Utils.dictFind name flexVars, vars, s0 )

        Can.TType home name args ->
            let
                ( argVars, vars1, s1 ) =
                    traverse go args vars s0
            in
            make rank (Vars.Structure (Vars.App1 home name argVars)) vars1 s1

        Can.TRecord fields maybeExt ->
            let
                ( fieldVars, vars1, s1 ) =
                    traverse (named (\(Can.FieldType _ t) -> go t)) (Dict.toList fields) vars s0

                ( extVar, vars2, s2 ) =
                    case maybeExt of
                        Nothing ->
                            make rank (Vars.Structure Vars.EmptyRecord1) vars1 s1

                        Just ext ->
                            ( Utils.dictFind ext flexVars, vars1, s1 )
            in
            make rank (Vars.Structure (Vars.Record1 (Dict.fromList fieldVars) extVar)) vars2 s2

        Can.TUnit ->
            make rank (Vars.Structure Vars.Unit1) vars s0

        Can.TTuple a b maybeC ->
            let
                ( aVar, vars1, s1 ) =
                    go a vars s0

                ( bVar, vars2, s2 ) =
                    go b vars1 s1
            in
            case maybeC of
                Nothing ->
                    make rank (Vars.Structure (Vars.Tuple1 aVar bVar Nothing)) vars2 s2

                Just c ->
                    let
                        ( cVar, vars3, s3 ) =
                            go c vars2 s2
                    in
                    make rank (Vars.Structure (Vars.Tuple1 aVar bVar (Just cVar))) vars3 s3

        Can.TAlias home name args aliasType ->
            let
                ( groundId, s1 ) =
                    if List.isEmpty args then
                        IO.internAliasS home name aliasType s0

                    else
                        ( Nothing, s0 )
            in
            case groundId of
                Just id ->
                    make rank (Vars.Ground id) vars s1

                Nothing ->
                    let
                        ( argVars, vars1, s2 ) =
                            traverse (named go) args vars s1

                        ( bodyVar, vars2, s3 ) =
                            case aliasType of
                                Can.Holey body ->
                                    fromCanType rank (Dict.fromList argVars) body vars1 s2

                                Can.Filled body ->
                                    go body vars1 s2
                    in
                    make rank (Vars.Alias home name argVars bodyVar) vars2 s3


{-| Makes a variable with `content` at `rank`, with no mark and no copy, and adds
it to `vars`.
-}
make : Int -> Vars.Content -> List Vars.Variable -> IO.State -> ( Vars.Variable, List Vars.Variable, IO.State )
make rank content vars s0 =
    let
        ( var, s1 ) =
            UF.freshS (IO.makeDescriptor content rank Type.noMark Nothing) s0
    in
    ( var, var :: vars, s1 )


{-| Applies `f` to each element of `list` in order, threading the variables and
the state.
-}
traverse : (a -> List Vars.Variable -> IO.State -> ( b, List Vars.Variable, IO.State )) -> List a -> List Vars.Variable -> IO.State -> ( List b, List Vars.Variable, IO.State )
traverse f list vars s0 =
    traverseGo f list [] vars s0


{-| Does the work of `traverse`, with the results so far in `acc`, last first.
-}
traverseGo : (a -> List Vars.Variable -> IO.State -> ( b, List Vars.Variable, IO.State )) -> List a -> List b -> List Vars.Variable -> IO.State -> ( List b, List Vars.Variable, IO.State )
traverseGo f list acc vars s0 =
    case list of
        [] ->
            ( List.reverse acc, vars, s0 )

        x :: rest ->
            let
                ( y, vars1, s1 ) =
                    f x vars s0
            in
            traverseGo f rest (y :: acc) vars1 s1


{-| Returns `f` made to work on the second component of a pair, keeping the
first.
-}
named : (a -> List Vars.Variable -> IO.State -> ( b, List Vars.Variable, IO.State )) -> ( Name, a ) -> List Vars.Variable -> IO.State -> ( ( Name, b ), List Vars.Variable, IO.State )
named f ( name, x ) vars s0 =
    let
        ( y, vars1, s1 ) =
            f x vars s0
    in
    ( ( name, y ), vars1, s1 )
