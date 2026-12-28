module Compiler.GenerateMlir.HashedSpine exposing
    ( Template, hashedCallOf, hashable
    , push, worthPushing, promotedCallee
    , Facts, noFacts, factsOf
    , Promotion, promote, census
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
`Hashed` of its result. `promote` decides which functions get one; such a function
is _promoted_. For a promoted `g`, `Hash.hashed (g args)` is generated as a call of
`g$hashed`. The leaves of a worker's body can be such calls too, so the slot can be
made several calls away from the `Hash.hashed` in the source.

@docs Template, hashedCallOf, hashable
@docs push, worthPushing, promotedCallee
@docs Facts, noFacts, factsOf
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
of them given. `ctorBySpec` gives the shape of a constructor by its spec.
`Hash.hashed` of such a call can get a slot, but does not where the value has no
object of its own, as with a `Just` represented by its argument.
-}
isSlottableCtor : Kv Int Mono.CtorShape -> Mono.MonoExpr -> Bool
isSlottableCtor ctorBySpec leaf =
    case leaf of
        Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) args _ _ ->
            isCtorCall ctorBySpec specId (List.length args)

        _ ->
            False


{-| Returns whether a call of `specId` with `argCount` arguments is that of a constructor
that has fields, with all of them given.
-}
isCtorCall : Kv Int Mono.CtorShape -> Mono.SpecId -> Int -> Bool
isCtorCall ctorBySpec specId argCount =
    case Kv.get specId ctorBySpec of
        Just shape ->
            not (List.isEmpty shape.fieldTypes) && argCount == List.length shape.fieldTypes

        Nothing ->
            False


