module Compiler.MonoOpt.GlobalOptimize exposing (GlobalOptStats, globalOptimizeWithStats, Callee, calleeOf, calleeText)

{-| Code generation needs to know, at a call, how the function being called takes
its arguments. This module works out what the compiler can know of that for the
whole monomorphized program, and writes it into each call's `CallInfo`. Where it
cannot tell, the `CallInfo` says so.

A function value can take its arguments in groups, called _stages_; the list of
group sizes is its _segmentation_, so a closure taking two arguments and
returning a closure that takes one has segmentation `[2, 1]`. A call follows one
of two _call models_. `StageCurried` calls an Elm closure, applied stage by
stage. `FlattenedExternal` calls a kernel function, an extern, a manager leaf or a
constructor, which takes all its arguments at once. The _source arity_ of a
callee is the number of arguments it still takes in its current stage, read from
the code that produces it. It can differ from what the callee's type suggests.

`globalOptimizeWithStats` runs these steps in order:

1.  Every top-level define or port whose type is a function and whose
    expression is not already a closure is wrapped in one, with fresh
    anonymous lambda ids. A define whose expression computes its function
    (anything but a closure or a reference to a global or kernel) is first
    moved into a new define of its own, a CAF (a top-level value without
    parameters), so that it need not be computed at each call. References to the
    define in the program's code are made to the CAF.
2.  `Compiler.MonoOpt.Staging.regroup` makes the types of closures in defines
    and tail functions, except closures in capture lists, agree with their
    parameter counts.
3.  `Compiler.MonoOpt.LetGroup.orderGroupCaptures` puts the captures of
    mutually recursive `let` closures in the order code generation needs, and
    then `Compiler.MonoOpt.AbiCloning.abiCloningPass` stamps calls whose target
    it can prove. Its stamps record closure types and capture orders, so it
    comes after the two passes that change those.
4.  The first-stage arities of the lambda-set members are read
    (`Compiler.MonoOpt.MemberArity.memberArities`), then the lambda-set tables
    are emptied (`Mono.clearLssTables`), keeping `lssMemberOrigins` only when
    borrow inference is on.
5.  The calls get their `CallInfo`: call model, segmentation, source arity, the
    stages left after the first, and how the call is to be made. Where that is
    left to the runtime, the call can also get the arity its callee's lambda
    set agrees on (`setArity`), as a hint.
6.  Borrow inference runs, when it is enabled.

Most of the file is step 5. It prefers what the code shows to what a type says.
A source arity counts as known when it can be read from the code that produces the
callee, such as a closure's parameter list, and not when only the callee's own
type gives it. The later stages are read in fewer cases: from a closure, by the
type of its body, and from some globals, by the closures they return. Two kinds
of `StageCurried` call are marked `CallSegmentationUnknown`, unless they are
`CallGenericApply`: one whose source arity is not known, and one that passes more
arguments than a known source arity while the later stages are unknown.

@docs GlobalOptStats, globalOptimizeWithStats
@docs Callee, calleeOf, calleeText

-}

import Array
import Compiler.Config as Config
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Closure as Closure
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.MonoOpt.Borrow as Borrow
import Compiler.MonoOpt.GenCallCensus as GenCallCensus
import Compiler.MonoOpt.LetGroup as LetGroup
import Compiler.MonoOpt.MemberArity as MemberArity
import Compiler.MonoOpt.ReturnArity as MonoReturnArity
import Compiler.MonoOpt.Staging as Staging
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import Hash
import Set exposing (Set)



-- INTERNAL CONTEXT


{-| The state threaded through the wrapping step.

`registry` is the graph's registry as it was before the step, and gives each
node's global. `lambdaCounter` and `nextSpecId` are the next unused anonymous
lambda index and SpecId. `cafs` holds the expressions moved out so far, the most
recent first.

-}
type alias GlobalCtx =
    { registry : Mono.SpecializationRegistry
    , lambdaCounter : Int
    , nextSpecId : Int
    , cafs : List MovedCaf
    }


{-| An expression moved out of a define into a new define of its own.

`specId` is the define it came from. The other fields describe the new define.

-}
type alias MovedCaf =
    { specId : Int
    , cafId : Int
    , global : Mono.Global
    , expr : Mono.MonoExpr
    , tipe : Mono.MonoType
    }


{-| Returns the wrapping state for a graph, starting the lambda counter at the
graph's `nextLambdaIndex` and new SpecIds at its registry's `nextId`.
-}
initGlobalCtx : Mono.MonoGraph -> GlobalCtx
initGlobalCtx (Mono.MonoGraph record) =
    { registry = record.registry
    , lambdaCounter = record.nextLambdaIndex
    , nextSpecId = record.registry.nextId
    , cafs = []
    }


{-| Returns a new anonymous lambda id in `home` and the state with the counter
advanced.
-}
freshLambdaId : ModuleName.Canonical -> GlobalCtx -> ( Mono.LambdaId, GlobalCtx )
freshLambdaId home ctx =
    ( Mono.AnonymousLambda home ctx.lambdaCounter
    , { ctx | lambdaCounter = ctx.lambdaCounter + 1 }
    )



-- CALL STAGING ENVIRONMENT


{-| What the call annotation knows about the local names in scope where it
stands.

`varCallModel`, `varSourceArity` and `varBodyStageArities` hold a name's call
model, source arity and stages after the first, for `let`-bound names whose
bound expression shows them. `varSourceArity` also has local tail functions, and
closure captures whose arity is known. No entry is added for a function
parameter.

`dynamicParams` holds the function-typed parameters of the enclosing
`MonoTailFunc`. A call through one is `CallGenericApply`.

`varPolymorphicReturn` holds the names bound to a call whose callee's final
return type is a `CEcoValue` type variable, or to another such name.

`memberArities` is what `MemberArity.memberArities` found for the whole graph. It
does not depend on the place in the code.

-}
type alias CallEnv =
    { varCallModel : Dict Name Mono.CallModel
    , varSourceArity : Dict Name Int
    , varBodyStageArities : Dict Name (List Int)
    , dynamicParams : Set Name
    , varPolymorphicReturn : Set Name
    , memberArities : Dict Int MemberArity.MemberArity
    }


{-| The call environment with nothing in scope.
-}
emptyCallEnv : CallEnv
emptyCallEnv =
    { varCallModel = Dict.empty
    , varSourceArity = Dict.empty
    , varBodyStageArities = Dict.empty
    , dynamicParams = Set.empty
    , varPolymorphicReturn = Set.empty
    , memberArities = Dict.empty
    }



-- MAIN ENTRY POINT


{-| The counters collected by `globalOptimizeWithStats`.

`genCalls` is empty unless the generic-call census was asked for. `borrow` is
`Borrow.emptyStats` when borrow inference is off.

-}
type alias GlobalOptStats =
    { genCalls : Dict String Int
    , abiCloning : AbiCloning.AbiCloningStats
    , borrow : Borrow.BorrowStats
    }


