module Compiler.GenerateMlir.StructReturn exposing
    ( Facts, noFacts, factsOf
    , promoted
    )

{-| A function whose result is a small tuple normally allocates it, and its caller often
takes it apart at once. Such a function can get a second entry point, its `$sret` worker,
which returns the fields as separate results. The function is then _promoted_. This
module decides which functions are.

Whether a function is promoted depends on its own body, on its callers and, with
`sretFresh`, on the functions it calls. So the decision is made in two parts. `factsOf`
says what one node adds to it, from that node alone, and `promoted` decides from the
facts of all the nodes, without seeing one. The facts of a node can therefore be kept
from an earlier build.

@docs Facts, noFacts, factsOf
@docs promoted

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Core.Name as Name
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash
import Kv exposing (Kv)
import Mlir.Mlir exposing (MlirType)
import Set exposing (Set)



-- ====== FACTS ======


{-| What a node adds to the decision.

`candidate` is `Nothing` unless the node is a function with at least one parameter whose
result has a type that can be promoted. `letCalls` are the specs whose result a `let`
of the node binds, each once.

-}
type alias Facts =
    { candidate : Maybe Candidate
    , letCalls : List Int
    }


{-| A function that could be promoted: whether it is a tail-recursive one, the layout and
slot types of its result, and the leaves of its result spine.

The _result spine_ is the body, followed through the bodies of `let` and
destructuring and into every branch of an `if` or `case`.

-}
type alias Candidate =
    { tailFunc : Bool
    , info : Ctx.SretInfo
    , spine : Spine
    }


{-| The leaves of a result spine. `Unfit` has a leaf that rules the function out. Every
leaf of `Fit` is a tuple literal with the slot types of the result, a tail call of a
tail-recursive function, or one of the calls listed, which the promotion depends on.
-}
type Spine
    = Unfit
    | Fit (List LeafCall)


{-| A direct call at a leaf: the spec called and the number of arguments.
-}
type alias LeafCall =
    { callee : Int, args : Int }


{-| The facts of a node that adds nothing.
-}
noFacts : Facts
noFacts =
    { candidate = Nothing, letCalls = [] }


{-| Returns the facts of a node. `ctorShapes` gives the constructors of the result's type,
and `config.repr.sretCtors` says whether a type with one constructor of two or three
fields can be promoted as a tuple can. There are no facts with `sretResults` off.
-}
factsOf : Config.EcoConfig -> Mono.LayoutMap (List Mono.CtorShape) -> Mono.MonoNode -> Facts
factsOf config ctorShapes node =
    if not config.sretResults then
        noFacts

    else
        case node of
            Mono.MonoDefine expr monoType ->
                { candidate =
                    case expr of
                        Mono.MonoClosure closureInfo body _ ->
                            if List.isEmpty closureInfo.params then
                                Nothing

                            else
                                candidateOf config ctorShapes False (Ctx.closureResultType monoType) body

                        _ ->
                            Nothing
                , letCalls = letCallsOf expr
                }

            Mono.MonoTailFunc params body monoType ->
                { candidate =
                    if config.sretTailFuncs then
                        candidateOf config ctorShapes True (Ctx.residualResultType (List.length params) monoType) body

                    else
                        Nothing
                , letCalls = letCallsOf body
                }

            _ ->
                noFacts


{-| Returns the candidate a function with this result type and body is, if any.
-}
candidateOf :
    Config.EcoConfig
    -> Mono.LayoutMap (List Mono.CtorShape)
    -> Bool
    -> Mono.MonoType
    -> Mono.MonoExpr
    -> Maybe Candidate
candidateOf config ctorShapes tailFunc resultType body =
    infoOf config.repr.sretCtors ctorShapes resultType
        |> Maybe.map
            (\info ->
                { tailFunc = tailFunc
                , info = info
                , spine = spineOf { tailFunc = tailFunc, key = keyOf info } body (Fit [])
                }
            )


{-| Returns the result promotion of a function whose result type is `resultType`: its
layout and slot types when `resultType` is a tuple or, with `ctors`, a custom type
with one constructor of two or three fields, whose fields are then laid out as a
tuple's. Returns `Nothing` for any other type.
-}
infoOf : Bool -> Mono.LayoutMap (List Mono.CtorShape) -> Mono.MonoType -> Maybe Ctx.SretInfo
infoOf ctors ctorShapes resultType =
    case resultType of
        Mono.MTuple ts ->
            let
                layout =
                    Types.computeTupleLayout (Mono.tupleMap Hash.value ts)
            in
            Just { layout = layout, slotTypes = Types.tupleSlotTypes layout, ctor = Nothing }

        Mono.MCustom _ _ _ ->
            if ctors then
                case Mono.layoutMapGet resultType ctorShapes of
                    Just [ shape ] ->
                        fieldsLayout shape
                            |> Maybe.map (\layout -> { layout = layout, slotTypes = Types.tupleSlotTypes layout, ctor = Just shape })

                    _ ->
                        Nothing

            else
                Nothing

        _ ->
            Nothing


{-| Returns the layout of a constructor's fields as a tuple's, if it has two or three.
-}
fieldsLayout : Mono.CtorShape -> Maybe Types.TupleLayout
fieldsLayout shape =
    case shape.fieldTypes of
        [ a, b ] ->
            Just (Types.computeTupleLayout (Mono.T2 a b))

        [ a, b, c ] ->
            Just (Types.computeTupleLayout (Mono.T3 a b c))

        _ ->
            Nothing


{-| What a leaf of a result spine must be for a promotion: its slot types, and the
constructor it must call when the result is a custom type.
-}
type alias Key =
    { slotTypes : List MlirType
    , ctor : Maybe Name.Name
    }


{-| Returns what a leaf must be for the promotion `info`.
-}
keyOf : Ctx.SretInfo -> Key
keyOf info =
    { slotTypes = Mono.tupleToList info.slotTypes
    , ctor = Maybe.map .name info.ctor
    }


{-| Adds the leaves of the result spine of `expr` to `acc`.

Comparing the arity of a tuple literal is not enough: a tuple in the body may be
specialized differently from the function's declared result type, and a tuple whose slot
is boxed where the result's is unboxed cannot be returned through the worker.

A tail call goes round the loop of its function again and does not return, so it does not
rule a tail-recursive function out.

-}
spineOf : { tailFunc : Bool, key : Key } -> Mono.MonoExpr -> Spine -> Spine
spineOf rules expr acc =
    case acc of
        Unfit ->
            Unfit

        Fit calls ->
            case expr of
                Mono.MonoTupleCreate _ _ leafType ->
                    if rules.key.ctor == Nothing && tupleSlots leafType == Just rules.key.slotTypes then
                        acc

                    else
                        Unfit

                Mono.MonoCall _ (Mono.MonoVarGlobal _ callee _) args _ _ ->
                    Fit ({ callee = callee, args = List.length args } :: calls)

                Mono.MonoTailCall _ _ _ ->
                    if rules.tailFunc then
                        acc

                    else
                        Unfit

                Mono.MonoLet _ body _ ->
                    spineOf rules body acc

                Mono.MonoDestruct _ body _ ->
                    spineOf rules body acc

                Mono.MonoIf branches final _ ->
                    List.foldl (\( _, branch ) a -> spineOf rules branch a) (spineOf rules final acc) branches

                Mono.MonoCase _ _ decider jumps _ ->
                    List.foldl (\( _, branch ) a -> spineOf rules branch a) (deciderSpine rules decider acc) jumps

                _ ->
                    Unfit


{-| Applies `spineOf` to every inline leaf of a `case` decision tree. The branches it
jumps to are in the `case`, not in the tree.
-}
deciderSpine : { tailFunc : Bool, key : Key } -> Mono.Decider Mono.MonoChoice -> Spine -> Spine
deciderSpine rules decider acc =
    case decider of
        Mono.Leaf (Mono.Inline expr) ->
            spineOf rules expr acc

        Mono.Leaf (Mono.Jump _) ->
            acc

        Mono.Chain _ success failure ->
            deciderSpine rules failure (deciderSpine rules success acc)

        Mono.FanOut _ edges fallback ->
            List.foldl (\( _, d ) a -> deciderSpine rules d a) (deciderSpine rules fallback acc) (NE.toList edges)


{-| Returns the slot types of a tuple type, and `Nothing` for any other type.
-}
tupleSlots : Mono.MonoType -> Maybe (List MlirType)
tupleSlots monoType =
    case monoType of
        Mono.MTuple ts ->
            Just (Mono.tupleToList (Types.tupleSlotTypes (Types.computeTupleLayout (Mono.tupleMap Hash.value ts))))

        _ ->
            Nothing


{-| Returns the specs that a direct call in `expr` calls whose result a `let` binds.
-}
letCallsOf : Mono.MonoExpr -> List Int
letCallsOf expr =
    let
        collect : Mono.MonoExpr -> Set Int -> Set Int
        collect e acc =
            case e of
                Mono.MonoLet (Mono.MonoDef _ (Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) _ _ _)) _ _ ->
                    Set.insert specId acc

                _ ->
                    acc
    in
    Set.toList (MonoTraverse.foldExpr collect Set.empty expr)



