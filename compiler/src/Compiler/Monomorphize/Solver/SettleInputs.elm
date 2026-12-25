module Compiler.Monomorphize.Solver.SettleInputs exposing
    ( Homes, Home, VarCell, ofParts, mergeCells
    , CtorCell, emptyCtorCell, ctorRowGlobal, ctorRows, ctorCells, ctorCellsOf
    )

{-| Gathers, over all specs, facts about lambda sets that some settle passes of
`Compiler.Monomorphize.Solver.Monomorphize` use to fill in arrows whose set is
not known.

There are two kinds of fact: what the types of closure bodies hold, by the
closure's lambda-set member, and what the types of constructors hold. Both are
gathered spec by spec and then joined, so the part one spec adds can also be
computed alone (`Compiler.Monomorphize.Solver.LoopCheck.contributions`).

A _position path_ names an arrow inside a type by the steps that lead to it:
`/aN` is argument N of a function, `/r` its result, `/l` the element of a list,
`/tN` an element of a tuple, `/f:name` a record field and `/cN` an argument of a
custom type. Numbers start at 0. A _cell_ is what several types hold at one
position path. A _constructor row_ is the registry entry, at one type, of a
constructor that `ctorRowGlobal` accepts.


# Closures

@docs Homes, Home, VarCell, ofParts, mergeCells


# Constructor rows

@docs CtorCell, emptyCtorCell, ctorRowGlobal, ctorRows, ctorCells, ctorCellsOf

-}

import Array exposing (Array)
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.Monomorphize.Contribution as Contribution
import Compiler.Monomorphize.Solver.Engine as Engine exposing (S)
import Dict exposing (Dict)
import Hash


{-| What is known of the closures with each lambda-set member, by member id.
-}
type alias Homes =
    Dict Int Home


{-| What is known of the closures that share one member. `arity` is their
parameter count, or `Nothing` when they disagree on it. `cells` holds the cells
of their bodies' types by position path, in which the body's type itself is at
`/r`.
-}
type alias Home =
    { arity : Maybe Int, cells : Dict String VarCell }


{-| Returns, by member id, every closure of the parts: its parameter count and
the cells of its body's type, keyed by position path relative to the closure's
own arrow, so that `/r` is the body's type.

Closures with the same member have their cells merged. Where they disagree on
the parameter count the count is `Nothing`, since a path would then name
different parts of their types.

-}
ofParts : Array (Maybe Contribution.Part) -> Homes
ofParts parts =
    Array.foldl
        (\entry acc ->
            case entry of
                Just part ->
                    List.foldl addClosure acc part.closures

                Nothing ->
                    acc
        )
        Dict.empty
        parts


{-| Returns `acc` with one closure recorded, as `ofParts` describes.
-}
addClosure : Contribution.Closure -> Homes -> Homes
addClosure closure acc =
    let
        cells : Dict String VarCell
        cells =
            walkCells "/r" closure.result Dict.empty
    in
    Dict.update closure.member
        (\v ->
            Just
                (case v of
                    Just cur ->
                        { arity =
                            if cur.arity == Just closure.params then
                                cur.arity

                            else
                                Nothing
                        , cells = mergeCells cur.cells cells
                        }

                    Nothing ->
                        { arity = Just closure.params, cells = cells }
                )
        )
        acc


{-| What the arrows at one position path hold, gathered over several types:
whether any carries ⊤, whether any carries an `LVar` or `LPartial` (`var`), and
the union of the members of every `LSet` there, `Nothing` when there is none.
-}
type alias VarCell =
    { top : Bool, var : Bool, sets : Maybe (List Int) }


{-| The cell of a position at which nothing has been seen.
-}
emptyCell : VarCell
emptyCell =
    { top = False, var = False, sets = Nothing }


{-| Returns the cell holding what both cells hold.
-}
mergeCell : VarCell -> VarCell -> VarCell
mergeCell ca cb =
    { top = ca.top || cb.top
    , var = ca.var || cb.var
    , sets =
        case ( ca.sets, cb.sets ) of
            ( Just xs, Just ys ) ->
                Just (Mono.unionSortedInts xs ys)

            ( Just xs, Nothing ) ->
                Just xs

            ( Nothing, sb ) ->
                sb
    }