{-| Returns the graph after the six steps the module docstring lists, with the
counters they collected.

The first three arguments, `reverseWalk`, `census` and `report`, are those of
`AbiCloning.abiCloningPass`: a probe for dependence on the order of the nodes,
and two switches for its tallies. The fourth, `stagingCensus`, fills in `genCalls`
with `Compiler.MonoOpt.GenCallCensus.census` of the annotated graph. With
`borrowCfg.enabled` on, borrow inference runs, and `lssMemberOrigins` is kept
through step 4.

-}
globalOptimizeWithStats : Bool -> Bool -> Bool -> Bool -> Config.BorrowConfig -> Mono.MonoGraph -> ( Mono.MonoGraph, GlobalOptStats )
globalOptimizeWithStats reverseWalk census report stagingCensus borrowCfg graph0a =
    let
        graph1 =
            wrapTopLevelCallables graph0a

        graph2 =
            Staging.regroup graph1

        graph3 =
            LetGroup.orderGroupCaptures graph2

        ( graph4Full, abiStats ) =
            AbiCloning.abiCloningPass reverseWalk census report graph3

        -- Read before `clearLssTables` empties `lssMemberOrigins`.
        arities =
            MemberArity.memberArities graph4Full

        graph4 =
            Mono.clearLssTables
                { keepOrigins = borrowCfg.enabled }
                graph4Full

        graph5 =
            annotateCallStaging arities graph4

        ( graph6, borrowStats ) =
            if borrowCfg.enabled then
                Borrow.run borrowCfg graph5

            else
                ( graph5, Borrow.emptyStats )
    in
    ( graph6
    , { genCalls =
            if stagingCensus then
                GenCallCensus.census arities graph5

            else
                Dict.empty
      , abiCloning = abiStats
      , borrow = borrowStats
      }
    )



-- WRAP TOP-LEVEL CALLABLES


{-| Returns the module a specialization belongs to, used as the home of the
lambda ids minted for it: the global's module, a fixed `eco` accessor module
for an accessor, and a fixed `eco` module when the registry has no entry.
-}
specHome : Mono.SpecializationRegistry -> Int -> ModuleName.Canonical
specHome registry specId =
    case Array.get specId registry.reverseMapping |> Maybe.andThen identity of
        Just ( global, _ ) ->
            case global of
                Mono.Global home _ ->
                    home

                Mono.Accessor _ ->
                    ModuleName.Canonical ( "eco", "accessor" ) "Accessor"

        Nothing ->
            ModuleName.Canonical ( "eco", "global-optimize" ) "GlobalOptimize"


{-| Returns a closure of type `funcType` that takes parameters of `argTypes` and
calls `calleeExpr` with them, with a new lambda id in `home`. The call's result
has type `retType`.

The closure records no source lambda and no lambda-set member of its own.

-}
makeAliasClosureGO :
    ModuleName.Canonical
    -> Mono.MonoExpr
    -> List Mono.MonoType
    -> Mono.MonoType
    -> Mono.MonoType
    -> GlobalCtx
    -> ( Mono.MonoExpr, GlobalCtx )
makeAliasClosureGO home calleeExpr argTypes retType funcType ctx =
    let
        params =
            Closure.freshParams argTypes

        paramExprs =
            List.map (\( name, ty ) -> Mono.MonoVarLocal name ty) params

        ( lambdaId, ctx1 ) =
            freshLambdaId home ctx

        region =
            Closure.extractRegion calleeExpr

        callExpr =
            Mono.MonoCall region calleeExpr paramExprs retType Mono.defaultCallInfo

        captures =
            Closure.computeClosureCaptures params callExpr

        closureInfo =
            { lambdaId = lambdaId
            , srcLambda = Nothing
            , lssMember = Nothing
            , captures = captures
            , params = params
            , closureKind = Nothing
            , captureAbi = Nothing
            }
    in
    ( Mono.MonoClosure closureInfo callExpr funcType, ctx1 )


{-| Returns a closure of type `funcType` that takes parameters of `argTypes` and
calls `expr` with them, with a new lambda id in `home`. It builds the same closure
as `makeAliasClosureGO`.
-}
makeGeneralClosureGO :
    ModuleName.Canonical
    -> Mono.MonoExpr
    -> List Mono.MonoType
    -> Mono.MonoType
    -> Mono.MonoType
    -> GlobalCtx
    -> ( Mono.MonoExpr, GlobalCtx )
makeGeneralClosureGO home expr argTypes retType funcType ctx =
    let
        params =
            Closure.freshParams argTypes

        paramExprs =
            List.map (\( name, ty ) -> Mono.MonoVarLocal name ty) params

        ( lambdaId, ctx1 ) =
            freshLambdaId home ctx

        region =
            Closure.extractRegion expr

        callExpr =
            Mono.MonoCall region expr paramExprs retType Mono.defaultCallInfo

        captures =
            Closure.computeClosureCaptures params callExpr

        closureInfo =
            { lambdaId = lambdaId
            , srcLambda = Nothing
            , lssMember = Nothing
            , captures = captures
            , params = params
            , closureKind = Nothing
            , captureAbi = Nothing
            }
    in
    ( Mono.MonoClosure closureInfo callExpr funcType, ctx1 )


{-| Returns `expr` as a closure when `monoType` is a function type, and
unchanged otherwise or when it already is a closure.

A global becomes a closure over the first stage of `monoType` that calls it. A
kernel becomes a closure taking all of the kernel's arguments at once, with the
kernel's own flattened type and a ⊤ lambda-set annotation on its arrow. Any
other expression becomes a closure over the first stage of `monoType` that
calls the expression.

-}
ensureCallableForNode :
    ModuleName.Canonical
    -> Mono.MonoExpr
    -> Mono.MonoType
    -> GlobalCtx
    -> ( Mono.MonoExpr, GlobalCtx )
ensureCallableForNode home expr monoType ctx =
    case monoType of
        Mono.MFunction _ _ _ ->
            let
                stageArgTypes =
                    Mono.stageParamTypes monoType

                stageRetType =
                    Mono.stageReturnType monoType
            in
            case expr of
                Mono.MonoClosure _ _ _ ->
                    ( expr, ctx )

                Mono.MonoVarGlobal region specId _ ->
                    makeAliasClosureGO home
                        (Mono.MonoVarGlobal region specId monoType)
                        stageArgTypes
                        stageRetType
                        monoType
                        ctx

                Mono.MonoVarKernel region kernelPrefix kernelHome name kernelAbiType ->
                    let
                        ( kernelFlatArgTypes, kernelFlatRetType ) =
                            Closure.flattenFunctionType kernelAbiType

                        flattenedFuncType =
                            Mono.mFunction Mono.topSynth kernelFlatArgTypes kernelFlatRetType
                    in
                    makeAliasClosureGO home
                        (Mono.MonoVarKernel region kernelPrefix kernelHome name kernelAbiType)
                        kernelFlatArgTypes
                        kernelFlatRetType
                        flattenedFuncType
                        ctx

                _ ->
                    makeGeneralClosureGO home expr stageArgTypes stageRetType monoType ctx

        _ ->
            ( expr, ctx )


