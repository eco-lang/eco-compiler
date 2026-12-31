module Compiler.GenerateMlir.StructReturn exposing
    ( Row, Spine(..), LeafCall, rowOf
    , Key, keyOf, spineFits, ctorLeafFits
    )

{-| A function whose result is a small tuple normally allocates it, and its caller often
takes it apart at once. Such a function can get a second entry point, its `$sret` worker,
which returns the fields as separate results. The function is then _promoted_. This
module decides which functions are.

Whether a function is promoted depends on its own body and, with `sretFresh`, on the
functions it calls. It does not depend on its callers: if it did, a new use of a function
in one module would change the code of the function and of its callers in others. A worker
that nobody calls costs one more call, from the function to its worker.

The decision is made in two parts. `rowOf` says what one node adds to it, from that node and
the constructors of its result type alone. `Compiler.GenerateMlir.StructReturnRun` decides from
the rows of all the nodes, without seeing one. It asks two things about the callee of a leaf:
which constructor it is, and whether it is promoted with the same `Key`.

A row can be kept from an earlier build, under the symbol of its specialization and with the
symbols of the callees in place of their SpecIds.

@docs Row, Spine, LeafCall, rowOf
@docs Key, keyOf, spineFits, ctorLeafFits

-}

import Compiler.Config as Config
import Compiler.Core.Name as Name
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Mono as Mono
import Data.NonEmptyList as NE
import Hash
import Mlir.Mlir exposing (MlirType)



-- ====== ROWS ======


{-| A function that could be promoted: whether it is a tail-recursive one, the layout and
slot types of its result, and the leaves of its result spine.

The _result spine_ is the body, followed through the bodies of `let` and
destructuring and into every branch of an `if` or `case`.

-}
type alias Row =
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


{-| Returns the row of a node, or `Nothing` unless it is a function with at least one
parameter whose result has a type that can be promoted. `ctorShapes` gives the constructors of the result's type,
and `config.repr.sretCtors` says whether a type with one constructor of two or three
fields can be promoted as a tuple can. There are no rows with `sretResults` off.
-}
rowOf : Config.EcoConfig -> Mono.LayoutMap (List Mono.CtorShape) -> Mono.MonoNode -> Maybe Row
rowOf config ctorShapes node =
    if not config.sretResults then
        Nothing

    else
        case node of
            Mono.MonoDefine (Mono.MonoClosure closureInfo body _) monoType ->
                if List.isEmpty closureInfo.params then
                    Nothing

                else
                    candidateOf config ctorShapes False (Ctx.closureResultType monoType) body

            Mono.MonoTailFunc params body monoType ->
                if config.sretTailFuncs then
                    candidateOf config ctorShapes True (Ctx.residualResultType (List.length params) monoType) body

                else
                    Nothing

            _ ->
                Nothing


{-| Returns the row of a function with this result type and body, if it has one.
-}
candidateOf :
    Config.EcoConfig
    -> Mono.LayoutMap (List Mono.CtorShape)
    -> Bool
    -> Mono.MonoType
    -> Mono.MonoExpr
    -> Maybe Row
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
have the slot types `key.slotTypes`. `callee` is the constructor called, if it is one.
-}
ctorLeafFits : Key -> LeafCall -> Maybe Mono.CtorShape -> Bool
ctorLeafFits key call callee =
    case ( key.ctor, callee ) of
        ( Just ctorName, Just shape ) ->
            (shape.name == ctorName)
                && (call.args == List.length shape.fieldTypes)
                && (Maybe.map (\layout -> Mono.tupleToList (Types.tupleSlotTypes layout)) (fieldsLayout shape) == Just key.slotTypes)

        _ ->
            False
