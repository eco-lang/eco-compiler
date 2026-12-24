module Compiler.GenerateMlir.Lambdas exposing (processLambdas, processLambdasAfter, processLambdasUnit)

{-| MLIR has no nested functions, so every anonymous or let-bound local
function in a program must become a top-level `func.func` of its own. This
module generates those functions.

While generating an enclosing function, expression generation does not emit a
local function's body in place. It builds the closure value and queues the
function as a _pending lambda_ (`Ctx.PendingLambda`) in the context. Once the
enclosing nodes are generated, `processLambdas` turns the queue into
functions. Generating one lambda's body can queue further lambdas, so this is
repeated, round by round, until a round queues nothing.

A lambda's arguments are its _captures_, the free variables it closes over,
followed by its parameters, each at its ABI type (`Types.monoTypeToAbi`), so a
primitive arrives unboxed. A lambda without captures is generated under its
own name. A lambda with captures is generated as its _fast clone_, named with a
`$cap` suffix.

A lambda's body may also refer to _sibling mappings_: names bound by the
enclosing let chain, as they were mapped to SSA values when the lambda was
queued. Captures and parameters shadow a sibling of the same name.

@docs processLambdas, processLambdasAfter, processLambdasUnit

-}

import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Expr as Expr
import Compiler.GenerateMlir.LogicalTypes as LogicalTypes
import Compiler.GenerateMlir.Ops as Ops
import Compiler.GenerateMlir.TailRec as TailRec
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Mono as Mono
import Compiler.Monomorphize.Shuffle as Shuffle
import Dict
import Mlir.Mlir exposing (MlirAttr(..), MlirOp, MlirRegion, MlirType(..))
import Set
import System.Crash exposing (crash)



-- ====== LAMBDA PROCESSING ======


{-| Returns the function definitions for every lambda pending in `ctx`,
including those queued while generating them, together with the context
emptied of pending lambdas and pending function ops.

Function ops already in `ctx.pendingFuncOps` are returned ahead of each
round's lambdas. Two pending lambdas with the same name and the same contents
are generated once, whether they are queued in the same round or in different
rounds, while two with the same name and different contents are a crash.

-}
processLambdas : Ctx.Context -> ( List MlirOp, Ctx.Context )
processLambdas ctx =
    let
        r =
            processLambdaRounds Dict.empty Dict.empty 0 ctx
    in
    ( r.ops, r.ctx )


{-| Generates the lambdas pending in `ctx` as `processLambdas` does, for one
output unit (`Compiler.GenerateMlir.Units`), after the units before it:
`prior` holds every lambda an earlier unit generated, by name, and a lambda
queued again here is checked against that copy and not generated again. Returns
the ops, the context, every lambda generated so far (`prior` included), and
`requeued`, how many queued lambdas an earlier unit had generated. `own` is
empty: only `processLambdasUnit` gives it.
-}
processLambdasAfter :
    Dict.Dict String Ctx.PendingLambda
    -> Ctx.Context
    -> { ops : List MlirOp, ctx : Ctx.Context, generated : Dict.Dict String Ctx.PendingLambda, requeued : Int, own : List String }
processLambdasAfter prior ctx =
    let
        r =
            processLambdaRounds prior prior 0 ctx
    in
    { ops = r.ops, ctx = r.ctx, generated = r.generated, requeued = r.requeued, own = [] }


{-| Generates the lambdas pending in `ctx` as `processLambdas` does, for one
output unit that is its own fragment (plans/incremental-front-end-04-mlir-fragment-cache.md
C2): every lambda the unit queues is generated in it, whether or not an earlier
unit generated it too, so that the unit's fragment depends on its own specs
only. `programWide` holds every lambda generated so far, by name; a lambda an
earlier unit generated must be the same lambda (`sameLambda`), or the compile
crashes (MONO\_019). Returns the ops, the context, `programWide` with this
unit's lambdas added, `requeued`, how many of this unit's lambdas an
earlier unit had generated, and `own`, the names of this unit's lambdas.
-}
processLambdasUnit :
    Dict.Dict String Ctx.PendingLambda
    -> Ctx.Context
    -> { ops : List MlirOp, ctx : Ctx.Context, generated : Dict.Dict String Ctx.PendingLambda, requeued : Int, own : List String }