{-| Returns the graph with every define and port whose type is a function
wrapped in a closure, as `ensureCallableForNode` describes, and the graph's
`nextLambdaIndex` advanced past the lambda ids the wrappers took.

A define whose expression computes its function value, such as
`parser = term |> andThen f` once `Parser` is erased, would be computed again
at every call of the closure. Its expression is moved into a new define, a CAF,
and the closure calls that (`callableDefine`). The references to the define in
the expressions of defines, tail functions and ports are made to the CAF instead,
so that a value such as `term` passed to `andThen` is the CAF's function itself
rather than a closure that calls it.

The new defines are appended to `nodes` and the registry's `reverseMapping`,
numbered from its `nextId`. The forward `mapping`, `countByGlobal` and `callEdges`
are not extended. A new define's stable symbol is made from the original's
(`StableNames.cafSymbols`), and it has none when the original has none. Its code
belongs to the same module as the original's (`registry.unitModules`).

-}
wrapTopLevelCallables : Mono.MonoGraph -> Mono.MonoGraph
wrapTopLevelCallables (Mono.MonoGraph record0) =
    let
        ctx0 =
            initGlobalCtx (Mono.MonoGraph record0)

        ( newNodes, finalCtx ) =
            Array.foldl
                (\maybeNode ( accNodes, specId, accCtx ) ->
                    case maybeNode of
                        Just node ->
                            let
                                home =
                                    specHome accCtx.registry specId

                                ( newNode, accCtx1 ) =
                                    wrapNodeCallables home specId node accCtx
                            in
                            ( Array.push (Just newNode) accNodes, specId + 1, accCtx1 )

                        Nothing ->
                            ( Array.push Nothing accNodes, specId + 1, accCtx )
                )
                ( Array.empty, 0, ctx0 )
                record0.nodes
                |> (\( n, _, c ) -> ( n, c ))

        cafsInOrder =
            List.reverse finalCtx.cafs

        cafOf : Dict Int Int
        cafOf =
            List.foldl (\c acc -> Dict.insert c.specId c.cafId acc) Dict.empty cafsInOrder

        toCaf : Mono.MonoExpr -> Maybe Mono.MonoExpr
        toCaf expr =
            case expr of
                Mono.MonoVarGlobal region specId tipe ->
                    Dict.get specId cafOf
                        |> Maybe.map (\cafId -> Mono.MonoVarGlobal region cafId tipe)

                _ ->
                    Nothing

        redirect : Mono.MonoNode -> Mono.MonoNode
        redirect node =
            case node of
                Mono.MonoDefine expr tipe ->
                    Mono.MonoDefine (Traverse.mapExpr toCaf expr) tipe

                Mono.MonoTailFunc params body tipe ->
                    Mono.MonoTailFunc params (Traverse.mapExpr toCaf body) tipe

                Mono.MonoPortIncoming expr tipe ->
                    Mono.MonoPortIncoming (Traverse.mapExpr toCaf expr) tipe

                Mono.MonoPortOutgoing expr tipe ->
                    Mono.MonoPortOutgoing (Traverse.mapExpr toCaf expr) tipe

                _ ->
                    node

        registry0 =
            record0.registry
    in
    Mono.MonoGraph
        { record0
            | nodes =
                List.foldl (\c acc -> Array.push (Just (Mono.MonoDefine c.expr c.tipe)) acc)
                    newNodes
                    cafsInOrder
                    |> (if Dict.isEmpty cafOf then
                            identity

                        else
                            Array.map (Maybe.map redirect)
                       )
            , registry =
                { registry0
                    | nextId = finalCtx.nextSpecId
                    , reverseMapping =
                        List.foldl (\c acc -> Array.push (Just ( c.global, c.tipe )) acc)
                            registry0.reverseMapping
                            cafsInOrder
                    , symbols =
                        StableNames.cafSymbols registry0
                            (List.map (\c -> ( c.specId, c.cafId )) cafsInOrder)
                            registry0.symbols
                    , unitModules =
                        List.foldl
                            (\c acc ->
                                case Dict.get c.specId registry0.unitModules of
                                    Just unitHome ->
                                        Dict.insert c.cafId unitHome acc

                                    Nothing ->
                                        acc
                            )
                            registry0.unitModules
                            cafsInOrder
                }
            , nextLambdaIndex = finalCtx.lambdaCounter
        }


{-| Returns a define or port node with its expression made a closure, a
define's as `callableDefine` describes and a port's as `ensureCallableForNode`
does, and any other node unchanged. `specId` is the node's.
-}
wrapNodeCallables :
    ModuleName.Canonical
    -> Int
    -> Mono.MonoNode
    -> GlobalCtx
    -> ( Mono.MonoNode, GlobalCtx )
wrapNodeCallables home specId node ctx =
    case node of
        Mono.MonoDefine expr tipe ->
            let
                ( callableExpr, ctx1 ) =
                    callableDefine home specId expr tipe ctx
            in
            ( Mono.MonoDefine callableExpr tipe, ctx1 )

        Mono.MonoPortIncoming expr tipe ->
            let
                ( callableExpr, ctx1 ) =
                    ensureCallableForNode home expr tipe ctx
            in
            ( Mono.MonoPortIncoming callableExpr tipe, ctx1 )

        Mono.MonoPortOutgoing expr tipe ->
            let
                ( callableExpr, ctx1 ) =
                    ensureCallableForNode home expr tipe ctx
            in
            ( Mono.MonoPortOutgoing callableExpr tipe, ctx1 )

        Mono.MonoTailFunc params body tipe ->
            ( Mono.MonoTailFunc params body tipe, ctx )

        Mono.MonoCtor ctorHome shape tipe ->
            ( Mono.MonoCtor ctorHome shape tipe, ctx )

        Mono.MonoEnum ctorHome name tag tipe ->
            ( Mono.MonoEnum ctorHome name tag tipe, ctx )

        Mono.MonoExtern tipe ->
            ( Mono.MonoExtern tipe, ctx )

        Mono.MonoManagerLeaf leafHome tipe ->
            ( Mono.MonoManagerLeaf leafHome tipe, ctx )



{-| Returns the expression of define `specId` made a closure, as
`ensureCallableForNode` does, except when its type is a function and the
expression computes it, that is, is not a closure or a reference to a global or
kernel. That expression is recorded in `cafs` as a new define, numbered
`nextSpecId`, and the result is the closure `ensureCallableForNode` makes for a
reference to it. The new define's name is that of `specId`'s global with `_caf`
added, or `caf_<specId>` in `home` when the registry has no named global for it.
-}
callableDefine :
    ModuleName.Canonical
    -> Int
    -> Mono.MonoExpr
    -> Mono.MonoType
    -> GlobalCtx
    -> ( Mono.MonoExpr, GlobalCtx )
