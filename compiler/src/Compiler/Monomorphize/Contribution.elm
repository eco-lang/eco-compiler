module Compiler.Monomorphize.Contribution exposing
    ( Part, Closure, Edges
    , ofNode, ofNodes, edgesOf, mapRefs
    , refsAndEffects, refsInOrder
    )

{-| After monomorphization has translated every specialization (_spec_), a few
decisions are made about the program as a whole: what the closures behind a lambda
set return, which specs are reachable, which custom types need constructor shapes.
Each needs a little of every spec's node. This module takes that little out, as the
spec's _part_, so that the decisions are made from the parts and no node is read for
them.

A part is a function of the node alone. So the part of a spec that did not change is
the same in the next build, whether or not its node is at hand.

A part holds `SpecId`s, lambda-set member ids and types of the run it was made in.
`mapRefs` renames the specs.

@docs Part, Closure, Edges

@docs ofNode, ofNodes, edgesOf, mapRefs

@docs refsAndEffects, refsInOrder

-}

import Array exposing (Array)
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.Monomorphize.Analysis as Analysis
import Data.NonEmptyList as NE


{-| What the whole-program decisions read of one spec's node.

  - `refs` are the specs its body references, with repeats.
  - `effects` is whether its body references a kernel of the `Debug` module.
  - `closures` are the closures in its body that have a lambda-set member, those in
    a closure's captures left out.
  - `customs` are the custom types in its types (`Analysis.customTypesOfNode`).
  - `printed` are the types that its calls keep for printing (`CallInfo.printType`).
    They are apart from `customs` because closing the number variables of a graph
    (`Compiler.Monomorphize.Prune`) leaves them as they are.

-}
type alias Part =
    { refs : List Mono.SpecId
    , effects : Bool
    , closures : List Closure
    , customs : List Mono.MonoType
    , printed : List Mono.MonoType
    }


{-| A closure: its lambda-set member, its number of parameters and the type of its
body.
-}
type alias Closure =
    { member : Int, params : Int, result : Mono.MonoType }


{-| The two fields of a part that every spec's is needed for. The state file has them of a
spec whose record holds (`Compiler.Monomorphize.Solver.SpecState.KnownSpec`), and then the
rest of the part is taken only where a decision asks for it.
-}
type alias Edges =
    { refs : List Mono.SpecId, effects : Bool }


edgesOf : Part -> Edges
edgesOf part =
    { refs = part.refs, effects = part.effects }


{-| Returns the parts of all nodes, by `SpecId`.
-}
ofNodes : Array (Maybe Mono.MonoNode) -> Array (Maybe Part)
ofNodes nodes =
    Array.map (Maybe.map ofNode) nodes


{-| Returns the part of a node.
-}
ofNode : Mono.MonoNode -> Part
ofNode node =
    let
        customs : List Mono.MonoType
        customs =
            Analysis.customTypesOfNode node
    in
    case bodyOf node of
        Just body ->
            let
                found : Found
                found =
                    Traverse.foldExpr find nothingFound body
            in
            { refs = found.refs
            , effects = found.effects
            , closures = closuresIn body []
            , customs = customs
            , printed = found.printed
            }

        Nothing ->
            { refs = [], effects = False, closures = [], customs = customs, printed = [] }


{-| Returns the edges with each spec renamed.
-}
mapRefs : (Mono.SpecId -> Mono.SpecId) -> Edges -> Edges
mapRefs f edges =
    { edges | refs = List.map f edges.refs }


{-| Returns the specs a node's body references, with repeats, and whether it
references a kernel of the `Debug` module: `refs` and `effects` of its part.
-}
refsAndEffects : Mono.MonoNode -> ( List Mono.SpecId, Bool )
refsAndEffects node =
    case bodyOf node of
        Just body ->
            let
                found : Found
                found =
                    Traverse.foldExpr find nothingFound body
            in
            ( found.refs, found.effects )

        Nothing ->
            ( [], False )


