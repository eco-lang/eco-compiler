module Compiler.GenerateMlir.HashedSpine exposing
    ( Template, hashedCallOf, hashable
    , push, worthPushing, promotedCallee
    , Row, Eligible, LeafCall, rowOf
    , isSlottableCtor, isCtorCall, isSpineExpr, directCallee, hashedCallsOf, retarget
    )

{-| `Hash.hashed` can keep the hash of a constructor's value in the value's own
object, if the object was made with room for it. Code generation can make that
room, a _slot_, where the argument of `Hash.hashed` is the constructor call
itself. Where the argument is an `if` with the constructor calls in its branches,
or a call of a function that builds the value, the constructor call is out of
sight. This module moves `Hash.hashed` to the constructor calls, by rewriting
monomorphized code just before MLIR is generated from it.

The _spine_ of an expression is its result positions: the expression itself,
the body of a `let` or destructuring, the branches of an `if` (not its
conditions), and the branches of a `case`, whether they are in the leaves of its
decision tree or shared and jumped to. A self tail call inside a tail-recursive
function is a jump of its loop, not a result. Any other expression on the spine is
a _leaf_.

`push` moves a `Hash.hashed` call from a spine expression onto its leaves. A leaf
that is a constructor call becomes `Hash.hashed (Ctor ...)`, which can get a slot,
and any other leaf is hashed where it stands. This is meant for a _hashable_ type,
a custom type held as `!eco.value`. A `Hashed` is an `!eco.value` too, so an `if`
or `case` keeps its MLIR result type.

A function whose result is hashed can get a second entry point, its `$hashed`
worker: the same function with `push` applied to its body, so that it returns the
`Hashed` of its result. `Compiler.GenerateMlir.HashedSpineRun` decides which functions get
one, from a row for each (`rowOf`); such a function is _promoted_. For a promoted `g`, `Hash.hashed (g args)` is generated as a call of
`g$hashed`. The leaves of a worker's body can be such calls too, so the slot can be
made several calls away from the `Hash.hashed` in the source.

@docs Template, hashedCallOf, hashable
@docs push, worthPushing, promotedCallee
@docs Row, Eligible, LeafCall, rowOf
@docs isSlottableCtor, isCtorCall, isSpineExpr, directCallee, hashedCallsOf, retarget

-}

import Compiler.Config as Config
import Compiler.Core.Annotation exposing (Region)
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Traverse as Traverse
import Data.NonEmptyList as NE
import Hash
import Mlir.Mlir exposing (MlirType)


{-| A call of `Hash.hashed` (the kernel `FNV.hashed`) without its argument, from
which `push` makes the calls it puts on the leaves. `resultType` is `Hashed T` for
an argument of type `T`.
-}
type alias Template =
    { region : Region
    , func : Mono.MonoExpr
    , resultType : Mono.MonoType
    , callInfo : Mono.CallInfo
    }


{-| Returns the template and the argument of a call of `Hash.hashed` with one
argument, and `Nothing` for any other expression.
-}
hashedCallOf : Mono.MonoExpr -> Maybe ( Template, Mono.MonoExpr )
hashedCallOf expr =
    case expr of
        Mono.MonoCall region ((Mono.MonoVarKernel _ _ "FNV" "hashed" _) as func) [ arg ] resultType callInfo ->
            Just ( { region = region, func = func, resultType = resultType, callInfo = callInfo }, arg )

        _ ->
            Nothing


{-| Returns whether `t` is a custom type whose ABI type is `!eco.value`, the types
for which `push` is meant.
-}
hashable : Mono.MonoType -> Bool
hashable t =
    case t of
        Mono.MCustom _ _ _ ->
            abiIsValue (Types.monoTypeToAbi t)

        _ ->
            False


{-| Returns whether an ABI type is `!eco.value`.
-}
abiIsValue : MlirType -> Bool
abiIsValue ty =
    ty == Types.ecoValue