callableDefine home specId expr monoType ctx =
    let
        computes =
            case expr of
                Mono.MonoClosure _ _ _ ->
                    False

                Mono.MonoVarGlobal _ _ _ ->
                    False

                Mono.MonoVarKernel _ _ _ _ _ ->
                    False

                _ ->
                    True
    in
    if Mono.isFunctionType monoType && computes then
        let
            cafId =
                ctx.nextSpecId

            cafGlobal =
                case Array.get specId ctx.registry.reverseMapping |> Maybe.andThen identity of
                    Just ( Mono.Global globalHome name, _ ) ->
                        Mono.Global globalHome (name ++ "_caf")

                    _ ->
                        Mono.Global home ("caf_" ++ String.fromInt specId)
        in
        ensureCallableForNode home
            (Mono.MonoVarGlobal (Closure.extractRegion expr) cafId monoType)
            monoType
            { ctx
                | nextSpecId = cafId + 1
                , cafs = { specId = specId, cafId = cafId, global = cafGlobal, expr = expr, tipe = monoType } :: ctx.cafs
            }

    else
        ensureCallableForNode home expr monoType ctx



-- CALL STAGING ANNOTATION


{-| Returns the graph with a new `CallInfo` on each `MonoCall` in its defines,
tail functions and ports. `arities` holds the arities of the graph's lambda-set
members.

The new `CallInfo` is the one `computeCallInfo` derives, except for the fields
that derivation knows nothing of, which are copied from the call's existing
`CallInfo`. Those are the stamps of AbiCloning (`closureKind`, `captureAbi`,
`fastEvaluator`, `fastEvaluatorSpec`, `fastPapPrefix` and `callbackStamp`) and
`printType`.

-}
annotateCallStaging : Dict Int MemberArity.MemberArity -> Mono.MonoGraph -> Mono.MonoGraph
annotateCallStaging arities graph =
    let
        (Mono.MonoGraph record) =
            graph

        env =
            { emptyCallEnv | memberArities = arities }

        callees : Callees
        callees =
            Array.map (Maybe.map calleeOf) record.nodes

        newNodes =
            Array.map (Maybe.map (annotateNodeCalls callees env)) record.nodes
    in
    Mono.MonoGraph { record | nodes = newNodes }


{-| Returns a node with its calls annotated. A tail function's function-typed
parameters are dynamic callees in its body.
-}
annotateNodeCalls : Callees -> CallEnv -> Mono.MonoNode -> Mono.MonoNode
annotateNodeCalls callees env node =
    case node of
        Mono.MonoDefine expr tipe ->
            Mono.MonoDefine (annotateExprCalls callees env expr) tipe

        Mono.MonoTailFunc params body tipe ->
            let
                dynamicParams =
                    params
                        |> List.filterMap
                            (\( name, ty ) ->
                                if Mono.isFunctionType ty then
                                    Just name

                                else
                                    Nothing
                            )
                        |> Set.fromList

                envWithParams =
                    { env | dynamicParams = dynamicParams }
            in
            Mono.MonoTailFunc params (annotateExprCalls callees envWithParams body) tipe

        Mono.MonoPortIncoming expr tipe ->
            Mono.MonoPortIncoming (annotateExprCalls callees env expr) tipe

        Mono.MonoPortOutgoing expr tipe ->
            Mono.MonoPortOutgoing (annotateExprCalls callees env expr) tipe

        _ ->
            node


{-| Returns whether code generation emits this call as a plain direct call and does not
read its fast-dispatch stamp (`Compiler.GenerateMlir.Expr.generateCallByKind`): a
`CallDirectFlat`, or a global or kernel given exactly the arguments of its one stage.

Whether AbiCloning can stamp such a call depends on the callers of the callee, so
the stamp must not stay in the `CallInfo`, which is part of the unit's key.

-}
isPlainDirectCall : Mono.MonoExpr -> Mono.CallInfo -> Bool
isPlainDirectCall func info =
    case info.callKind of
        Mono.CallDirectFlat ->
            True

        Mono.CallDirectKnownSegmentation ->
            info.isSingleStageSaturated
                && (case func of
                        Mono.MonoVarGlobal _ _ _ ->
                            True

                        Mono.MonoVarKernel _ _ _ _ _ ->
                            True

                        _ ->
                            False
                   )

        _ ->
            False


{-| Returns `expr` with each `MonoCall` in it annotated, as `annotateCallStaging`
describes, given what `env` knows of the names in scope. A `let` definition
extends the environment for its body, and a closure's captures with a known
source arity extend it for the closure body.
-}
annotateExprCalls : Callees -> CallEnv -> Mono.MonoExpr -> Mono.MonoExpr
annotateExprCalls callees env expr =
    let
        recurse =
            annotateExprCalls callees env
    in
    case expr of
        Mono.MonoLet def body tipe ->
            let
                ( def1, env1 ) =
                    annotateDefCalls callees env def

                body1 =
                    annotateExprCalls callees env1 body
            in
            Mono.MonoLet def1 body1 tipe

        Mono.MonoCall region func args resultType existingCallInfo ->
            let
                newFunc =
                    recurse func

                newArgs =
                    List.map recurse args

                derived =
                    computeCallInfo callees env newFunc newArgs resultType

                callInfo =
                    if isPlainDirectCall newFunc derived then
                        { derived
                            | printType = existingCallInfo.printType
                            , callbackStamp = existingCallInfo.callbackStamp
                        }

                    else
                        { derived
                            | closureKind = existingCallInfo.closureKind
                            , captureAbi = existingCallInfo.captureAbi
                            , fastEvaluator = existingCallInfo.fastEvaluator
                            , fastEvaluatorSpec = existingCallInfo.fastEvaluatorSpec
                            , fastPapPrefix = existingCallInfo.fastPapPrefix
                            , printType = existingCallInfo.printType
                            , callbackStamp = existingCallInfo.callbackStamp
                        }
            in
            Mono.MonoCall region newFunc newArgs resultType callInfo

        Mono.MonoCase label scrutinee decider jumps resultType ->
            let
                newDecider =
                    annotateDeciderCalls callees env decider

                newJumps =
                    List.map (\( i, e ) -> ( i, recurse e )) jumps
            in
            Mono.MonoCase label scrutinee newDecider newJumps resultType

        Mono.MonoIf branches final resultType ->
            let
                newBranches =
                    List.map (\( c, t ) -> ( recurse c, recurse t )) branches

                newFinal =
                    recurse final
            in
            Mono.MonoIf newBranches newFinal resultType

        Mono.MonoClosure info body closureType ->
            let
                newCaptures =
                    List.map (\( n, e, t ) -> ( n, annotateExprCalls callees env e, t )) info.captures

                envWithCaptures =
                    List.foldl
                        (\( name, captureExpr, _ ) envAcc ->
                            case sourceArityForExpr callees envAcc captureExpr of
                                Just arity ->
                                    { envAcc
                                        | varSourceArity =
                                            Dict.insert name arity envAcc.varSourceArity
                                    }

                                Nothing ->
                                    envAcc
                        )
                        env
                        newCaptures

                newBody =
                    annotateExprCalls callees envWithCaptures body
            in
            Mono.MonoClosure { info | captures = newCaptures } newBody closureType

        Mono.MonoTailCall name args resultType ->
            let
                newArgs =
                    List.map (\( n, e ) -> ( n, recurse e )) args
            in
            Mono.MonoTailCall name newArgs resultType

        Mono.MonoDestruct path inner resultType ->
            Mono.MonoDestruct path (recurse inner) resultType

        Mono.MonoList region items resultType ->
            Mono.MonoList region (List.map recurse items) resultType

        Mono.MonoRecordCreate fields resultType ->
            let
                newFields =
                    List.map (\( n, e ) -> ( n, recurse e )) fields
            in
            Mono.MonoRecordCreate newFields resultType

        Mono.MonoRecordAccess inner field resultType ->
            Mono.MonoRecordAccess (recurse inner) field resultType

        Mono.MonoRecordUpdate record updates resultType ->
            let
                newRecord =
                    recurse record

                newUpdates =
                    List.map (\( n, e ) -> ( n, recurse e )) updates
            in
            Mono.MonoRecordUpdate newRecord newUpdates resultType

        Mono.MonoTupleCreate region elements resultType ->
            Mono.MonoTupleCreate region (Mono.tupleMap recurse elements) resultType

        Mono.MonoLiteral _ _ ->
            expr

        Mono.MonoVarLocal _ _ ->
            expr

        Mono.MonoVarGlobal _ _ _ ->
            expr

        Mono.MonoVarKernel _ _ _ _ _ ->
            expr

        Mono.MonoUnit ->
            expr

        Mono.MonoAccessorValue _ _ _ ->
            expr