processLambdasUnit programWide ctx =
    let
        r =
            processLambdaRounds Dict.empty Dict.empty 0 ctx

        ( merged, requeued ) =
            Dict.foldl
                (\name lambda ( acc, n ) ->
                    case Dict.get name acc of
                        Just other ->
                            if sameLambda other lambda then
                                ( acc, n + 1 )

                            else
                                crash
                                    ("MONO_019 violation: two different lambdas are both named '"
                                        ++ name
                                        ++ "' in two output units; a lambdaId must identify one logical lambda"
                                    )

                        Nothing ->
                            ( Dict.insert name lambda acc, n )
                )
                ( programWide, 0 )
                r.generated
    in
    { ops = r.ops, ctx = r.ctx, generated = merged, requeued = requeued, own = Dict.keys r.generated }


{-| Generates the pending lambdas of `ctx` round by round, as `processLambdas`
describes. `generated` holds every lambda generated in an earlier round, by
name. A lambda queued again in a later round, such as one that bytes fusion
compiled in a function and that the body of another lambda queues again
(finding F11), is not generated a second time.
-}
processLambdaRounds :
    Dict.Dict String Ctx.PendingLambda
    -> Dict.Dict String Ctx.PendingLambda
    -> Int
    -> Ctx.Context
    -> { ops : List MlirOp, ctx : Ctx.Context, generated : Dict.Dict String Ctx.PendingLambda, requeued : Int }
processLambdaRounds prior generated requeued ctx =
    case ctx.pendingLambdas of
        [] ->
            -- Also drain any pre-generated func ops (e.g. from local tail-rec functions)
            { ops = ctx.pendingFuncOps, ctx = { ctx | pendingFuncOps = [] }, generated = generated, requeued = requeued }

        queued ->
            let
                -- test.shuffle (plans/incremental-front-end-03-order-free-output.md B1): the round in a drawn order.
                lambdas =
                    Shuffle.permuteList ctx.ecoConfig.test.shuffle queued

                ctxCleared =
                    { ctx | pendingLambdas = [], pendingFuncOps = [] }

                -- Pre-generated func ops accumulated before this round
                priorFuncOps =
                    ctx.pendingFuncOps

                -- Deduplicate lambdas by name to avoid duplicate function definitions,
                -- against this round and every earlier one (`generated`).
                -- The same lambda can legitimately be queued twice:
                -- BytesFusion compiles a decoder binding AND the fused path
                -- references the same lambda, so `generateClosure` runs twice on one
                -- `MonoClosure` and queues two identical entries. Those are dropped.
                -- Two entries that share a name but differ are two different lambdas
                -- under one lambdaId, which MONO_019 forbids; dropping one would
                -- silently miscompile every call to it, so that crashes instead.
                -- Of two copies queued in one round, the one with the least sibling
                -- mappings is kept, not the first: which copy is queued first follows node
                -- order, and the kept copy's siblings set the lambda's first SSA number
                -- (plans/incremental-front-end-03-order-free-output.md B2).
                ( generatedAfter, dedupedLambdas ) =
                    let
                        ( seenAfter, revResult ) =
                            List.foldl
                                (\lambda ( seen, acc ) ->
                                    case Dict.get lambda.name seen of
                                        Just kept ->
                                            if sameLambda kept lambda then
                                                if not (Dict.member lambda.name generated) && siblingKey lambda < siblingKey kept then
                                                    ( Dict.insert lambda.name lambda seen, acc )

                                                else
                                                    ( seen, acc )

                                            else
                                                crash
                                                    ("MONO_019 violation: two different lambdas are both named '"
                                                        ++ lambda.name
                                                        ++ "' (in "
                                                        ++ ctx.currentFuncName
                                                        ++ "); a lambdaId must identify one logical lambda"
                                                    )

                                        Nothing ->
                                            ( Dict.insert lambda.name lambda seen, lambda.name :: acc )
                                )
                                ( generated, [] )
                                lambdas
                    in
                    ( seenAfter, List.filterMap (\name -> Dict.get name seenAfter) (List.reverse revResult) )

                ( revLambdaOps, ctxAfter ) =
                    List.foldl
                        (\lambda ( accOps, accCtx ) ->
                            let
                                ( ops, newCtx ) =
                                    generateLambdaFunc accCtx lambda

                                -- Reset varMappings after each lambda func
                                -- to prevent stale entries leaking to the next lambda.
                                cleanCtx =
                                    { newCtx | varMappings = Dict.empty }
                            in
                            ( List.reverse ops ++ accOps, cleanCtx )
                        )
                        ( [], ctxCleared )
                        dedupedLambdas

                requeuedHere =
                    List.foldl
                        (\lambda n ->
                            if Dict.member lambda.name prior then
                                n + 1

                            else
                                n
                        )
                        0
                        lambdas

                more =
                    processLambdaRounds prior generatedAfter (requeued + requeuedHere) ctxAfter
            in
            { more | ops = priorFuncOps ++ List.reverse revLambdaOps ++ more.ops }