{-| Returns `template` changed to take an argument of type `t`: `Hash.hashed` at
`t -> Hashed t` instead of at the type of the call it was taken from.
-}
retarget : Mono.MonoType -> Template -> Template
retarget t template =
    let
        hashedT =
            case template.resultType of
                Mono.MCustom home name [ _ ] ->
                    Mono.mCustom home name [ t ]

                other ->
                    other
    in
    { template
        | resultType = hashedT
        , func =
            case template.func of
                Mono.MonoVarKernel r prefix home name (Mono.MFunction anno _ _) ->
                    Mono.MonoVarKernel r prefix home name (Mono.mFunction anno [ t ] hashedT)

                other ->
                    other
    }



-- ====== SPINE ======


{-| Returns whether an expression has a spine below it: whether it is a `let`, a
destructuring, an `if` or a `case`.
-}
isSpineExpr : Mono.MonoExpr -> Bool
isSpineExpr expr =
    case expr of
        Mono.MonoLet _ _ _ ->
            True

        Mono.MonoDestruct _ _ _ ->
            True

        Mono.MonoIf _ _ _ ->
            True

        Mono.MonoCase _ _ _ _ _ ->
            True

        _ ->
            False


{-| Returns the leaves of the spine of `expr`, put in front of `acc`. A self
tail call is not a leaf.
-}
spineLeaves : Mono.MonoExpr -> List Mono.MonoExpr -> List Mono.MonoExpr
spineLeaves expr acc =
    case expr of
        Mono.MonoLet _ body _ ->
            spineLeaves body acc

        Mono.MonoDestruct _ body _ ->
            spineLeaves body acc

        Mono.MonoIf branches final _ ->
            List.foldl (\( _, branch ) a -> spineLeaves branch a) (spineLeaves final acc) branches

        Mono.MonoCase _ _ decider jumps _ ->
            List.foldl (\( _, branch ) a -> spineLeaves branch a) (deciderLeaves decider acc) jumps

        Mono.MonoTailCall _ _ _ ->
            acc

        _ ->
            expr :: acc


{-| Returns the leaves of the spines of the branches in a decision tree, put in
front of `acc`. The branches it jumps to are left out: they are in the `case`, not
in the tree.
-}
deciderLeaves : Mono.Decider Mono.MonoChoice -> List Mono.MonoExpr -> List Mono.MonoExpr
deciderLeaves decider acc =
    case decider of
        Mono.Leaf (Mono.Inline expr) ->
            spineLeaves expr acc

        Mono.Leaf (Mono.Jump _) ->
            acc

        Mono.Chain _ success failure ->
            deciderLeaves success (deciderLeaves failure acc)

        Mono.FanOut _ edges fallback ->
            List.foldl (\( _, d ) a -> deciderLeaves d a) (deciderLeaves fallback acc) (NE.toList edges)


{-| Returns the `Hash.hashed` of `expr`, with the call made on each leaf of the
spine by `template`. The `let`, `if` and `case` expressions on the spine get the
template's result type, `Hashed T`, and a self tail call is left as it is.

`expr` must have the type `T` the template is for, and `T` must be `hashable`.
Neither is checked.

-}
push : Template -> Mono.MonoExpr -> Mono.MonoExpr
push template expr =
    case expr of
        Mono.MonoLet def body _ ->
            Mono.MonoLet def (push template body) template.resultType

        Mono.MonoDestruct destructor body _ ->
            Mono.MonoDestruct destructor (push template body) template.resultType

        Mono.MonoIf branches final _ ->
            Mono.MonoIf
                (List.map (\( cond, branch ) -> ( cond, push template branch )) branches)
                (push template final)
                template.resultType

        Mono.MonoCase scrutinee root decider jumps _ ->
            Mono.MonoCase scrutinee
                root
                (pushDecider template decider)
                (List.map (\( index, branch ) -> ( index, push template branch )) jumps)
                template.resultType

        Mono.MonoTailCall _ _ _ ->
            expr

        _ ->
            Mono.MonoCall template.region template.func [ expr ] template.resultType template.callInfo