-- ====== THE DECISION ======


{-| Returns the promoted specs by SpecId, each with the layout and slot types of its
result, from the facts of the nodes, by SpecId. `ctorBySpec` gives the constructor of
each constructor spec.

A spec is a base member when it is a candidate, some `let` binds the result of a direct
call to it, and every leaf of its result spine fits: it is a tuple literal, or for a
custom type a saturated call of the constructor, with the slot types of the result.
Without such a `let` the worker would only add a hop.

When `sretFresh` is on, a leaf of a definition may also be a direct call to a member
(itself included) with the same result (`greatest`).

-}
promoted : Config.EcoConfig -> Kv Int Mono.CtorShape -> Array (Maybe Facts) -> Kv Int Ctx.SretInfo
promoted config ctorBySpec facts =
    let
        letCalled : Set Int
        letCalled =
            Array.foldl
                (\maybeFacts acc ->
                    case maybeFacts of
                        Just f ->
                            List.foldl Set.insert acc f.letCalls

                        Nothing ->
                            acc
                )
                Set.empty
                facts

        candidates : List ( Int, Candidate )
        candidates =
            Array.foldl
                (\maybeFacts ( specId, acc ) ->
                    case Maybe.andThen .candidate maybeFacts of
                        Just c ->
                            if Set.member specId letCalled then
                                ( specId + 1, ( specId, c ) :: acc )

                            else
                                ( specId + 1, acc )

                        Nothing ->
                            ( specId + 1, acc )
                )
                ( 0, [] )
                facts
                |> Tuple.second

        base : Candidate -> Bool
        base c =
            spineFits (ctorLeafFits ctorBySpec (keyOf c.info)) c.spine

        admitted : List ( Int, Candidate )
        admitted =
            List.filter (\( _, c ) -> (config.sretFresh && not c.tailFunc) || base c) candidates

        table : Kv Int Ctx.SretInfo
        table =
            List.foldl (\( specId, c ) acc -> Kv.insert specId c.info acc) Kv.empty admitted
    in
    if config.sretFresh then
        greatest ctorBySpec (List.filter (\( _, c ) -> not c.tailFunc) admitted) table

    else
        table