{-| Returns the spec that `leaf` calls, if it is a direct call with all the
arguments and the spec is a key of `promoted`, the specs with a `$hashed` worker.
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


{-| Returns whether there is a use in pushing `Hash.hashed` into `expr`: it is a
`let`, a destructuring, an `if` or a `case` of a hashable type, and at least one of
its leaves is a constructor call with fields or calls a promoted function.
-}
worthPushing : Kv Int Mono.CtorShape -> Kv Int a -> Mono.MonoExpr -> Bool
worthPushing ctorBySpec promoted expr =
    isSpineExpr expr
        && hashable (Mono.typeOf expr)
        && List.any (\leaf -> isSlottableCtor ctorBySpec leaf || promotedCallee promoted leaf /= Nothing) (spineLeaves expr [])



-- ====== PROMOTION ======


{-| Which specs get a `$hashed` worker.

`promoted` maps each of them to the template to push into its body. `demanded` is
the number of specs that were candidates, the promoted ones included.

`conflicts` counts the times a candidate was reached again with a template that
differed from the one it had, and how many of those differed in more than their
source regions. Both are 0 unless `hashedCensus` is on or `test.permutePicks` has
the bit of value 1 set.

-}
type alias Promotion =
    { promoted : Kv Int Template
    , demanded : Int
    , conflicts : ( Int, Int )
    }


{-| What a node adds to the decision which specs get a worker, from the node alone, so
that it can be kept from an earlier build.

`seeds` are the specs that a leaf of a hashable argument of a `Hash.hashed` call in the
node calls directly, each with the template of that call. `eligible` is `Nothing` unless
the node may get a worker itself.

-}
type alias Facts =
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


{-| The facts of a node that adds nothing.
-}
noFacts : Facts
noFacts =
    { seeds = [], eligible = Nothing }


{-| Returns the facts of a node. There are none while `hashIntrinsic` or `hashedSpine` is
off.
-}
factsOf : Config.EcoConfig -> Mono.MonoNode -> Facts
factsOf config node =
    if not (config.hashIntrinsic && config.hashedSpine) then
        noFacts

    else
        { seeds =
            List.concatMap
                (\( template, arg ) ->
                    if hashable (Mono.typeOf arg) then
                        List.filterMap (\leaf -> Maybe.map (\sid -> ( sid, template )) (directCallee leaf)) (spineLeaves arg [])

                    else
                        []
                )
                (hashedCallsOf node [])
        , eligible =
            eligibleBody node
                |> Maybe.map (\( body, resultType ) -> { resultType = resultType, leaves = List.filterMap leafCallOf (spineLeaves body []) })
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


{-| Decides which specs get a `$hashed` worker, from the facts of the nodes, by SpecId, in
two passes.

The first finds the candidates. A spec is one if it is called directly, with all
the arguments, by a leaf of a hashable argument of `Hash.hashed` or by a leaf of
another candidate's body. It must also be a closure or a `MonoTailFunc` with a
hashable result. Whether it has a `$sret` or `$psplit` worker too does not matter: each
worker is a function of its own, and whether the others exist depends on other callers.

The second keeps a candidate if a leaf of its body is a constructor call with
fields or calls a candidate that is kept, until no more are added. Two candidates
that only call each other are therefore not kept.

Nothing is promoted while `hashIntrinsic` or `hashedSpine` is off.

-}
promote : Config.EcoConfig -> Array (Maybe Facts) -> Kv Int Mono.CtorShape -> Promotion
promote config facts ctorBySpec =
    if not (config.hashIntrinsic && config.hashedSpine) then
        { promoted = Kv.empty, demanded = 0, conflicts = ( 0, 0 ) }

    else
        let
            seeds : List ( Mono.SpecId, Template )
            seeds =
                Array.foldl
                    (\maybeFacts acc ->
                        case maybeFacts of
                            Just f ->
                                f.seeds ++ acc

                            Nothing ->
                                acc
                    )
                    []
                    facts

            eligible : Mono.SpecId -> Maybe Eligible
            eligible specId =
                Array.get specId facts |> Maybe.andThen identity |> Maybe.andThen .eligible

            -- A spec keeps the first template that reaches it. The choice should not show in
            -- the output, since `retarget` gives either template the spec's own result type.
            -- This setting takes the last one instead, so that a test can compare the two.
            lastWins =
                Bitwise.and config.test.permutePicks 1 /= 0

            demand : List ( Mono.SpecId, Template ) -> ( Kv Int ( Template, List LeafCall ), ( Int, Int ) ) -> ( Kv Int ( Template, List LeafCall ), ( Int, Int ) )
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
                                    case eligible specId of
                                        Just { resultType } ->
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
                                case eligible specId of
                                    Just { resultType, leaves } ->
                                        let
                                            own =
                                                retarget resultType template

                                            next =
                                                List.filterMap
                                                    (\leaf ->
                                                        if leaf.direct then
                                                            Just ( leaf.callee, own )

                                                        else
                                                            Nothing
                                                    )
                                                    leaves
                                        in
                                        demand (next ++ rest) ( Kv.insert specId ( own, leaves ) acc, ( nAny, nBeyond ) )

                                    Nothing ->
                                        demand rest ( acc, ( nAny, nBeyond ) )

            ( demanded, conflicts ) =
                demand seeds ( Kv.empty, ( 0, 0 ) )

            useful : Kv Int () -> ( Template, List LeafCall ) -> Bool
            useful soFar ( _, leaves ) =
                List.any (\leaf -> isCtorCall ctorBySpec leaf.callee leaf.args || (leaf.direct && Kv.member leaf.callee soFar)) leaves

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


{-| Returns whether two templates are equal apart from their source regions.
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


{-| Renders a census of the program's `Hash.hashed` calls, for the `hashedCensus`
report. It has a line for each kind of argument that occurs, with the number of
calls:

  - `ctor`, a constructor call with fields.
  - `spine`, an expression that `worthPushing` accepts.
  - `worker`, a direct call of a promoted spec.
  - `call`, any other direct call that runs its callee's code.
  - `spine-unslotted`, any other `let`, destructuring, `if` or `case`.
  - `other`, anything else.

Three lines follow, with the counts of `promotion`: the candidates, the promoted
specs and the template conflicts.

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
            List.foldl (\call acc -> Dict.update (classify call) (\n -> Just (Maybe.withDefault 0 n + 1)) acc) Dict.empty (Array.foldl hashedCallsOfMaybe [] nodes)

        hashedCallsOfMaybe maybeNode acc =
            case maybeNode of
                Just node ->
                    hashedCallsOf node acc

                Nothing ->
                    acc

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