{-| Returns a decision tree with `push` applied to the branches in it. The branches
it jumps to are not in the tree, and `push` changes those itself.
-}
pushDecider : Template -> Mono.Decider Mono.MonoChoice -> Mono.Decider Mono.MonoChoice
pushDecider template decider =
    case decider of
        Mono.Leaf (Mono.Inline expr) ->
            Mono.Leaf (Mono.Inline (push template expr))

        Mono.Leaf (Mono.Jump _) ->
            decider

        Mono.Chain tests success failure ->
            Mono.Chain tests (pushDecider template success) (pushDecider template failure)

        Mono.FanOut path edges fallback ->
            Mono.FanOut path (NE.map (\( test, d ) -> ( test, pushDecider template d )) edges) (pushDecider template fallback)



-- ====== LEAVES ======


{-| Returns the spec that a direct call of a global calls, if the call runs the
spec's code: a flat call whose result is not a function, or a call with exactly the
arguments of the callee's current stage. Gives `Nothing` for any other expression.
-}
directCallee : Mono.MonoExpr -> Maybe Mono.SpecId
directCallee expr =
    case expr of
        Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) _ resultType callInfo ->
            let
                saturated =
                    case callInfo.callKind of
                        Mono.CallDirectFlat ->
                            not (isFunction resultType)

                        Mono.CallDirectKnownSegmentation ->
                            callInfo.isSingleStageSaturated

                        _ ->
                            False
            in
            if saturated then
                Just specId

            else
                Nothing

        _ ->
            Nothing


{-| Returns whether a type is a function type.
-}
isFunction : Mono.MonoType -> Bool
isFunction t =
    case t of
        Mono.MFunction _ _ _ ->
            True

        _ ->
            False


{-| Returns whether a leaf is the call of a constructor that has fields, with all
of them given. `constructors` has the shapes of the constructors.
`Hash.hashed` of such a call can get a slot, but does not where the value has no
object of its own, as with a `Just` represented by its argument.
-}
isSlottableCtor : Reads.SpecTable Mono.CtorShape -> Mono.MonoExpr -> Bool
isSlottableCtor constructors leaf =
    case leaf of
        Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) args _ _ ->
            isCtorCall constructors specId (List.length args)

        _ ->
            False


{-| Returns whether a call of `specId` with `argCount` arguments is that of a constructor
that has fields, with all of them given.
-}
isCtorCall : Reads.SpecTable Mono.CtorShape -> Mono.SpecId -> Int -> Bool
isCtorCall constructors specId argCount =
    case Reads.inSlice specId constructors of
        Just shape ->
            not (List.isEmpty shape.fieldTypes) && argCount == List.length shape.fieldTypes

        Nothing ->
            False


{-| Returns the spec that `leaf` calls, if it is a direct call with all the
arguments and the spec has a `$hashed` worker, that is, a row in `workers`.
-}
promotedCallee : Reads.SpecTable a -> Mono.MonoExpr -> Maybe Mono.SpecId
promotedCallee workers leaf =
    case directCallee leaf of
        Just specId ->
            Maybe.map (\_ -> specId) (Reads.inSlice specId workers)

        Nothing ->
            Nothing


{-| Returns whether there is a use in pushing `Hash.hashed` into `expr`: it is a
`let`, a destructuring, an `if` or a `case` of a hashable type, and at least one of
its leaves is a constructor call with fields or calls a promoted function.
-}
worthPushing : Reads.SpecTable Mono.CtorShape -> Reads.SpecTable a -> Mono.MonoExpr -> Bool
worthPushing constructors workers expr =
    isSpineExpr expr
        && hashable (Mono.typeOf expr)
        && List.any (\leaf -> isSlottableCtor constructors leaf || promotedCallee workers leaf /= Nothing) (spineLeaves expr [])



-- ====== ROWS ======


{-| What a node adds to the decision which specs get a worker, from the node alone. It can be
kept from an earlier build, under the symbol of its spec and with the symbols of the specs
in it in place of their SpecIds.

`seeds` are the specs that a leaf of a hashable argument of a `Hash.hashed` call in the
node calls directly, each with the template of that call. `eligible` is `Nothing` unless
the node may get a worker itself.

-}
type alias Row =
    { seeds : List ( Mono.SpecId, Template )
    , eligible : Maybe Eligible
    }