{-| Tells whether a spine fits, given which of its calls do.
-}
spineFits : (LeafCall -> Bool) -> Spine -> Bool
spineFits callFits spine =
    case spine of
        Unfit ->
            False

        Fit calls ->
            List.all callFits calls


{-| Tells whether a call is a saturated call of the constructor `key.ctor` whose fields
have the slot types `key.slotTypes`.
-}
ctorLeafFits : Kv Int Mono.CtorShape -> Key -> LeafCall -> Bool
ctorLeafFits ctorBySpec key call =
    case ( key.ctor, Kv.get call.callee ctorBySpec ) of
        ( Just ctorName, Just shape ) ->
            (shape.name == ctorName)
                && (call.args == List.length shape.fieldTypes)
                && (Maybe.map (\layout -> Mono.tupleToList (Types.tupleSlotTypes layout)) (fieldsLayout shape) == Just key.slotTypes)

        _ ->
            False


{-| Returns the greatest fixpoint of the `sretFresh` rule, starting from `table`, by a
worklist with no pass limit. `definitions` are the members that are not tail-recursive.

Each of them is checked once; one with a leaf that is neither a fitting constructor call
nor a call to a member of the current table with the same result is dropped, and the
members that call it at a leaf are checked again. Whether a member passes is monotone in
the table (a smaller table admits no more), so the greatest fixpoint is unique, the order
of the checks does not matter, and each drop removes a member, so it ends. At the fixpoint
a surviving definition's leaves are literals, constructor calls or calls to surviving
members, which is the consistency code generation needs. Tail-recursive functions are not
checked again, because their leaves do not depend on the table.

A least fixpoint cannot admit a group of functions whose result leaves are
calls to each other, as in a recursive descent where each case calls the next:
each waits for another to be admitted first. Starting from every candidate and
removing failures admits them. It also admits a cycle that has no literal
anywhere in it, but such functions agree with each other, so the table
is still consistent.

-}
greatest : Kv Int Mono.CtorShape -> List ( Int, Candidate ) -> Kv Int Ctx.SretInfo -> Kv Int Ctx.SretInfo
greatest ctorBySpec definitions table =
    let
        spines : Dict Int Spine
        spines =
            List.foldl (\( specId, c ) acc -> Dict.insert specId c.spine acc) Dict.empty definitions

        -- For each member, the members whose result spine calls it at a leaf.
        callersOf : Dict Int (List Int)
        callersOf =
            List.foldl
                (\( specId, c ) acc ->
                    case c.spine of
                        Fit calls ->
                            List.foldl (\call a -> Dict.update call.callee (\v -> Just (specId :: Maybe.withDefault [] v)) a) acc calls

                        Unfit ->
                            acc
                )
                Dict.empty
                definitions

        fits : Key -> Kv Int Ctx.SretInfo -> LeafCall -> Bool
        fits key members call =
            ctorLeafFits ctorBySpec key call || Maybe.map keyOf (Kv.get call.callee members) == Just key

        go : List Int -> Kv Int Ctx.SretInfo -> Kv Int Ctx.SretInfo
        go work members =
            case work of
                [] ->
                    members

                specId :: rest ->
                    case ( Kv.get specId members, Dict.get specId spines ) of
                        ( Just info, Just spine ) ->
                            if spineFits (fits (keyOf info) members) spine then
                                go rest members

                            else
                                go (Maybe.withDefault [] (Dict.get specId callersOf) ++ rest) (Kv.remove specId members)

                        _ ->
                            go rest members
    in
    go (List.map Tuple.first definitions) table
