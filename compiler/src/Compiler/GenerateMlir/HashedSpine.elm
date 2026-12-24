module Compiler.GenerateMlir.HashedSpine exposing
    ( Template, hashedCallOf, hashable
    , push, worthPushing, promotedCallee
    , Promotion, promote, census
    )

{-| `Hash.hashed (Ctor ...)` gives the constructor's own object a hash slot and
returns a view of it (CGEN_097, HEAP_090, HEAP_091), but only when the
constructor is built right there. This module carries that through `if`,
`case` and `let`, and through calls, by rewriting monomorphized code just before
it is generated (plans/hashed-result-workers.md).

The _spine_ of an expression is its result positions: the expression itself,
the body of a `let` or destructuring, every branch of an `if` (not its
conditions), and every leaf of a `case` decision tree and every shared branch it
jumps to. A self tail call inside a tail-recursive function is a jump of its
loop, not a result. Every other expression on the spine is a _leaf_; a tuple is
a leaf too.

`push` moves a `Hash.hashed` call from a spine expression onto each of its
leaves, so that a leaf that builds a constructor is generated as
`Hash.hashed (Ctor ...)` and slotted, and any other leaf is hashed as before.
The spine is only pushed into for a _hashable_ type, a custom type held as
`!eco.value`: every branch then yields a `Hashed` view, which is also
`!eco.value`, so the `if` or `case` keeps its MLIR result type.

A function whose result is hashed can get a second entry point, its `$hashed`
worker: the same function with `push` applied to its body, so that it returns
its result already hashed, slotted where the result is built. `promote` decides
which functions get one. A leaf `Hash.hashed (g args)` with `g` promoted is
generated as a call to `g$hashed`, which carries the slot through any number of
direct calls.

@docs Template, hashedCallOf, hashable
@docs push, worthPushing, promotedCallee
@docs Promotion, promote, census

-}

import Array exposing (Array)
import Bitwise
import Compiler.Config as Config
import Compiler.Core.Annotation exposing (Region)
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Data.NonEmptyList as NE
import Dict
import Hash
import Kv exposing (Kv)
import Mlir.Mlir exposing (MlirType)