{-| Returns the two cell maps combined, with the cells at a path both have
merged.
-}
mergeCells : Dict String VarCell -> Dict String VarCell -> Dict String VarCell
mergeCells a b =
    Dict.foldl
        (\k cell d -> Dict.update k (\v -> Just (mergeCell (Maybe.withDefault emptyCell v) cell)) d)
        a
        b


{-| Returns `acc` with the annotation of every arrow in `t` added to the cell of
its position path, `t` itself being at `path`.
-}
walkCells : String -> Mono.MonoType -> Dict String VarCell -> Dict String VarCell
walkCells path t acc =
    case t of
        Mono.MFunction anno args result ->
            let
                acc1 =
                    Dict.update path
                        (\v ->
                            let
                                c =
                                    Maybe.withDefault emptyCell v
                            in
                            Just
                                (case anno of
                                    Mono.LTop _ ->
                                        { c | top = True }

                                    Mono.LVar _ ->
                                        { c | var = True }

                                    -- A lower bound counts as unresolved.
                                    Mono.LPartial _ ->
                                        { c | var = True }

                                    Mono.LSet ms ->
                                        { c | sets = Just (Mono.unionSortedInts ms (Maybe.withDefault [] c.sets)) }
                                )
                        )
                        acc

                accR =
                    walkCells (path ++ "/r") (Hash.value result) acc1
            in
            List.foldl (\( i, a ) aa -> walkCells (path ++ "/a" ++ String.fromInt i) (Hash.value a) aa)
                accR
                (List.indexedMap Tuple.pair args)

        Mono.MList inner ->
            walkCells (path ++ "/l") (Hash.value inner) acc

        Mono.MTuple elems ->
            List.foldl (\( i, e ) aa -> walkCells (path ++ "/t" ++ String.fromInt i) (Hash.value e) aa)
                acc
                (List.indexedMap Tuple.pair (Mono.tupleToList elems))

        Mono.MRecord fields ->
            Dict.foldl (\fn ft aa -> walkCells (path ++ "/f:" ++ fn) (Hash.value ft) aa) acc fields

        Mono.MCustom _ _ args ->
            List.foldl (\( i, a ) aa -> walkCells (path ++ "/c" ++ String.fromInt i) (Hash.value a) aa)
                acc
                (List.indexedMap Tuple.pair args)

        _ ->
            acc



{-| Returns the module and name of a global that is a constructor, or `Nothing`
for any other. Only a constructor with a `Ctor` or `Box` node counts, not one
with an `Enum` node.
-}
ctorRowGlobal : S -> Mono.Global -> Maybe ( ModuleName.Canonical, Name )
ctorRowGlobal s key =
    case key of
        Mono.Global home name ->
            case Engine.nodeOfMono key s.env of
                Just (TOpt.Ctor _ _ _) ->
                    Just ( home, name )

                Just (TOpt.Box _) ->
                    Just ( home, name )

                _ ->
                    Nothing

        _ ->
            Nothing


{-| Returns the rows of each constructor, keyed by `Mono.toComparableGlobal`. The
row with the highest SpecId comes first.
-}
ctorRows : S -> Dict String (List ( Mono.SpecId, Mono.MonoType ))
ctorRows s =
    Registry.foldlLive
        (\idx key monoType acc ->
            case ctorRowGlobal s key of
                Just ( home, name ) ->
                    Dict.update (Mono.toComparableGlobal (Mono.Global home name))
                        (\v -> Just (( idx, monoType ) :: Maybe.withDefault [] v))
                        acc

                Nothing ->
                    acc
        )
        Dict.empty
        s.registry