{-| Returns the expression a node holds, if it has a body.
-}
bodyOf : Mono.MonoNode -> Maybe Mono.MonoExpr
bodyOf node =
    case node of
        Mono.MonoDefine expr _ ->
            Just expr

        Mono.MonoTailFunc _ expr _ ->
            Just expr

        Mono.MonoPortIncoming expr _ ->
            Just expr

        Mono.MonoPortOutgoing expr _ ->
            Just expr

        _ ->
            Nothing


{-| What one walk over every expression of a body finds: three fields of a `Part`.
-}
type alias Found =
    { refs : List Mono.SpecId, effects : Bool, printed : List Mono.MonoType }


nothingFound : Found
nothingFound =
    { refs = [], effects = False, printed = [] }


{-| Returns the specs that the node refers to in the order in which it does, repeats included.
-}
refsInOrder : Mono.MonoNode -> List Mono.SpecId
refsInOrder node =
    List.reverse (Tuple.first (refsAndEffects node))


{-| Returns `acc` with what one expression adds, its sub-expressions left out.
-}
find : Mono.MonoExpr -> Found -> Found
find expr acc =
    case expr of
        Mono.MonoVarGlobal _ specId _ ->
            { acc | refs = specId :: acc.refs }

        Mono.MonoVarKernel _ _ "Debug" _ _ ->
            { acc | effects = True }

        Mono.MonoCall _ _ _ _ callInfo ->
            case callInfo.printType of
                Just t ->
                    { acc | printed = t :: acc.printed }

                Nothing ->
                    acc

        _ ->
            acc


{-| Returns `acc` with the closures in `e` that have a lambda-set member, closures
nested in other closures included, though not closures in a closure's captures.
-}
closuresIn : Mono.MonoExpr -> List Closure -> List Closure
closuresIn e acc =
    case e of
        Mono.MonoClosure info body _ ->
            closuresIn body
                (case info.lssMember of
                    Just member ->
                        { member = member, params = List.length info.params, result = Mono.typeOf body } :: acc

                    Nothing ->
                        acc
                )

        Mono.MonoList _ items _ ->
            List.foldl closuresIn acc items

        Mono.MonoCall _ f args _ _ ->
            List.foldl closuresIn (closuresIn f acc) args

        Mono.MonoTailCall _ entries _ ->
            List.foldl (\( _, x ) aa -> closuresIn x aa) acc entries

        Mono.MonoIf branches final _ ->
            closuresIn final
                (List.foldl (\( c, th ) aa -> closuresIn th (closuresIn c aa)) acc branches)

        Mono.MonoLet def body _ ->
            closuresIn body
                (case def of
                    Mono.MonoDef _ bound ->
                        closuresIn bound acc

                    Mono.MonoTailDef _ _ bound ->
                        closuresIn bound acc
                )

        Mono.MonoDestruct _ inner _ ->
            closuresIn inner acc

        Mono.MonoCase _ _ decider branches _ ->
            List.foldl (\( _, x ) aa -> closuresIn x aa)
                (List.foldl closuresIn acc (deciderExprs decider []))
                branches

        Mono.MonoRecordCreate fields _ ->
            List.foldl (\( _, x ) aa -> closuresIn x aa) acc fields

        Mono.MonoRecordAccess inner _ _ ->
            closuresIn inner acc

        Mono.MonoRecordUpdate inner updates _ ->
            List.foldl (\( _, x ) aa -> closuresIn x aa) (closuresIn inner acc) updates

        Mono.MonoTupleCreate _ items _ ->
            List.foldl closuresIn acc (Mono.tupleToList items)

        _ ->
            acc


{-| Returns the expressions at the `Inline` leaves of a decision tree, consed
onto `acc`.
-}
deciderExprs : Mono.Decider Mono.MonoChoice -> List Mono.MonoExpr -> List Mono.MonoExpr
deciderExprs d acc =
    case d of
        Mono.Leaf (Mono.Inline e) ->
            e :: acc

        Mono.Leaf (Mono.Jump _) ->
            acc

        Mono.Chain _ success failure ->
            deciderExprs failure (deciderExprs success acc)

        Mono.FanOut _ tests fallback ->
            deciderExprs fallback
                (List.foldl (\( _, dd ) aa -> deciderExprs dd aa) acc (NE.toList tests))