{-| A `Hash.hashed` call (the kernel `FNV.hashed`), without its argument: the
call `push` puts on each leaf. `resultType` is `Hashed T` for an argument of
type `T`.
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


{-| Returns whether a spine of type `t` may be pushed into: `t` is a custom type
whose ABI type is `!eco.value`.
-}
hashable : Mono.MonoType -> Bool
hashable t =
    case t of
        Mono.MCustom _ _ _ ->
            abiIsValue (Types.monoTypeToAbi t)

        _ ->
            False


abiIsValue : MlirType -> Bool
abiIsValue ty =
    ty == Types.ecoValue


{-| Returns the template for a leaf of type `t`: `Hash.hashed` at `t -> Hashed t`
instead of at the type `template` was taken for.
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


{-| Returns whether an expression has a spine below it: a `let`, a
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


{-| Returns `expr` with `template`'s `Hash.hashed` moved onto each leaf of its
spine. Every spine expression is given the template's result type, `Hashed T`.
A self tail call is left as it is.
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


{-| Returns the spec a call reaches and its arguments when the call is a
saturated direct call of a global: the call kinds `trySretLetBinding` (Expr)
accepts.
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


isFunction : Mono.MonoType -> Bool
isFunction t =
    case t of
        Mono.MFunction _ _ _ ->
            True

        _ ->
            False


{-| Returns whether a leaf builds a constructor that has fields, which
`Hash.hashed` of it can slot.
-}
isSlottableCtor : Kv Int Mono.CtorShape -> Mono.MonoExpr -> Bool
isSlottableCtor ctorBySpec leaf =
    case leaf of
        Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) args _ _ ->
            case Kv.get specId ctorBySpec of
                Just shape ->
                    not (List.isEmpty shape.fieldTypes) && List.length args == List.length shape.fieldTypes

                Nothing ->
                    False

        _ ->
            False


{-| Returns the spec a leaf calls when that spec has a `$hashed` worker.
-}
promotedCallee : Kv Int a -> Mono.MonoExpr -> Maybe Mono.SpecId
promotedCallee promoted leaf =
    case directCallee leaf of
        Just specId ->
            if Kv.member specId promoted then
                Just specId

            else
                Nothing

        Nothing ->
            Nothing


{-| Returns whether pushing `Hash.hashed` into `expr` slots anything: `expr` is a
spine expression of hashable type and one of its leaves builds a constructor with
fields or calls a promoted function. Otherwise `Hash.hashed expr` is generated
as before.
-}
worthPushing : Kv Int Mono.CtorShape -> Kv Int a -> Mono.MonoExpr -> Bool
worthPushing ctorBySpec promoted expr =
    isSpineExpr expr
        && hashable (Mono.typeOf expr)
        && List.any (\leaf -> isSlottableCtor ctorBySpec leaf || promotedCallee promoted leaf /= Nothing) (spineLeaves expr [])



-- ====== PROMOTION ======


{-| The result of `promote`: `promoted` maps each spec that gets a `$hashed`
worker to the template its leaves use; `demanded` counts the specs some spine
calls, before the use rule.
-}
type alias Promotion =
    { promoted : Kv Int Template
    , demanded : Int
    , conflicts : ( Int, Int ) -- (a later template differs from the kept one, ... beyond regions)
    }


{-| The body and result type of a spec that may get a worker: a top-level
closure or a tail-recursive function whose full result is hashable, and not one
`excluded` names (the `$sret` and `$psplit` specs).
-}
eligibleBody : Array (Maybe Mono.MonoNode) -> (Int -> Bool) -> Mono.SpecId -> Maybe ( Mono.MonoExpr, Mono.MonoType )
eligibleBody nodes excluded specId =
    if excluded specId then
        Nothing

    else
        case Array.get specId nodes of
            Just (Just (Mono.MonoDefine (Mono.MonoClosure _ body _) monoType)) ->
                case monoType of
                    Mono.MFunction _ _ ret ->
                        resultIfHashable body (Hash.value ret)

                    _ ->
                        Nothing

            Just (Just (Mono.MonoTailFunc params body monoType)) ->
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


resultIfHashable : Mono.MonoExpr -> Mono.MonoType -> Maybe ( Mono.MonoExpr, Mono.MonoType )
resultIfHashable body t =
    if hashable t then
        Just ( body, t )

    else
        Nothing


{-| Every `Hash.hashed` call in the program, with its argument.
-}
hashedCalls : Array (Maybe Mono.MonoNode) -> List ( Template, Mono.MonoExpr )
hashedCalls nodes =
    Array.foldl
        (\maybeNode acc ->
            case maybeNode of
                Just node ->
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

                Nothing ->
                    acc
        )
        []
        nodes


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


{-| Decides which specs get a `$hashed` worker, in two passes
(plans/hashed-result-workers.md 2.4).

Demand: a spec is demanded when a leaf of the spine of a hashable `Hash.hashed`
argument, or of a demanded spec's body, is a saturated direct call to it, and it
is eligible (`eligibleBody`). Use: a demanded spec is kept when a leaf of its
spine builds a constructor with fields or calls a kept spec, to a fixpoint. Only
kept specs get a worker, and only calls to kept specs are generated as calls to
one, so every such call has its worker.

Nothing is promoted while `hashIntrinsic` or `hashedSpine` is off.

-}
promote : Config.EcoConfig -> Array (Maybe Mono.MonoNode) -> Kv Int Mono.CtorShape -> (Int -> Bool) -> Promotion
promote config nodes ctorBySpec excluded =
    if not (config.hashIntrinsic && config.hashedSpine) then
        { promoted = Kv.empty, demanded = 0, conflicts = ( 0, 0 ) }

    else
        let
            -- each demanded spec: its template and its spine's leaves
            seeds : List ( Mono.SpecId, Template )
            seeds =
                List.concatMap
                    (\( template, arg ) ->
                        if hashable (Mono.typeOf arg) then
                            List.filterMap (\leaf -> Maybe.map (\sid -> ( sid, template )) (directCallee leaf)) (spineLeaves arg [])

                        else
                            []
                    )
                    (hashedCalls nodes)

            -- A spec keeps the first template that reaches it. Which one cannot reach the
            -- output: `retarget` gives the template the spec's own result type, and every
            -- reader (`generateHashedWorker`, `push`, the kernel signature, the constant
            -- `CallInfo`) ignores what else two templates differ in, their source region.
            -- The probe test.permutePicks bit 1 takes the last one instead, and the
            -- conflicts are counted.
            lastWins =
                Bitwise.and config.test.permutePicks 1 /= 0

            demand : List ( Mono.SpecId, Template ) -> ( Kv Int ( Template, List Mono.MonoExpr ), ( Int, Int ) ) -> ( Kv Int ( Template, List Mono.MonoExpr ), ( Int, Int ) )
            demand work ( acc, ( nAny, nBeyond ) ) =
                case work of
                    [] ->
                        ( acc, ( nAny, nBeyond ) )

                    ( specId, template ) :: rest ->
                        case Kv.get specId acc of
                            Just ( prior, priorLeaves ) ->
                                if not (lastWins || config.hashedCensus) then
                                    demand rest ( acc, ( nAny, nBeyond ) )

                                else
                                    case eligibleBody nodes excluded specId of
                                        Just ( _, resultType ) ->
                                            let
                                                other =
                                                    retarget resultType template

                                                differs =
                                                    other /= prior

                                                beyond =
                                                    differs && not (sameButRegions other prior)

                                                counts =
                                                    ( if differs then nAny + 1 else nAny, if beyond then nBeyond + 1 else nBeyond )
                                            in
                                            if lastWins then
                                                demand rest ( Kv.insert specId ( other, priorLeaves ) acc, counts )

                                            else
                                                demand rest ( acc, counts )

                                        Nothing ->
                                            demand rest ( acc, ( nAny, nBeyond ) )

                            Nothing ->
                                case eligibleBody nodes excluded specId of
                                    Just ( body, resultType ) ->
                                        let
                                            own =
                                                retarget resultType template

                                            leaves =
                                                spineLeaves body []

                                            next =
                                                List.filterMap (\leaf -> Maybe.map (\sid -> ( sid, own )) (directCallee leaf)) leaves
                                        in
                                        demand (next ++ rest) ( Kv.insert specId ( own, leaves ) acc, ( nAny, nBeyond ) )

                                    Nothing ->
                                        demand rest ( acc, ( nAny, nBeyond ) )

            ( demanded, conflicts ) =
                demand seeds ( Kv.empty, ( 0, 0 ) )

            useful : Kv Int () -> ( Template, List Mono.MonoExpr ) -> Bool
            useful soFar ( _, leaves ) =
                List.any (\leaf -> isSlottableCtor ctorBySpec leaf || promotedCallee soFar leaf /= Nothing) leaves

            keep : Kv Int () -> Kv Int ()
            keep soFar =
                let
                    next =
                        Kv.foldUnordered
                            (\specId entry acc ->
                                if not (Kv.member specId acc) && useful acc entry then
                                    Kv.insert specId () acc

                                else
                                    acc
                            )
                            soFar
                            demanded
                in
                if Kv.size next == Kv.size soFar then
                    soFar

                else
                    keep next

            kept =
                keep Kv.empty
        in
        { promoted =
            Kv.foldUnordered
                (\specId ( template, _ ) acc ->
                    if Kv.member specId kept then
                        Kv.insert specId template acc

                    else
                        acc
                )
                Kv.empty
                demanded
        , demanded = Kv.size demanded
        , conflicts = conflicts
        }


{-| Whether two templates are equal once their source regions are ignored
(`Promotion.conflicts`).
-}
sameButRegions : Template -> Template -> Bool
sameButRegions a b =
    let
        strip t =
            { t
                | region = b.region
                , func =
                    case t.func of
                        Mono.MonoVarKernel _ prefix home name ty ->
                            Mono.MonoVarKernel b.region prefix home name ty

                        other ->
                            other
            }
    in
    strip a == strip b



-- ====== CENSUS ======


{-| A census of the program's `Hash.hashed` call sites by argument, for the
`hashedCensus` report: a constructor built in place (slotted before this plan);
a spine `push` slots something in; a call to a promoted spec; a call to an
eligible-looking spec that was not promoted; and anything else. Then the specs
demanded and promoted.
-}
census : Array (Maybe Mono.MonoNode) -> Kv Int Mono.CtorShape -> Promotion -> String
census nodes ctorBySpec promotion =
    let
        classify ( _, arg ) =
            if isSlottableCtor ctorBySpec arg then
                "ctor"

            else if worthPushing ctorBySpec promotion.promoted arg then
                "spine"

            else if promotedCallee promotion.promoted arg /= Nothing then
                "worker"

            else if directCallee arg /= Nothing then
                "call"

            else if isSpineExpr arg then
                "spine-unslotted"

            else
                "other"

        counts =
            List.foldl (\call acc -> Dict.update (classify call) (\n -> Just (Maybe.withDefault 0 n + 1)) acc) Dict.empty (hashedCalls nodes)

        line ( key, n ) =
            "hashed-census: sites " ++ key ++ " " ++ String.fromInt n
    in
    String.join "\n"
        (List.map line (Dict.toList counts)
            ++ [ "hashed-census: specs demanded " ++ String.fromInt promotion.demanded
               , "hashed-census: specs promoted " ++ String.fromInt (Kv.size promotion.promoted)
               , "hashed-census: template conflicts " ++ String.fromInt (Tuple.first promotion.conflicts) ++ " beyond-region " ++ String.fromInt (Tuple.second promotion.conflicts)
               ]
        )