{-| Returns a `let` definition with its calls annotated, and the environment
for the `let` body.

A plain definition is annotated in `env`, then its name is recorded with
whatever its annotated bound expression shows: call model, source arity,
stages after the first, and polymorphic return. A tail definition's name is
recorded with its parameter count as source arity, and its body is annotated
with that entry in scope.

-}
annotateDefCalls :
    Callees
    -> CallEnv
    -> Mono.MonoDef
    -> ( Mono.MonoDef, CallEnv )
annotateDefCalls callees env def =
    case def of
        Mono.MonoDef name bound ->
            let
                bound1 =
                    annotateExprCalls callees env bound

                maybeModel =
                    callModelForExpr callees env bound1

                maybeSourceArity =
                    sourceArityForExpr callees env bound1

                env1 =
                    case maybeModel of
                        Just model ->
                            { env
                                | varCallModel =
                                    Dict.insert name model env.varCallModel
                            }

                        Nothing ->
                            env

                env2 =
                    case maybeSourceArity of
                        Just arity ->
                            { env1
                                | varSourceArity =
                                    Dict.insert name arity env1.varSourceArity
                            }

                        Nothing ->
                            env1

                maybeBodyStageArities =
                    closureBodyStageArities callees bound1

                env3 =
                    case maybeBodyStageArities of
                        Just arities ->
                            { env2
                                | varBodyStageArities =
                                    Dict.insert name arities env2.varBodyStageArities
                            }

                        Nothing ->
                            env2

                env4 =
                    if exprHasPolymorphicReturn env3 bound1 then
                        { env3
                            | varPolymorphicReturn =
                                Set.insert name env3.varPolymorphicReturn
                        }

                    else
                        env3
            in
            ( Mono.MonoDef name bound1, env4 )

        Mono.MonoTailDef name params bound ->
            let
                tailArity =
                    List.length params

                env1 =
                    { env
                        | varSourceArity =
                            Dict.insert name tailArity env.varSourceArity
                    }
            in
            ( Mono.MonoTailDef name params (annotateExprCalls callees env1 bound), env1 )


{-| Returns a decision tree with the calls in its inline leaves annotated.
-}
annotateDeciderCalls : Callees -> CallEnv -> Mono.Decider Mono.MonoChoice -> Mono.Decider Mono.MonoChoice
annotateDeciderCalls callees env decider =
    case decider of
        Mono.Leaf choice ->
            Mono.Leaf (annotateChoiceCalls callees env choice)

        Mono.Chain edges success failure ->
            Mono.Chain edges
                (annotateDeciderCalls callees env success)
                (annotateDeciderCalls callees env failure)

        Mono.FanOut path edges fallback ->
            Mono.FanOut path
                (NE.map (\( test, d ) -> ( test, annotateDeciderCalls callees env d )) edges)
                (annotateDeciderCalls callees env fallback)


{-| Returns a decision-tree leaf with its calls annotated, if it holds an
expression rather than a jump.
-}
annotateChoiceCalls : Callees -> CallEnv -> Mono.MonoChoice -> Mono.MonoChoice
annotateChoiceCalls callees env choice =
    case choice of
        Mono.Inline expr ->
            Mono.Inline (annotateExprCalls callees env expr)

        Mono.Jump i ->
            Mono.Jump i


{-| Returns the call model of a callee when it can be read from the
expression: `FlattenedExternal` for a kernel, or for a global whose node is an
extern, manager leaf, constructor or enum; `StageCurried` for a closure or any
other global; the recorded model for a local; `Nothing` otherwise.
-}
callModelForExpr : Callees -> CallEnv -> Mono.MonoExpr -> Maybe Mono.CallModel
callModelForExpr callees env expr =
    case expr of
        Mono.MonoVarGlobal _ specId _ ->
            case Array.get specId callees of
                Just (Just callee) ->
                    Just callee.model

                _ ->
                    Just Mono.StageCurried

        Mono.MonoVarKernel _ _ _ _ _ ->
            Just Mono.FlattenedExternal

        Mono.MonoVarLocal name _ ->
            Dict.get name env.varCallModel

        Mono.MonoClosure _ _ _ ->
            Just Mono.StageCurried

        _ ->
            Nothing


{-| Returns the call model of a callee, `StageCurried` when
`callModelForExpr` cannot tell.
-}
callModelForCallee : Callees -> CallEnv -> Mono.MonoExpr -> Mono.CallModel
callModelForCallee callees env funcExpr =
    case callModelForExpr callees env funcExpr of
        Just model ->
            model

        Nothing ->
            Mono.StageCurried


{-| Returns the parameter count of `expr`, the whole expression of a define or
port node, when it is a closure, and `Nothing` otherwise. After
`wrapTopLevelCallables` the function-typed defines without a closure are the
CAFs it made.
-}
nodeRootArity : Mono.MonoExpr -> Maybe Int
nodeRootArity expr =
    case expr of
        Mono.MonoClosure closureInfo _ _ ->
            Just (List.length closureInfo.params)

        _ ->
            Nothing