{-| The sibling mappings of a pending lambda as a comparable list, by name with
the SSA name each is bound to: the order in which two copies of one lambda are
told apart.
-}
siblingKey : Ctx.PendingLambda -> List ( String, String )
siblingKey lambda =
    Dict.toList lambda.siblingMappings |> List.map (\( n, info ) -> ( n, info.ssaVar ))


{-| Returns whether two pending lambdas queued under one name are the same lambda queued
twice: the same captures, parameters, body, return type and tail-recursion
role. `siblingMappings` is not compared, since it records SSA names of the
enclosing function at the point each copy was queued, which differ between two
queuings of one lambda without changing the lambda.
-}
sameLambda : Ctx.PendingLambda -> Ctx.PendingLambda -> Bool
sameLambda a b =
    a.captures
        == b.captures
        && a.params
        == b.params
        && a.returnType
        == b.returnType
        && a.tailRecSelf
        == b.tailRecSelf
        && a.body
        == b.body


{-| Builds the function definition of `lambda`, with the context's current
function name set to the lambda's name and its count of local functions
(`localFnOrdinal`) reset.
-}
generateLambdaFunc : Ctx.Context -> Ctx.PendingLambda -> ( List MlirOp, Ctx.Context )
generateLambdaFunc ctxIn lambda =
    generateLambdaFuncNamed { ctxIn | currentFuncName = lambda.name, localFnOrdinal = 0 } lambda