{-| A spec that may get a worker: its result type, and the leaves of its body that are
calls of a global.
-}
type alias Eligible =
    { resultType : Mono.MonoType
    , leaves : List LeafCall
    }


{-| A leaf that is a call of the global `callee` with `args` arguments. `direct` is
whether it is a call that `directCallee` accepts.
-}
type alias LeafCall =
    { callee : Mono.SpecId
    , args : Int
    , direct : Bool
    }


{-| Returns the row of a node, or `Nothing` when it adds nothing. There are no rows while
`hashIntrinsic` or `hashedSpine` is off.
-}
rowOf : Config.EcoConfig -> Mono.MonoNode -> Maybe Row
rowOf config node =
    if not (config.hashIntrinsic && config.hashedSpine) then
        Nothing

    else
        let
            seeds : List ( Mono.SpecId, Template )
            seeds =
                List.concatMap
                    (\( template, arg ) ->
                        if hashable (Mono.typeOf arg) then
                            List.filterMap (\leaf -> Maybe.map (\sid -> ( sid, template )) (directCallee leaf)) (spineLeaves arg [])

                        else
                            []
                    )
                    (hashedCallsOf node [])
        in
        case ( seeds, eligibleBody node ) of
            ( [], Nothing ) ->
                Nothing

            ( _, eligible ) ->
                Just
                    { seeds = seeds
                    , eligible = Maybe.map (\( body, resultType ) -> { resultType = resultType, leaves = List.filterMap leafCallOf (spineLeaves body []) }) eligible
                    }


{-| Returns the call of a global that a leaf is, if it is one.
-}
leafCallOf : Mono.MonoExpr -> Maybe LeafCall
leafCallOf leaf =
    case leaf of
        Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) args _ _ ->
            Just { callee = specId, args = List.length args, direct = directCallee leaf /= Nothing }

        _ ->
            Nothing


{-| Returns the body and the result type of a node that may get a worker: a
definition that is a closure, or a `MonoTailFunc`, whose result type is hashable.
Gives `Nothing` for any other node.
-}
eligibleBody : Mono.MonoNode -> Maybe ( Mono.MonoExpr, Mono.MonoType )
eligibleBody node =
    case node of
        Mono.MonoDefine (Mono.MonoClosure _ body _) monoType ->
            case monoType of
                Mono.MFunction _ _ ret ->
                    resultIfHashable body (Hash.value ret)

                _ ->
                    Nothing

        Mono.MonoTailFunc params body monoType ->
            let
                ( argTypes, final ) =
                    Mono.decomposeFunctionType monoType
            in
            if List.length argTypes == List.length params then
                resultIfHashable body final

            else
                Nothing

        _ ->
            Nothing


{-| Returns `body` with its type `t` if that type is hashable.
-}
resultIfHashable : Mono.MonoExpr -> Mono.MonoType -> Maybe ( Mono.MonoExpr, Mono.MonoType )
resultIfHashable body t =
    if hashable t then
        Just ( body, t )

    else
        Nothing


{-| Returns the `Hash.hashed` calls in the code of a node, each with its argument, the
last one first, put in front of `acc`.
-}
hashedCallsOf : Mono.MonoNode -> List ( Template, Mono.MonoExpr ) -> List ( Template, Mono.MonoExpr )
hashedCallsOf node acc =
    List.foldl
        (\root a ->
            Traverse.foldExprAccFirst
                (\a2 e ->
                    case hashedCallOf e of
                        Just call ->
                            call :: a2

                        Nothing ->
                            a2
                )
                a
                root
        )
        acc
        (nodeExprs node)


{-| Returns the expression that holds a node's code, for a definition, a
`MonoTailFunc` or a port, and none for any other node.
-}
nodeExprs : Mono.MonoNode -> List Mono.MonoExpr
nodeExprs node =
    case node of
        Mono.MonoDefine expr _ ->
            [ expr ]

        Mono.MonoTailFunc _ expr _ ->
            [ expr ]

        Mono.MonoPortIncoming expr _ ->
            [ expr ]

        Mono.MonoPortOutgoing expr _ ->
            [ expr ]

        _ ->
            []