{-| Returns the source arity of a function value when the expression shows
it, or `Nothing`.

For a global it comes from the node: a define's or port's closure parameter
count (see `nodeRootArity`), a tail function's parameter count, all the
arguments of an extern or manager leaf, a constructor's field count, and 0 for
an enum. For a kernel it is the number of all its arguments, for a closure its
parameter count, and for a local its recorded entry.

For a call it is the arity left over: the callee's source arity minus the
arguments, while that is positive. A call that uses up the first stage takes
its answer from the callee's later stages as `closureBodyStageArities` reads
them, with any excess arguments consumed stage by stage, and gives `Nothing`
when those stages are unknown, rather than a guess from the type. A `let`
gives its body's source arity.

-}
sourceArityForExpr : Callees -> CallEnv -> Mono.MonoExpr -> Maybe Int
sourceArityForExpr callees env expr =
    case expr of
        Mono.MonoVarGlobal _ specId _ ->
            Array.get specId callees
                |> Maybe.andThen identity
                |> Maybe.andThen .rootArity

        Mono.MonoVarKernel _ _ _ _ kernelType ->
            Just (List.length (Tuple.first (Mono.decomposeFunctionType kernelType)))

        Mono.MonoVarLocal name _ ->
            Dict.get name env.varSourceArity

        Mono.MonoClosure closureInfo _ _ ->
            Just (List.length closureInfo.params)

        Mono.MonoCall _ func args _ _ ->
            case sourceArityForExpr callees env func of
                Just sourceArity ->
                    let
                        argCount =
                            List.length args

                        resultArity =
                            sourceArity - argCount
                    in
                    if resultArity > 0 then
                        Just resultArity

                    else
                        let
                            excessArgs =
                                argCount - sourceArity

                            consumeFromStages excess stages =
                                case stages of
                                    [] ->
                                        Nothing

                                    stage :: rest ->
                                        if excess >= stage then
                                            consumeFromStages (excess - stage) rest

                                        else
                                            Just (stage - excess)
                        in
                        case closureBodyStageArities callees func of
                            Just stages ->
                                consumeFromStages excessArgs stages

                            Nothing ->
                                Nothing

                Nothing ->
                    Nothing

        Mono.MonoLet def body _ ->
            sourceArityForExpr callees (extendSourceArityEnv callees env def) body

        _ ->
            Nothing


{-| Returns `env` with the source arity of a `let` definition recorded, as
`annotateDefCalls` records it, without annotating the definition.

`sourceArityForExpr` reads only `varSourceArity`, so this is all it needs.
Calling `annotateDefCalls` instead would annotate the bound expression again
each time, which is exponential in the depth of `let`s nested in bound
position.

-}
extendSourceArityEnv : Callees -> CallEnv -> Mono.MonoDef -> CallEnv
extendSourceArityEnv callees env def =
    case def of
        Mono.MonoDef name bound ->
            case sourceArityForExpr callees env bound of
                Just arity ->
                    { env | varSourceArity = Dict.insert name arity env.varSourceArity }

                Nothing ->
                    env

        Mono.MonoTailDef name params _ ->
            { env | varSourceArity = Dict.insert name (List.length params) env.varSourceArity }


{-| Where a callee's source arity came from.

`FromProducer` is an arity read from the code that produces the value.
`FromType` is the first stage of the callee's type, used when no producer is
known, as for a function parameter. A `StageCurried` call whose callee's arity is
`FromType` gets an `initialRemaining` of 0 and is not
`CallDirectKnownSegmentation`.

-}
type SourceArity
    = FromProducer Int
    | FromType Int


{-| Returns the source arity of a callee, falling back to the first stage of
its type when `sourceArityForExpr` cannot tell.
-}
sourceArityForCallee : Callees -> CallEnv -> Mono.MonoExpr -> SourceArity
sourceArityForCallee callees env funcExpr =
    case sourceArityForExpr callees env funcExpr of
        Just arity ->
            FromProducer arity

        Nothing ->
            FromType (firstStageArityFromType (Mono.typeOf funcExpr))


{-| Returns the number of arguments in the first stage of a function type, so
2 for `MFunction [a, b] (MFunction [c] d)`, and 0 for a type that is not a
function.
-}
firstStageArityFromType : Mono.MonoType -> Int
firstStageArityFromType monoType =
    case monoType of
        Mono.MFunction _ argTypes _ ->
            List.length argTypes

        _ ->
            0