{-| Builds the function definition of `lambda`: one `func.func`, carrying
logical-type attributes, named after the lambda, with `$cap` appended when it
has captures.

The body is generated in a fresh scope: captures, parameters and sibling
mappings are in it, and nothing else of the enclosing function's state.
`nextVar` starts at the argument count or one past every numeric SSA name
among the siblings, whichever is larger, so a fresh name cannot collide with
one of them; it does not depend on the function generated before the lambda.

A tail-recursive lambda's body becomes a loop through
`TailRec.compileTailFuncToWhile`, over its parameters only. When it refers to
itself by name, the body first builds a closure of the lambda itself with
`eco.papCreate` over its captures, and that closure is what the name means
inside the body; a sibling of the same name is not imported. Any other lambda's
body is generated with `Expr.generateExpr`; unless the body ends in its own
terminator, the result is coerced to the ABI return type and returned.

-}
generateLambdaFuncNamed : Ctx.Context -> Ctx.PendingLambda -> ( List MlirOp, Ctx.Context )
generateLambdaFuncNamed ctx lambda =
    let
        hasCaptures =
            not (List.isEmpty lambda.captures)

        captureArgPairs : List ( String, MlirType )
        captureArgPairs =
            List.map (\( name, monoTy ) -> ( "%" ++ name, Types.monoTypeToAbi monoTy )) lambda.captures

        paramArgPairs : List ( String, MlirType )
        paramArgPairs =
            List.map (\( name, monoTy ) -> ( "%" ++ name, Types.monoTypeToAbi monoTy )) lambda.params

        allArgPairs : List ( String, MlirType )
        allArgPairs =
            captureArgPairs ++ paramArgPairs

        varMappingsWithArgs : Dict.Dict String Ctx.VarInfo
        varMappingsWithArgs =
            List.foldl
                (\( name, monoTy ) acc ->
                    let
                        mlirType =
                            Types.monoTypeToAbi monoTy

                        varName =
                            "%" ++ name
                    in
                    Dict.insert name
                        { ssaVar = varName
                        , mlirType = mlirType
                        }
                        acc
                )
                Dict.empty
                (lambda.captures ++ lambda.params)

        -- Nothing for a non-numeric name such as "%decider".
        parseNumericIndex : String -> Maybe Int
        parseNumericIndex ssaName =
            if String.startsWith "%" ssaName then
                String.dropLeft 1 ssaName |> String.toInt

            else
                Nothing

        maxSiblingIndex : Int
        maxSiblingIndex =
            lambda.siblingMappings
                |> Dict.values
                |> List.filterMap (\info -> parseNumericIndex info.ssaVar)
                |> List.maximum
                |> Maybe.withDefault -1

        -- Past the arguments and every sibling's %N. Not the context's counter, which the
        -- function generated before this one left behind: a lambda's SSA names depend only
        -- on the lambda (plans/incremental-front-end-03-order-free-output.md B2).
        nextVarBase : Int
        nextVarBase =
            max (List.length allArgPairs) (maxSiblingIndex + 1)

        -- The self name is bound to a local closure instead (see below).
        filteredSiblingMappings : Dict.Dict String Ctx.VarInfo
        filteredSiblingMappings =
            case lambda.tailRecSelf of
                Just selfName ->
                    Dict.remove selfName lambda.siblingMappings

                Nothing ->
                    lambda.siblingMappings

        varMappingsWithSiblings : Dict.Dict String Ctx.VarInfo
        varMappingsWithSiblings =
            Dict.union varMappingsWithArgs filteredSiblingMappings

        ctxWithArgs : Ctx.Context
        ctxWithArgs =
            -- A new function: the enclosing function's split parameters and sret layout do not apply.
            -- Lambdas are generated after every node, so what `localEvaluatorParams` and
            -- `decoderExprs` hold here was recorded by the lambda generated before this one,
            -- by local name: a stale entry boxed an `i64` argument of a local tail function
            -- whenever another lambda had bound the same name (seen under `test.shuffle`,
            -- plans/incremental-front-end-03-order-free-output.md B2).
            { ctx
                | varMappings = varMappingsWithSiblings
                , nextVar = nextVarBase
                , splitAggParams = Dict.empty
                , sretTailLayout = Nothing
                , localEvaluatorParams = Dict.empty
                , decoderExprs = Dict.empty
            }

        actualResultType : MlirType
        actualResultType =
            Types.monoTypeToAbi lambda.returnType
    in
    case lambda.tailRecSelf of
        Just selfName ->
            -- Captures stay function arguments outside the loop state; scf.while is not isolated from above.
            let
                ( selfPrefixOps, ctxForTailRec ) =
                    let
                        selfFunctionName =
                            if hasCaptures then
                                lambda.name ++ "$cap"

                            else
                                lambda.name

                        selfArity =
                            List.length lambda.captures + List.length lambda.params

                        selfNumCaptured =
                            List.length lambda.captures

                        captureMlirTypes =
                            List.map (\( _, monoTy ) -> Types.monoTypeToAbi monoTy) lambda.captures

                        selfOperandTypesAttr =
                            if List.isEmpty captureMlirTypes then
                                Dict.empty

                            else
                                Dict.singleton "_operand_types"
                                    (ArrayAttr Nothing (List.map TypeAttr captureMlirTypes))

                        selfFastEvaluatorAttr =
                            if hasCaptures then
                                Dict.singleton "_fast_evaluator" (SymbolRefAttr (lambda.name ++ "$cap"))

                            else
                                Dict.empty

                        -- The kind of the unboxed ABI return type; the attribute is omitted for kind 0 (boxed).
                        selfResultKind =
                            Types.mlirTypeToKind (Types.monoTypeToAbi lambda.returnType)

                        selfResultKindAttr =
                            if selfResultKind == 0 then
                                Dict.empty

                            else
                                Dict.singleton "_result_kind" (IntAttr (Just I8) selfResultKind)

                        selfPapAttrs =
                            Dict.union selfResultKindAttr
                                (Dict.union selfFastEvaluatorAttr
                                    (Dict.union selfOperandTypesAttr
                                        (Dict.fromList
                                            [ ( "function", SymbolRefAttr selfFunctionName )
                                            , ( "arity", IntAttr Nothing (Ops.assertStageArity selfArity) )
                                            , ( "num_captured", IntAttr Nothing selfNumCaptured )
                                            ]
                                            |> Ops.withSlotKinds captureMlirTypes
                                        )
                                    )
                                )

                        captureVarNames =
                            List.map (\( capName, _ ) -> "%" ++ capName) lambda.captures

                        ( selfVar, ctxAfterFresh ) =
                            Ctx.freshVar ctxWithArgs

                        ( ctxAfterPap, selfPapOp ) =
                            Ops.mlirOp ctxAfterFresh "eco.papCreate"
                                |> Ops.opBuilder.withOperands captureVarNames
                                |> Ops.opBuilder.withResults [ ( selfVar, Types.ecoValue ) ]
                                |> Ops.opBuilder.withAttrs selfPapAttrs
                                |> Ops.opBuilder.build

                        ctxWithSelf =
                            Ctx.addVarMapping selfName
                                selfVar
                                Types.ecoValue
                                ctxAfterPap
                    in
                    ( [ selfPapOp ], ctxWithSelf )

                ( tailRecOps, bodyTerminator, ctx1 ) =
                    TailRec.compileTailFuncToWhile ctxForTailRec lambda.name paramArgPairs (List.map Tuple.second lambda.params) lambda.body actualResultType Nothing

                funcBodyRegion : MlirRegion
                funcBodyRegion =
                    Ops.mkRegion allArgPairs (selfPrefixOps ++ tailRecOps) bodyTerminator

                funcName =
                    if hasCaptures then
                        lambda.name ++ "$cap"

                    else
                        lambda.name

                ( ctx2, fastCloneOpRaw ) =
                    Ops.funcFunc ctx1 funcName allArgPairs actualResultType funcBodyRegion

                captureMonoTypes : List Mono.MonoType
                captureMonoTypes =
                    List.map Tuple.second lambda.captures

                paramMonoTypes : List Mono.MonoType
                paramMonoTypes =
                    List.map Tuple.second lambda.params

                fastCloneOp =
                    LogicalTypes.addLogicalTypesAttr
                        ctx2.ecoConfig.logicalTypes.customMaxFields
                        ctx2.typeRegistry.ctorShapes
                        (captureMonoTypes ++ paramMonoTypes)
                        lambda.returnType
                        fastCloneOpRaw
            in
            ( [ fastCloneOp ], ctx2 )

        Nothing ->
            let
                exprResult : Expr.ExprResult
                exprResult =
                    Expr.generateExpr ctxWithArgs lambda.body

                ( coerceOps, finalVar, coerceCtx ) =
                    Expr.coerceResultToType exprResult.ctx exprResult.resultVar exprResult.resultType actualResultType

                ( _, returnOp ) =
                    Ops.ecoReturn coerceCtx finalVar actualResultType

                region : MlirRegion
                region =
                    Ops.mkRegion allArgPairs (exprResult.ops ++ coerceOps) returnOp

                funcName =
                    if hasCaptures then
                        lambda.name ++ "$cap"

                    else
                        lambda.name

                ( ctx2, fastCloneOpRaw ) =
                    Ops.funcFunc exprResult.ctx funcName allArgPairs actualResultType region

                captureMonoTypes : List Mono.MonoType
                captureMonoTypes =
                    List.map Tuple.second lambda.captures

                paramMonoTypes : List Mono.MonoType
                paramMonoTypes =
                    List.map Tuple.second lambda.params

                fastCloneOp =
                    LogicalTypes.addLogicalTypesAttr
                        ctx2.ecoConfig.logicalTypes.customMaxFields
                        ctx2.typeRegistry.ctorShapes
                        (captureMonoTypes ++ paramMonoTypes)
                        lambda.returnType
                        fastCloneOpRaw
            in
            ( [ fastCloneOp ], ctx2 )
