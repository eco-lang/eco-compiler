module Compiler.Monomorphize.Solver.SettleInputs exposing
    ( hasSetVariable, addSetMembers
    , Homes, Home, VarCell, ofParts, mergeCells
    , isCtorRow
    )

{-| Gathers, over all specs, facts about lambda sets that some settle passes of
`Compiler.Monomorphize.Solver.Monomorphize` use to fill in arrows whose set is
not known.

The facts say what the types of closure bodies hold, by the closure's lambda-set
member. They are gathered spec by spec and then joined, so the part one spec adds
can also be computed alone (`Compiler.Monomorphize.Solver.LoopCheck.contributions`).

A _position path_ names an arrow inside a type by the steps that lead to it:
`/aN` is argument N of a function, `/r` its result, `/l` the element of a list,
`/tN` an element of a tuple, `/f:name` a record field and `/cN` an argument of a
custom type. Numbers start at 0. A _cell_ is what several types hold at one
position path. A _constructor row_ is the registry entry, at one type, of a
constructor that `isCtorRow` accepts.


# Rows

@docs hasSetVariable, addSetMembers


# Closures

@docs Homes, Home, VarCell, ofParts, mergeCells


# Constructor rows

@docs isCtorRow

-}

import Array exposing (Array)
import Compiler.IR.Mono as Mono
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.Monomorphize.Contribution as Contribution
import Compiler.Monomorphize.Solver.Engine as Engine exposing (S)
import Dict exposing (Dict)
import Hash


{-| Tells whether an arrow in the type has a set variable (`Mono.LVar`). The settle
passes that fill sets in write nothing else, so they leave a type without one as it is.
-}
hasSetVariable : Mono.MonoType -> Bool
hasSetVariable t =
    case t of
        Mono.MFunction anno args result ->
            case anno of
                Mono.LVar _ ->
                    True

                _ ->
                    hasSetVariable (Hash.value result) || anySetVariable args

        Mono.MList inner ->
            hasSetVariable (Hash.value inner)

        Mono.MTuple elems ->
            anySetVariable (Mono.tupleToList elems)

        Mono.MRecord fields ->
            Dict.foldl (\_ ft found -> found || hasSetVariable (Hash.value ft)) False fields

        Mono.MCustom _ _ args ->
            anySetVariable args

        _ ->
            False


anySetVariable : List (Hash.Hashed Mono.MonoType) -> Bool
anySetVariable types =
    case types of
        t :: rest ->
            hasSetVariable (Hash.value t) || anySetVariable rest

        [] ->
            False


{-| Returns `acc` with the members of every complete set in the type.
-}
addSetMembers : Mono.MonoType -> Dict Int () -> Dict Int ()
addSetMembers t acc =
    let
        all : List (Hash.Hashed Mono.MonoType) -> Dict Int () -> Dict Int ()
        all types acc1 =
            List.foldl (\inner -> addSetMembers (Hash.value inner)) acc1 types
    in
    case t of
        Mono.MFunction anno args result ->
            addSetMembers (Hash.value result)
                (all args
                    (case anno of
                        Mono.LSet ms ->
                            List.foldl (\m -> Dict.insert m ()) acc ms

                        _ ->
                            acc
                    )
                )

        Mono.MList inner ->
            addSetMembers (Hash.value inner) acc

        Mono.MTuple elems ->
            all (Mono.tupleToList elems) acc

        Mono.MRecord fields ->
            Dict.foldl (\_ ft -> addSetMembers (Hash.value ft)) acc fields

        Mono.MCustom _ _ args ->
            all args acc

        _ ->
            acc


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


{-| Returns, by member id, every closure of the parts whose member is `wanted`: its
parameter count and the cells of its body's type, keyed by position path relative to
the closure's own arrow, so that `/r` is the body's type.

Closures with the same member have their cells merged. Where they disagree on
the parameter count the count is `Nothing`, since a path would then name
different parts of their types.

-}
ofParts : (Int -> Bool) -> Array (Maybe Contribution.Part) -> Homes
ofParts wanted parts =
    let
        add : Contribution.Closure -> Homes -> Homes
        add closure acc =
            if wanted closure.member then
                addClosure closure acc

            else
                acc
    in
    Array.foldl
        (\entry acc ->
            case entry of
                Just part ->
                    List.foldl add acc part.closures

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


slotOfMono : Mono.Global -> S -> Maybe Engine.Slot
slotOfMono global s =
    case global of
        Mono.Global home name ->
            Engine.slotOf (TOpt.Global home name) s.env

        Mono.Accessor _ ->
            Nothing


{-| Tells whether the rows of a global are constructor rows. Only a constructor with
a `Ctor` or `Box` node counts, not one with an `Enum` node.
-}
isCtorRow : S -> Mono.Global -> Bool
isCtorRow s key =
    case slotOfMono key s of
        Just (Engine.There (TOpt.Ctor _ _ _)) ->
            True

        Just (Engine.There (TOpt.Box _)) ->
            True

        _ ->
            False