{-| Returns the segmentation of what a callee returns once its first stage is
applied, read from the code that produces it, or `Nothing` when that code does
not show it.

For a closure it is the stages of its body's type. For a global it depends on
the node: a tail function's body is the value it returns, so it answers when
that body is a closure (its parameter count followed by the stages of its
body's type) or a `case` or `if` whose branches agree, as below; a define or
port whose expression is a closure looks at the closure's body, and answers
only when that body is a `case` or `if` whose branches agree. A define or port
whose expression is itself a `case` or `if` is read the same way, but the answer
is then the whole segmentation of its value, first stage included. Anything else
gives `Nothing`. In particular a tail function whose body is a `case` or `if`
with a tail call or a variable as a branch gives `Nothing`, whatever its type
says.

The branches of a `case` or `if`, `case` jumps and inline leaves alike, agree
when each is a closure and all of them have the same segmentation (the closure's
parameter count followed by the stages of its body's type). `Staging.regroup`
retypes each closure separately, so branches can disagree. For `expr` that is
itself a closure, branches in its body are not compared.

-}
closureBodyStageArities : Callees -> Mono.MonoExpr -> Maybe (List Int)
closureBodyStageArities callees expr =
    case expr of
        Mono.MonoVarGlobal _ specId _ ->
            Array.get specId callees
                |> Maybe.andThen identity
                |> Maybe.andThen .bodyArities

        Mono.MonoClosure _ body _ ->
            Just (MonoReturnArity.collectStageArities (Mono.typeOf body))

        _ ->
            Nothing


{-| What the annotation of a call reads of the specialization it calls, by SpecId.
-}
type alias Callees =
    Array.Array (Maybe Callee)


{-| What a node shows its callers: its call model, its source arity, and the stages
that follow the first in what it returns, as far as each is known. It is a
function of the node alone.
-}
type alias Callee =
    { model : Mono.CallModel
    , rootArity : Maybe Int
    , bodyArities : Maybe (List Int)
    }


{-| Writes what a node shows its callers, each value as another text.
-}
calleeText : Callee -> String
calleeText callee =
    String.join " "
        [ case callee.model of
            Mono.FlattenedExternal ->
                "external"

            Mono.StageCurried ->
                "staged"
        , Maybe.withDefault "-" (Maybe.map String.fromInt callee.rootArity)
        , Maybe.withDefault "-" (Maybe.map (\ns -> "[" ++ String.join "," (List.map String.fromInt ns) ++ "]") callee.bodyArities)
        ]


{-| Returns what a node shows its callers.
-}
calleeOf : Mono.MonoNode -> Callee
calleeOf node =
    { model =
        case node of
            Mono.MonoExtern _ ->
                Mono.FlattenedExternal

            Mono.MonoManagerLeaf _ _ ->
                Mono.FlattenedExternal

            Mono.MonoCtor _ _ _ ->
                Mono.FlattenedExternal

            Mono.MonoEnum _ _ _ _ ->
                Mono.FlattenedExternal

            _ ->
                Mono.StageCurried
    , rootArity =
        case node of
            Mono.MonoDefine expr _ ->
                nodeRootArity expr

            Mono.MonoTailFunc params _ _ ->
                Just (List.length params)

            Mono.MonoExtern monoType ->
                Just (List.length (Tuple.first (Mono.decomposeFunctionType monoType)))

            Mono.MonoManagerLeaf _ monoType ->
                Just (List.length (Tuple.first (Mono.decomposeFunctionType monoType)))

            Mono.MonoCtor _ shape _ ->
                Just (List.length shape.fieldTypes)

            Mono.MonoEnum _ _ _ _ ->
                Just 0

            Mono.MonoPortIncoming expr _ ->
                nodeRootArity expr

            Mono.MonoPortOutgoing expr _ ->
                nodeRootArity expr
    , bodyArities = nodeBodyArities node
    }


{-| Returns the parameter counts of the stages that follow a node's first, read from
the closures its branches return, or `Nothing` when its body is no such branch or
the branches do not agree.
-}
nodeBodyArities : Mono.MonoNode -> Maybe (List Int)
nodeBodyArities =
    let
        getNodeBodyArities : Mono.MonoNode -> Maybe (List Int)
        getNodeBodyArities node =
            case node of
                Mono.MonoDefine innerExpr _ ->
                    getExprBodyArities innerExpr

                Mono.MonoTailFunc _ bodyExpr _ ->
                    -- The body is the value returned, so a closure there counts
                    -- with its own parameters, unlike a define's closure.
                    getReturnedValueArities bodyExpr

                Mono.MonoPortIncoming innerExpr _ ->
                    getExprBodyArities innerExpr

                Mono.MonoPortOutgoing innerExpr _ ->
                    getExprBodyArities innerExpr

                _ ->
                    Nothing

        -- Branches inlined into the decision tree are in Inline leaves, not in the jumps.
        inlineLeaves : Mono.Decider Mono.MonoChoice -> List Mono.MonoExpr -> List Mono.MonoExpr
        inlineLeaves decider acc =
            case decider of
                Mono.Leaf (Mono.Inline inlineExpr) ->
                    inlineExpr :: acc

                Mono.Leaf (Mono.Jump _) ->
                    acc

                Mono.Chain _ yes no ->
                    inlineLeaves no (inlineLeaves yes acc)

                Mono.FanOut _ tests fallback ->
                    inlineLeaves fallback (List.foldl (\( _, d ) a -> inlineLeaves d a) acc (NE.toList tests))

        agreedArities : List Mono.MonoExpr -> Maybe (List Int)
        agreedArities branchExprs =
            case List.map getClosureArityFromExpr branchExprs of
                (Just first) :: rest ->
                    if List.all (\r -> r == Just first) rest then
                        Just first

                    else
                        Nothing

                _ ->
                    Nothing

        getClosureArityFromCase : Mono.Decider Mono.MonoChoice -> List ( Int, Mono.MonoExpr ) -> Maybe (List Int)
        getClosureArityFromCase decider jumps =
            agreedArities (List.map Tuple.second jumps ++ inlineLeaves decider [])

        getClosureArityFromIf : List ( Mono.MonoExpr, Mono.MonoExpr ) -> Mono.MonoExpr -> Maybe (List Int)
        getClosureArityFromIf branches final =
            agreedArities (List.map Tuple.second branches ++ [ final ])

        getExprBodyArities : Mono.MonoExpr -> Maybe (List Int)
        getExprBodyArities e =
            case e of
                Mono.MonoClosure _ body _ ->
                    case body of
                        Mono.MonoCase _ _ decider jumps _ ->
                            getClosureArityFromCase decider jumps

                        Mono.MonoIf branches final _ ->
                            getClosureArityFromIf branches final

                        _ ->
                            Nothing

                Mono.MonoCase _ _ decider jumps _ ->
                    getClosureArityFromCase decider jumps

                Mono.MonoIf branches final _ ->
                    getClosureArityFromIf branches final

                _ ->
                    Nothing

        getReturnedValueArities : Mono.MonoExpr -> Maybe (List Int)
        getReturnedValueArities e =
            case e of
                Mono.MonoClosure _ _ _ ->
                    getClosureArityFromExpr e

                Mono.MonoCase _ _ decider jumps _ ->
                    getClosureArityFromCase decider jumps

                Mono.MonoIf branches final _ ->
                    getClosureArityFromIf branches final

                _ ->
                    Nothing

        getClosureArityFromExpr : Mono.MonoExpr -> Maybe (List Int)
        getClosureArityFromExpr e =
            case e of
                Mono.MonoClosure closureInfo body _ ->
                    Just (List.length closureInfo.params :: MonoReturnArity.collectStageArities (Mono.typeOf body))

                _ ->
                    Nothing
    in
    getNodeBodyArities


{-| Returns whether a callee is a function-typed parameter of the enclosing
tail function.
-}
isDynamicCallee : CallEnv -> Mono.MonoExpr -> Bool
isDynamicCallee env funcExpr =
    case funcExpr of
        Mono.MonoVarLocal name monoType ->
            Set.member name env.dynamicParams && Mono.isFunctionType monoType

        _ ->
            False


{-| Returns whether a `let`-bound expression is to be recorded in
`varPolymorphicReturn`: a call, saturated or not, whose callee's type has a
`CEcoValue` type variable as its final return type, or a local already
recorded.

A call through a recorded name is made with `CallGenericApply`, because the
underlying function's result is a `CEcoValue` while the type at the call site
may say otherwise.

-}
exprHasPolymorphicReturn : CallEnv -> Mono.MonoExpr -> Bool
exprHasPolymorphicReturn env expr =
    let
        hasCEcoValueReturn : Mono.MonoType -> Bool
        hasCEcoValueReturn monoType =
            let
                ( _, finalReturn ) =
                    Mono.decomposeFunctionType monoType
            in
            case finalReturn of
                Mono.MVar _ Mono.CEcoValue ->
                    True

                _ ->
                    False
    in
    case expr of
        Mono.MonoCall _ func _ _ _ ->
            hasCEcoValueReturn (Mono.typeOf func)

        Mono.MonoVarLocal name _ ->
            Set.member name env.varPolymorphicReturn

        _ ->
            False


{-| Returns whether a callee is a local recorded in `varPolymorphicReturn`.
-}
calleeHasPolymorphicReturn : CallEnv -> Mono.MonoExpr -> Bool
calleeHasPolymorphicReturn env funcExpr =
    case funcExpr of
        Mono.MonoVarLocal name _ ->
            Set.member name env.varPolymorphicReturn

        _ ->
            False


{-| Returns `t` after `n` arguments have been applied to it, stopping early at a
type that is not a function.

A function type's layers can each take several arguments
(`MFunction [a, b] (MFunction [c] r)`), so the count is of arguments, not of
layers: a layer whose parameters are all consumed is removed, and a layer that
is only partly consumed keeps its remaining parameters, under its own
annotation.

-}
peelStages : Int -> Mono.MonoType -> Mono.MonoType
peelStages n t =
    if n <= 0 then
        t

    else
        case t of
            Mono.MFunction anno params body ->
                let
                    np =
                        List.length params
                in
                if n >= np then
                    peelStages (n - np) (Hash.value body)

                else
                    Mono.mFunction anno (List.map Hash.value (List.drop n params)) (Hash.value body)

            _ ->
                t


{-| Returns the type of what a callee of type `funcType` returns once it has all
the arguments of its known stages, `totalArgsConsumed` in number, for a call
whose own type is `resultType`. The number does not depend on how many arguments
the call supplies.

It is `funcType` with that many arguments applied (`peelStages`). When that is
still a function but `resultType` is not, it is the final result of the peeled
type instead: `funcType` can have more arguments than the known stages, and then
the peel stops short. A call whose result is itself a function keeps the peeled
type.

-}
saturatingEvaluatorReturnType : Mono.MonoType -> Int -> Mono.MonoType -> Mono.MonoType
saturatingEvaluatorReturnType resultType totalArgsConsumed funcType =
    let
        peeled =
            peelStages totalArgsConsumed funcType
    in
    if Mono.isFunctionType peeled && not (Mono.isFunctionType resultType) then
        Tuple.second (Mono.decomposeFunctionType peeled)

    else
        peeled


{-| Returns the `CallInfo` for a call of `func` with `args`, with the fields that
`annotateCallStaging` copies from the existing one empty.

A `FlattenedExternal` callee gets `CallDirectFlat`, no stages, and `resultType`
as its evaluator return type.

A `StageCurried` callee gets the segmentation of its type as `stageArities`.
`initialRemaining` is its source arity when a producer shows it and 0
otherwise, and the call is single-stage saturated when the arguments exactly
fill a positive `initialRemaining`. `remainingStageArities` comes from
`closureBodyStageArities`, or for a local from its recorded entry, and is
empty when neither knows. The call kind is `CallGenericApply` for a dynamic
callee or one recorded in `varPolymorphicReturn`. Otherwise it is
`CallSegmentationUnknown` when the source arity came from the type, or when
the call passes more arguments than a known positive source arity with no
later stages known, and `CallDirectKnownSegmentation` in the remaining cases.
A call of either of the first two kinds gets the `setArity` that
`MemberArity.setArity` finds for the callee's type.

-}
computeCallInfo :
    Callees
    -> CallEnv
    -> Mono.MonoExpr
    -> List Mono.MonoExpr
    -> Mono.MonoType
    -> Mono.CallInfo
computeCallInfo callees env func args resultType =
    let
        callModel =
            callModelForCallee callees env func
    in
    case callModel of
        Mono.FlattenedExternal ->
            { callModel = Mono.FlattenedExternal
            , stageArities = []
            , isSingleStageSaturated = False
            , initialRemaining = 0
            , remainingStageArities = []
            , closureKind = Nothing
            , captureAbi = Nothing
            , fastEvaluator = Nothing
            , fastEvaluatorSpec = Nothing
            , fastPapPrefix = Nothing
            , callKind = Mono.CallDirectFlat
            , evaluatorReturnType = resultType
            , printType = Nothing
            , callbackStamp = Nothing
            , setArity = Nothing
            }

        Mono.StageCurried ->
            let
                funcType : Mono.MonoType
                funcType =
                    Mono.typeOf func

                stageAritiesFull : List Int
                stageAritiesFull =
                    MonoReturnArity.collectStageArities funcType

                sourceArityInfo : SourceArity
                sourceArityInfo =
                    sourceArityForCallee callees env func

                sourceArity : Int
                sourceArity =
                    case sourceArityInfo of
                        FromProducer a ->
                            a

                        FromType _ ->
                            0

                argCount : Int
                argCount =
                    List.length args

                isSingleStageSaturated : Bool
                isSingleStageSaturated =
                    argCount == sourceArity && sourceArity > 0

                -- When positive, it must equal the arity the callee value still has.
                initialRemaining : Int
                initialRemaining =
                    sourceArity

                remainingStageArities : List Int
                remainingStageArities =
                    case closureBodyStageArities callees func of
                        Just arities ->
                            arities

                        Nothing ->
                            case func of
                                Mono.MonoVarLocal name _ ->
                                    Dict.get name env.varBodyStageArities
                                        |> Maybe.withDefault []

                                _ ->
                                    []

                hasUnknownExcessArgs : Bool
                hasUnknownExcessArgs =
                    argCount > sourceArity && List.isEmpty remainingStageArities && sourceArity > 0

                callKind : Mono.CallKind
                callKind =
                    case sourceArityInfo of
                        FromProducer _ ->
                            if isDynamicCallee env func then
                                Mono.CallGenericApply

                            else if calleeHasPolymorphicReturn env func then
                                Mono.CallGenericApply

                            else if hasUnknownExcessArgs then
                                Mono.CallSegmentationUnknown

                            else
                                Mono.CallDirectKnownSegmentation

                        FromType _ ->
                            if isDynamicCallee env func || calleeHasPolymorphicReturn env func then
                                Mono.CallGenericApply

                            else
                                Mono.CallSegmentationUnknown

                -- Arguments, not stages: a curried type such as
                -- MFunction [Int] (MFunction [Int] Int) can belong to a closure staged [2].
                totalArgsConsumed : Int
                totalArgsConsumed =
                    initialRemaining + List.sum remainingStageArities

                setArity : Maybe Int
                setArity =
                    case callKind of
                        Mono.CallSegmentationUnknown ->
                            MemberArity.setArity env.memberArities funcType

                        Mono.CallGenericApply ->
                            MemberArity.setArity env.memberArities funcType

                        _ ->
                            Nothing

                evaluatorReturnType : Mono.MonoType
                evaluatorReturnType =
                    saturatingEvaluatorReturnType resultType totalArgsConsumed funcType
            in
            { callModel = Mono.StageCurried
            , stageArities = stageAritiesFull
            , isSingleStageSaturated = isSingleStageSaturated
            , initialRemaining = initialRemaining
            , remainingStageArities = remainingStageArities
            , closureKind = Nothing
            , captureAbi = Nothing
            , fastEvaluator = Nothing
            , fastEvaluatorSpec = Nothing
            , fastPapPrefix = Nothing
            , callKind = callKind
            , evaluatorReturnType = evaluatorReturnType
            , printType = Nothing
            , callbackStamp = Nothing
            , setArity = setArity
            }