{-| What the arrows at one position path hold, gathered over constructor rows.

`top` is whether any carries ⊤, and `sets` is the union of the members of every
`LSet` there, `Nothing` when there is none. `flexVar` is whether some arrow is an
`LPartial`, or is an `LVar` in a row marked as `ctorCellsOf` describes. An `LVar`
in a row without the mark sets none of the three.

-}
type alias CtorCell =
    { top : Bool, flexVar : Bool, sets : Maybe (List Int) }


{-| The cell of a position at which nothing has been seen.
-}
emptyCtorCell : CtorCell
emptyCtorCell =
    { top = False, flexVar = False, sets = Nothing }


{-| Returns the cells of all constructor rows. A key is the constructor's name, a
`|` and the position path. The module is not in it, so constructors of the same
name share cells.
-}
ctorCells : S -> Dict String CtorCell
ctorCells s =
    Registry.foldlLive
        (\idx key monoType acc ->
            case ctorRowGlobal s key of
                Just ( _, name ) ->
                    ctorCellsOf (Dict.member idx s.lssStats.flexCtorSpecs) name monoType acc

                Nothing ->
                    acc
        )
        Dict.empty
        s.registry


{-| Returns the cells with those of one more row added, for the constructor named
`gname`.

`marked` is whether an `LVar` in the row sets `flexVar`. It is meant for a row
whose spec is in `LssStats.flexCtorSpecs`, which holds the constructor specs that
were applied to an argument with an unresolved arrow. An `LVar` in such a row may
stand for functions that no set lists.

-}
ctorCellsOf : Bool -> String -> Mono.MonoType -> Dict String CtorCell -> Dict String CtorCell
ctorCellsOf marked gname t acc =
    ctorCellsWalk marked gname "" t acc


{-| Does the work of `ctorCellsOf` for the part of a row's type at `path`.
-}
ctorCellsWalk : Bool -> String -> String -> Mono.MonoType -> Dict String CtorCell -> Dict String CtorCell
ctorCellsWalk marked gname path t acc =
    case t of
        Mono.MFunction anno args result ->
            let
                acc1 =
                    Dict.update (gname ++ "|" ++ path)
                        (\v -> Just (addToCtorCell marked anno (Maybe.withDefault emptyCtorCell v)))
                        acc

                accR =
                    ctorCellsWalk marked gname (path ++ "/r") (Hash.value result) acc1
            in
            List.foldl
                (\( i, a ) accA -> ctorCellsWalk marked gname (path ++ "/a" ++ String.fromInt i) (Hash.value a) accA)
                accR
                (List.indexedMap Tuple.pair args)

        Mono.MList inner ->
            ctorCellsWalk marked gname (path ++ "/l") (Hash.value inner) acc

        Mono.MTuple elems ->
            List.foldl
                (\( i, e ) accE -> ctorCellsWalk marked gname (path ++ "/t" ++ String.fromInt i) (Hash.value e) accE)
                acc
                (List.indexedMap Tuple.pair (Mono.tupleToList elems))

        Mono.MRecord fields ->
            Dict.foldl (\fname ft a -> ctorCellsWalk marked gname (path ++ "/f:" ++ fname) (Hash.value ft) a) acc fields

        Mono.MCustom _ _ args ->
            List.foldl
                (\( i, a ) accA -> ctorCellsWalk marked gname (path ++ "/c" ++ String.fromInt i) (Hash.value a) accA)
                acc
                (List.indexedMap Tuple.pair args)

        _ ->
            acc


{-| Returns the cell with one more arrow's annotation added, as `CtorCell`
describes.
-}
addToCtorCell : Bool -> Mono.LambdaSetAnno -> CtorCell -> CtorCell
addToCtorCell marked anno cell =
    case anno of
        Mono.LTop _ ->
            { cell | top = True }

        Mono.LSet ms ->
            { cell | sets = Just (Mono.unionSortedInts ms (Maybe.withDefault [] cell.sets)) }

        -- A lower bound: the value may hold members it does not list.
        Mono.LPartial _ ->
            { cell | flexVar = True }

        Mono.LVar _ ->
            if marked then
                { cell | flexVar = True }

            else
                cell
