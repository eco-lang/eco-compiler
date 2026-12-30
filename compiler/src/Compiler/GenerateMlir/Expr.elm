module Compiler.GenerateMlir.Expr exposing
    ( ExprResult
    , generateExpr, unscopedTailCallError
    , coerceResultToType
    , createDummyValue
    , collectLetBoundNames, addPlaceholderMappings
    , lambdaSymbolOf, SplitNeeds, paramSplitAdmissible, paramSplitNeeds, splitNeedsMet, promotableCtorCall, scanChainForwardRefs, tupleBinderPromotable
    , fastRefBaseName
    )

{-| The body of an Elm function is an expression, and this module turns one
monomorphized expression into the MLIR ops that compute it. `generateExpr` is
that translation; nearly everything else in the file is a case of it or a helper
to one.

The translation keeps track of the type each SSA value actually has, which is
not always the type its Elm type maps to. `Compiler.GenerateMlir.Types`
defines the two mappings: the _ABI type_ a value has at a boundary between
pieces of code, where Bool is `!eco.value`, and the _operand type_ inside a
function, where Bool can be an `i1`. A value can also be a _value aggregate_, a
tuple or constructor held as one SSA value of type `!eco.tuple2<..>`,
`!eco.tuple3<..>` or `!eco.custom<..>` instead of on the heap. So an
`ExprResult` carries the SSA type of its value, and a value that meets a
place expecting another type can be converted: boxed with `eco.box`,
put on the heap with `eco.to_heap`, unboxed with `eco.unbox`, or read back
from the heap with `eco.from_heap` (`coerceResultToType`, `boxToEcoValue`).

Calls are the largest part of the file. How a call is made is decided mostly by the
optimizer, which attaches a `CallInfo` to it, and by tables in the context.
A function value is a closure that takes its arguments in _stages_, groups
that it takes one after another. A call to a global or kernel that supplies
all it takes is ordinarily an `eco.call`; most other calls are applications
through the closure, `eco.papExtend`, made stage by stage where the stages are
known and left to the runtime where they are not.

Some calls are made in a cheaper way. A constructor call can be built in place,
and a call the optimizer has proved to reach one particular closure can call that
closure's code directly (a _fast dispatch_). Calls to some library functions
become ops: an _intrinsic_ is an op or a few in place of the call, and a loop
template is an op that calls the function's callback in a loop, as for
`String.foldl`. Calls to `Bytes.Encode.encode` and `Bytes.Decode.decode` can be
compiled into code that writes or reads the bytes directly (_bytes fusion_,
`Compiler.GenerateMlir.BytesFusion.Emit`).

A closure expression ordinarily becomes an `eco.papCreate`, and its body is queued in the
context to be emitted as a function of its own. Bindings in a let chain can
refer to bindings later in the chain, through closures, so before a chain is
generated each of its names is given a _placeholder_, an SSA name a closure
can capture before anything defines it, and the binding's value can later be
renamed onto it. Closures that start a let chain and capture one another
can be created together by one `eco.papCreateGroup`.

An `if` becomes a value-producing `eco.case` whose alternatives end in
`eco.yield`; so does a case's decision tree with at least one test, as
`eco.case` ops nested where a test may only run after another has passed. A
branch shared by several leaves is copied into each.

A large part of the file serves one optimization: keeping tuples and constructors
off the heap. A tuple literal or constructor call bound by a let can be built
as a value aggregate when an _escape walk_ (`walkPromo`) over the let's body
admits every use of the name, for instance when it is only read field by field.
Two kinds of worker, prepared elsewhere and listed in the context, extend the
same idea across calls. A `$psplit` worker takes a tuple or constructor
parameter as its fields; a `$sret` worker returns
the fields of its result, a tuple or a constructor, as separate results. Inside a
`$sret` worker the expressions whose value is the function's result form its
_result spine_, which the context's `sretTailLayout` marks. On the spine a tuple
with the slot types of the result is built as an aggregate, and a case of such a
tuple yields one value per field (a _decomposed yield_) and rebuilds the tuple
after the case.


# Result Type

@docs ExprResult


# Expression Generation

@docs generateExpr, unscopedTailCallError


# Boxing and Coercion

@docs coerceResultToType


# Utilities

@docs createDummyValue


# Let-binding Helpers

@docs collectLetBoundNames, addPlaceholderMappings
@docs lambdaSymbolOf, SplitNeeds, paramSplitAdmissible, paramSplitNeeds, splitNeedsMet, promotableCtorCall, scanChainForwardRefs, tupleBinderPromotable
@docs fastRefBaseName

-}

import Array exposing (Array)
import Compiler.Core.Annotation exposing (Region)
import Compiler.Core.Name as Name
import Compiler.Config as Config
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.BytesFusion.Emit as BFEmit
import Compiler.GenerateMlir.BytesFusion.Reify as BFReify
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.CtorCensus as CtorCensus
import Compiler.GenerateMlir.HashedSpine as HashedSpine
import Compiler.GenerateMlir.Intrinsics as Intrinsics
import Compiler.GenerateMlir.KernelAbi as KernelAbi
import Compiler.GenerateMlir.Names as Names
import Compiler.GenerateMlir.Ops as Ops
import Compiler.GenerateMlir.Patterns as Patterns
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.DecisionTree.Test as Test
import Compiler.IR.Kernel.Abi as KernelAbiTable
import Compiler.IR.Kernel.Intrinsics as KernelIntrinsics
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Closure as Closure
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.MonoOpt.LetGroup as LetGroup exposing (ClosureBinding)
import Compiler.IR.Source.StringLiteral as StringLiteral
import Compiler.LocalOpt.Typed.DecisionTree as DT
import Data.NonEmptyList as NE
import Dict
import Hash exposing (Hashed)
import Kv
import List.Extra as ListX
import Mlir.Mlir exposing (MlirAttr(..), MlirBlock, MlirOp, MlirRegion(..), MlirType(..))
import OrderedDict
import Set
import System.Crash exposing (crash)



-- ====== EXPRESSION RESULT ======


{-| The MLIR for one expression: the ops that compute it, the SSA value that
holds it, and the context to carry on with.

`resultType` is the type the SSA value actually has, which can differ from
what the expression's Mono type maps to at an ABI boundary (a Bool can be `i1`
here, a promoted tuple is a value aggregate). A caller that needs a particular
type can coerce with `coerceResultToType`.

-}
type alias ExprResult =
    { ops : List MlirOp
    , resultVar : String
    , resultType : MlirType
    , ctx : Ctx.Context
    }


{-| Returns a result with no ops whose value is the existing SSA value `var` of
type `ty`.
-}
emptyResult : Ctx.Context -> String -> MlirType -> ExprResult
emptyResult ctx var ty =
    { ops = [], resultVar = var, resultType = ty, ctx = ctx }


{-| Returns `ops` with every occurrence of the SSA name `fromVar` replaced by
`toVar`: in each op's id, operands and results, and in the ops and terminators
of nested regions. Block arguments are left alone, because they bind names of
their own.
-}
renameSsaVarInOps : String -> String -> List MlirOp -> List MlirOp
renameSsaVarInOps fromVar toVar ops =
    let
        renameVar : String -> String
        renameVar v =
            if v == fromVar then
                toVar

            else
                v

        renameOp : MlirOp -> MlirOp
        renameOp op =
            { op
                | id = renameVar op.id
                , operands = List.map renameVar op.operands
                , results = List.map (\( n, t ) -> ( renameVar n, t )) op.results
                , regions = List.map (renameSsaVarInRegion fromVar toVar) op.regions
            }
    in
    List.map renameOp ops


{-| Returns the region with `fromVar` renamed to `toVar` in every block, as
`renameSsaVarInOps` does for a list of ops.
-}
renameSsaVarInRegion : String -> String -> MlirRegion -> MlirRegion
renameSsaVarInRegion fromVar toVar (MlirRegion r) =
    MlirRegion
        { entry = renameSsaVarInBlock fromVar toVar r.entry
        , blocks = OrderedDict.map (\_ block -> renameSsaVarInBlock fromVar toVar block) r.blocks
        }


{-| Returns the block with `fromVar` renamed to `toVar` in its body and its
terminator, leaving its arguments unchanged.
-}
renameSsaVarInBlock : String -> String -> MlirBlock -> MlirBlock
renameSsaVarInBlock fromVar toVar block =
    { block
        | body = renameSsaVarInOps fromVar toVar block.body
        , terminator = renameSsaVarInSingleOp fromVar toVar block.terminator
    }


{-| Returns the one op with `fromVar` renamed to `toVar`, as
`renameSsaVarInOps` does for a list.
-}
renameSsaVarInSingleOp : String -> String -> MlirOp -> MlirOp
renameSsaVarInSingleOp fromVar toVar op =
    let
        renameVar : String -> String
        renameVar v =
            if v == fromVar then
                toVar

            else
                v
    in
    { op
        | id = renameVar op.id
        , operands = List.map renameVar op.operands
        , results = List.map (\( n, t ) -> ( renameVar n, t )) op.results
        , regions = List.map (renameSsaVarInRegion fromVar toVar) op.regions
    }


{-| Returns the result with its value renamed to `desiredVar`, throughout its
ops and nested regions. This is how a let binding's value is made to define
the placeholder name that sibling closures have already captured.
-}
forceResultVar : String -> ExprResult -> ExprResult
forceResultVar desiredVar exprResult =
    if exprResult.resultVar == desiredVar then
        exprResult

    else
        let
            renamedOps =
                renameSsaVarInOps exprResult.resultVar desiredVar exprResult.ops
        in
        { exprResult
            | ops = renamedOps
            , resultVar = desiredVar
        }


{-| Tells whether one of the top-level `ops` (not a nested region) lists `var`
among its results.
-}
isVarDefinedInOps : String -> List MlirOp -> Bool
isVarDefinedInOps var ops =
    List.any (\op -> List.any (\( name, _ ) -> name == var) op.results) ops


{-| Rewrites each top-level `eco.papCreate` in `result` that captures
`placeholderVar`, the closure's own not-yet-defined name: the operand becomes
`unitVar`, and the operand positions it occupied are listed in a
`self_capture_indices` attribute. The context is returned unchanged.
-}
fixSelfCaptures : String -> String -> Ctx.Context -> ExprResult -> ( ExprResult, Ctx.Context )
fixSelfCaptures placeholderVar unitVar ctx result =
    let
        fixOp : MlirOp -> MlirOp
        fixOp op =
            if op.name == "eco.papCreate" && List.member placeholderVar op.operands then
                let
                    selfIndices =
                        List.indexedMap
                            (\i v ->
                                if v == placeholderVar then
                                    Just i

                                else
                                    Nothing
                            )
                            op.operands
                            |> List.filterMap identity

                    newOperands =
                        List.map
                            (\v ->
                                if v == placeholderVar then
                                    unitVar

                                else
                                    v
                            )
                            op.operands

                    selfCaptureAttr =
                        Dict.singleton "self_capture_indices"
                            (ArrayAttr (Just I64)
                                (List.map (\i -> IntAttr Nothing i) selfIndices)
                            )
                in
                { op
                    | operands = newOperands
                    , attrs = Dict.union selfCaptureAttr op.attrs
                }

            else
                op
    in
    ( { result | ops = List.map fixOp result.ops }, ctx )


{-| Tells whether a top-level `eco.papCreate` in `ops` captures
`placeholderVar`.
-}
hasSelfCapture : String -> List MlirOp -> Bool
hasSelfCapture placeholderVar ops =
    List.any
        (\op -> op.name == "eco.papCreate" && List.member placeholderVar op.operands)
        ops



-- ====== HELPER FUNCTIONS ======


{-| A reference to the function a fast-dispatch stamp names: the closure's
lambda id, and the specialization whose top-level closure it is, if it is one.

The two are needed because the function is emitted under different names. A
specialization's top-level closure is emitted under the specialization's
function name, not under its lambda id; any other closure is emitted under
`lambdaSymbolOf` of its lambda id.

-}
type alias FastRef =
    ( Mono.LambdaId, Maybe Mono.SpecId )


{-| Returns the symbol the function `FastRef` names was emitted under: the
specialization's function name when there is one, otherwise the lambda's name.
-}
fastRefBaseName : Ctx.Context -> FastRef -> String
fastRefBaseName ctx ( lambdaId, maybeSpec ) =
    case maybeSpec of
        Just specId ->
            specIdToFuncName ctx.registry specId

        Nothing ->
            lambdaSymbolOf ctx lambdaId


{-| Returns the MLIR function name of a specialization (`StableNames.symbolOf`):
the symbol the registry holds for it, or, when the registry holds none, a name
made from its global and its specialization id. In the second case an id missing
from the registry crashes.
-}
specIdToFuncName : Mono.SpecializationRegistry -> Mono.SpecId -> String
specIdToFuncName =
    StableNames.symbolOf


{-| Creates a placeholder value of `mlirType`, for a place that needs a value
whose contents do not matter, such as a path that is never reached. It is a
zero constant for `i64`, `f64` and `i32`, and the Unit constant for every other
type, so its type is `!eco.value` whenever `mlirType` is not one of those
three. `mlirType` should be an ABI or heap slot type, where a Bool is
`!eco.value` and not `i1`.
-}
createDummyValue : Ctx.Context -> MlirType -> ( List MlirOp, String, Ctx.Context )
createDummyValue ctx mlirType =
    let
        ( resultVar, ctx1 ) =
            Ctx.freshVar ctx
    in
    case mlirType of
        I64 ->
            let
                ( ctx2, op ) =
                    Ops.arithConstantInt ctx1 resultVar 0
            in
            ( [ op ], resultVar, ctx2 )

        F64 ->
            let
                ( ctx2, op ) =
                    Ops.arithConstantFloat ctx1 resultVar 0.0
            in
            ( [ op ], resultVar, ctx2 )

        I32 ->
            let
                ( ctx2, op ) =
                    Ops.arithConstantChar ctx1 resultVar 0
            in
            ( [ op ], resultVar, ctx2 )

        _ ->
            let
                ( ctx2, op ) =
                    Ops.ecoConstantUnit ctx1 resultVar
            in
            ( [ op ], resultVar, ctx2 )



-- ====== GENERATE EXPRESSION ======


{-| Generates the MLIR for one monomorphized expression in the context `ctx0`,
returning its ops, its value and the context to continue with.

The context's `sretTailLayout` marks the result spine, and only a tuple
literal, let, destructuring, case or if keeps it for its own generation; every
other expression clears it first. A call on the spine is first tried as a call that gives the spine's
value as an aggregate: of the constructor the `$sret` worker returns, or of a
global with a matching `$sret` worker of its own. A let is first tried as an
inlined bytes decode. A record's fields are put in layout order, and a
record access or update takes its layout from the type of the record it reads.

A `MonoTailCall` crashes the compiler with `unscopedTailCallError`. A
`MonoAccessorValue`, which earlier passes are expected to have removed,
crashes it too.

-}
generateExpr : Ctx.Context -> Mono.MonoExpr -> ExprResult
generateExpr ctx0 expr =
    let
        ctx =
            case ctx0.sretTailLayout of
                Nothing ->
                    ctx0

                Just _ ->
                    case expr of
                        Mono.MonoTupleCreate _ _ _ ->
                            ctx0

                        Mono.MonoLet _ _ _ ->
                            ctx0

                        Mono.MonoDestruct _ _ _ ->
                            ctx0

                        Mono.MonoCase _ _ _ _ _ ->
                            ctx0

                        Mono.MonoIf _ _ _ ->
                            ctx0

                        _ ->
                            { ctx0 | sretTailLayout = Nothing }
    in
    case expr of
        Mono.MonoLiteral lit _ ->
            generateLiteral ctx lit

        Mono.MonoVarLocal name _ ->
            case Dict.get name ctx.splitAggParams of
                Just splitInfo ->
                    -- A whole-value use of a name held as scalar slots: rebuild
                    -- the value from the current slots. Elm values are
                    -- immutable, so the rebuilt value is indistinguishable.
                    let
                        ( matOps, matVar, ctxM ) =
                            Patterns.materializeSplitParam ctx splitInfo
                    in
                    { ops = matOps
                    , resultVar = matVar
                    , resultType = Types.ecoValue
                    , ctx = ctxM
                    }

                Nothing ->
                    let
                        ( varName, varType ) =
                            Ctx.lookupVar ctx name
                    in
                    emptyResult ctx varName varType

        Mono.MonoVarGlobal _ specId monoType ->
            generateVarGlobal ctx specId monoType

        Mono.MonoVarKernel _ kernelPrefix home name monoType ->
            generateVarKernel ctx kernelPrefix home name monoType

        Mono.MonoList _ items listType ->
            generateList ctx items listType

        Mono.MonoClosure closureInfo body monoType ->
            generateClosure ctx closureInfo body monoType

        Mono.MonoCall _ func args resultType callInfo ->
            case trySretCtorLeaf ctx0 func args of
                Just res ->
                    res

                Nothing ->
                    case trySretFreshLeaf ctx0 func args of
                        Just res ->
                            res

                        Nothing ->
                            generateCall ctx func args resultType callInfo

        Mono.MonoTailCall name _ _ ->
            crash (unscopedTailCallError name)

        Mono.MonoIf branches final monoType ->
            -- `if` is on the result spine: `generateIf` clears the flag for
            -- the condition and keeps it for the branches, and the returned
            -- ctx carries the caller's flag, as the tuple arm does.
            let
                res =
                    generateIf ctx branches final monoType

                resCtx =
                    res.ctx
            in
            { res | ctx = { resCtx | sretTailLayout = ctx.sretTailLayout } }

        Mono.MonoLet def body _ ->
            case tryInlinedDecodeFusion ctx def body of
                Just result ->
                    result

                Nothing ->
                    generateLet ctx def body

        Mono.MonoDestruct destructor body _ ->
            generateDestruct ctx destructor body

        Mono.MonoCase _ _ decider jumps resultType ->
            generateCase ctx decider jumps resultType

        Mono.MonoRecordCreate namedFields monoType ->
            let
                layout =
                    Types.computeRecordLayout (getRecordFields monoType)

                orderedExprs =
                    List.map
                        (\fieldInfo ->
                            ListX.find (\( n, _ ) -> n == fieldInfo.name) namedFields
                                |> Maybe.map Tuple.second
                                |> Maybe.withDefault Mono.MonoUnit
                        )
                        layout.fields
            in
            generateRecordCreate ctx orderedExprs layout monoType

        Mono.MonoRecordAccess record fieldName fieldType ->
            let
                recordType =
                    Mono.typeOf record

                layout =
                    Types.computeRecordLayout (getRecordFields recordType)

                fieldInfo =
                    case ListX.find (\fi -> fi.name == fieldName) layout.fields of
                        Just fi ->
                            fi

                        Nothing ->
                            crash ("Expr.generateExpr: MONO_001 record access of field " ++ fieldName ++ " not in the record's layout")
            in
            generateRecordAccess ctx record fieldInfo.index (Ops.projectionLayout ctx (\_ -> Types.recordSlotKinds layout)) fieldInfo.isUnboxed fieldType

        Mono.MonoRecordUpdate record namedUpdates _ ->
            let
                recordType =
                    Mono.typeOf record

                layout =
                    Types.computeRecordLayout (getRecordFields recordType)

                indexedUpdates =
                    List.filterMap
                        (\( name, updateExpr ) ->
                            ListX.find (\fi -> fi.name == name) layout.fields
                                |> Maybe.map (\fi -> ( fi.index, updateExpr ))
                        )
                        namedUpdates
            in
            generateRecordUpdate ctx record indexedUpdates layout

        Mono.MonoTupleCreate _ elements monoType ->
            case ctx.sretTailLayout of
                Just tailLayout ->
                    -- A tuple literal on the result spine is built as a value
                    -- aggregate, with no allocation. Its elements compile with
                    -- the flag cleared, but the returned ctx carries the flag
                    -- on, because the case leaf that yields this value reads
                    -- it to yield one value per slot.
                    let
                        res =
                            -- The slot types must match the layout exactly, not
                            -- just the arity; a tuple of another layout is built
                            -- boxed and converted by the leaf's coercion.
                            if
                                Types.tupleSlotTypes (Tuple.first (tupleLiteralLayout elements monoType))
                                    == Types.tupleSlotTypes tailLayout
                            then
                                generateTupleCreateValue { ctx | sretTailLayout = Nothing } elements monoType

                            else
                                generateTupleCreate { ctx | sretTailLayout = Nothing } elements monoType

                        resCtx =
                            res.ctx
                    in
                    { res | ctx = { resCtx | sretTailLayout = ctx.sretTailLayout } }

                Nothing ->
                    generateTupleCreate ctx elements monoType

        Mono.MonoUnit ->
            generateUnit ctx

        Mono.MonoAccessorValue _ fieldName _ ->
            crash ("MonoAccessorValue ." ++ fieldName ++ " should have been eliminated by ResolveAccessorValues")



-- ====== LITERAL GENERATION ======


{-| Generates a literal as one constant op. Bool, Int, Float and Char literals
are unboxed constants (`i1`, `i64`, `f64`, `i32`); a Char literal's source text
is decoded to its code point first. A String literal is an `!eco.value`: the
embedded empty-string constant for `""`, otherwise an `eco.string_literal`.
-}
generateLiteral : Ctx.Context -> Mono.Literal -> ExprResult
generateLiteral ctx lit =
    case lit of
        Mono.LBool value ->
            let
                ( var, ctx1 ) =
                    Ctx.freshVar ctx

                ( ctx2, op ) =
                    Ops.arithConstantBool ctx1 var value
            in
            { ops = [ op ]
            , resultVar = var
            , resultType = I1
            , ctx = ctx2
            }

        Mono.LInt value ->
            let
                ( var, ctx1 ) =
                    Ctx.freshVar ctx

                ( ctx2, op ) =
                    Ops.arithConstantInt ctx1 var value
            in
            { ops = [ op ]
            , resultVar = var
            , resultType = Types.ecoInt
            , ctx = ctx2
            }

        Mono.LFloat value ->
            let
                ( var, ctx1 ) =
                    Ctx.freshVar ctx

                ( ctx2, op ) =
                    Ops.arithConstantFloat ctx1 var value
            in
            { ops = [ op ]
            , resultVar = var
            , resultType = Types.ecoFloat
            , ctx = ctx2
            }

        Mono.LChar value ->
            let
                ( var, ctx1 ) =
                    Ctx.freshVar ctx

                codepoint : Int
                codepoint =
                    decodeCharLiteral value

                ( ctx2, op ) =
                    Ops.arithConstantChar ctx1 var codepoint
            in
            { ops = [ op ]
            , resultVar = var
            , resultType = Types.ecoChar
            , ctx = ctx2
            }

        Mono.LStr value ->
            let
                ( var, ctx1 ) =
                    Ctx.freshVar ctx

                ( ctx2, op ) =
                    if value == "" then
                        Ops.ecoConstantEmptyString ctx1 var

                    else
                        Ops.ecoStringLiteral ctx1 var value
            in
            { ops = [ op ]
            , resultVar = var
            , resultType = Types.ecoValue
            , ctx = ctx2
            }



-- ====== VARIABLE GENERATION ======


{-| Generates a reference to a constant thunk by emitting the thunk's `body` in
place of a call to it, coerced to the ABI type of `sig`'s return type, so that
the value is the one the call would have returned.

A constant thunk is a zero-argument global listed, with its body, in the
context's `arity0BySpec` table (`Ctx.ConstThunkRef`). Emitting the body lets
later passes fold the constant.

The body is generated in a fresh lexical scope: the variable mappings and the
other context fields that describe the caller's local names are emptied, so that
a name bound in the body cannot see or overwrite one of the caller's, and they
are restored afterwards. The rest of the context threads through.

-}
generateConstThunkRef : Ctx.Context -> Ctx.FuncSignature -> Mono.MonoExpr -> ExprResult
generateConstThunkRef ctx sig body =
    let
        scoped =
            { ctx
                | varMappings = Dict.empty
                , currentLetSiblings = Dict.empty
                , localEvaluatorParams = Dict.empty
                , splitAggParams = Dict.empty
                , decoderExprs = Dict.empty
                , fwdRefdLetNames = Set.empty
                , tailRecLetBody = Nothing
                , sretTailLayout = Nothing
            }

        r =
            generateExpr scoped body

        retTy =
            Types.monoTypeToAbi sig.returnType

        ( coerceOps, finalVar, ctxC ) =
            coerceResultToType r.ctx r.resultVar r.resultType retTy
    in
    { ops = r.ops ++ coerceOps
    , resultVar = finalVar
    , resultType = retTy
    , ctx =
        { ctxC
            | varMappings = ctx.varMappings
            , currentLetSiblings = ctx.currentLetSiblings
            , localEvaluatorParams = ctx.localEvaluatorParams
            , splitAggParams = ctx.splitAggParams
            , decoderExprs = ctx.decoderExprs
            , fwdRefdLetNames = ctx.fwdRefdLetNames
            , tailRecLetBody = ctx.tailRecLetBody
            , sretTailLayout = ctx.sretTailLayout
        }
    }


{-| Generates a reference to a global specialization as a value.

The arity comes from the specialization's signature, because `monoType` can be
a type variable even when the global is a function. A global with parameters
becomes an `eco.papCreate` with no captures. A global with none is looked up in
the context's `arity0BySpec` table, which can say that its value is the null word
of a nullable type, a null-cons word or the embedded `Nothing` constant, and it
then becomes that constant. The table can also give a constant thunk's body,
which is emitted in place (`generateConstThunkRef`). A global that is not in the
table is an `eco.call` with no arguments. The table changes only references made
here: the global's own function is still emitted.

-}
generateVarGlobal : Ctx.Context -> Mono.SpecId -> Mono.MonoType -> ExprResult
generateVarGlobal ctx specId monoType =
    let
        ( var, ctx1 ) =
            Ctx.freshVar ctx

        funcName : String
        funcName =
            specIdToFuncName ctx.registry specId

        sig : Ctx.FuncSignature
        sig =
            Ctx.signatureOf specId ctx

        arity : Int
        arity =
            List.length sig.paramTypes
    in
    if arity == 0 then
        case Kv.get specId ctx.arity0BySpec of
            Just (Ctx.NullWordRef nullWord) ->
                let
                    ( ctx2, constOp ) =
                        Ops.ecoNullWord ctx1 var nullWord
                in
                { ops = [ constOp ]
                , resultVar = var
                , resultType = Types.ecoValue
                , ctx = ctx2
                }

            Just (Ctx.NullConsRef nullConsTag) ->
                let
                    ( ctx2, constOp ) =
                        Ops.ecoConstantNullCons ctx1 var nullConsTag
                in
                { ops = [ constOp ]
                , resultVar = var
                , resultType = Types.ecoValue
                , ctx = ctx2
                }

            Just Ctx.ConstCtorRef ->
                let
                    ( ctx2, constOp ) =
                        Ops.ecoConstantNothing ctx1 var
                in
                { ops = [ constOp ]
                , resultVar = var
                , resultType = Types.ecoValue
                , ctx = ctx2
                }

            Just (Ctx.ConstThunkRef thunkBody) ->
                generateConstThunkRef ctx sig thunkBody

            Nothing ->
                -- Called, not wrapped: papCreate needs an
                -- arity above zero.
                let
                    resultMlirType =
                        Types.monoTypeToAbi sig.returnType

                    ( ctx2, callOp ) =
                        Ops.ecoCallNamed ctx1 var funcName [] resultMlirType
                in
                { ops = [ callOp ]
                , resultVar = var
                , resultType = resultMlirType
                , ctx = ctx2
                }

    else
        let
            -- _result_kind is the kind of the function's own return
            -- type, omitted when boxed.
            globalResultKind =
                Types.mlirTypeToKind (Types.monoTypeToAbi sig.returnType)

            globalResultKindAttr =
                if globalResultKind == 0 then
                    Dict.empty

                else
                    Dict.singleton "_result_kind" (IntAttr (Just I8) globalResultKind)

            attrs =
                Dict.union globalResultKindAttr
                    (Dict.fromList
                        [ ( "function", SymbolRefAttr funcName )
                        , ( "arity", IntAttr Nothing (Ops.assertStageArity arity) )
                        , ( "num_captured", IntAttr Nothing 0 )
                        ]
                    )

            ( ctx2, papOp ) =
                Ops.mlirOp ctx1 "eco.papCreate"
                    |> Ops.opBuilder.withResults [ ( var, Types.ecoValue ) ]
                    |> Ops.opBuilder.withAttrs attrs
                    |> Ops.opBuilder.build
        in
        { ops = [ papOp ]
        , resultVar = var
        , resultType = Types.ecoValue
        , ctx = ctx2
        }


{-| Generates a reference to a kernel value.

A kernel that `KernelIntrinsics.kernelFloatConstant` gives a value (such as
`pi`) becomes an `arith.constant`. Otherwise a function type (whose flattened arity
is at least one) becomes an `eco.papCreate` with no captures through
`instanceClosureResult`, naming the symbol `Context.registerKernelInstance`
chooses, and any other kernel is an `eco.call` with no arguments to the symbol
`<kernelPrefix>_Kernel_<home>_<name>`, typed by the ABI of `monoType`.

-}
generateVarKernel : Ctx.Context -> Name.Name -> Name.Name -> Name.Name -> Mono.MonoType -> ExprResult
generateVarKernel ctx kernelPrefix home name monoType =
    let
        ( var, ctx1 ) =
            Ctx.freshVar ctx

        kernelName : String
        kernelName =
            kernelPrefix ++ "_Kernel_" ++ home ++ "_" ++ name
    in
    case KernelIntrinsics.kernelFloatConstant home name of
        Just value ->
            let
                ( ctx2, floatOp ) =
                    Ops.arithConstantFloat ctx1 var value
            in
            { ops = [ floatOp ]
            , resultVar = var
            , resultType = Types.ecoFloat
            , ctx = ctx2
            }

        _ ->
            case monoType of
                Mono.MFunction _ _ _ ->
                    -- Kernels use total ABI arity (flattened), not stage arity
                    instanceClosureResult ctx1 var kernelPrefix home name monoType (Types.countTotalArity monoType)

                _ ->
                    let
                        resultMlirType =
                            Types.monoTypeToAbi monoType

                        ( ctx2, callOp ) =
                            Ops.ecoCallNamed ctx1 var kernelName [] resultMlirType
                    in
                    { ops = [ callOp ]
                    , resultVar = var
                    , resultType = resultMlirType
                    , ctx = ctx2
                    }


{-| Generates a kernel function used as a value: an `eco.papCreate` with no
captures and the given `arity`, defining `var`.

The kernel is registered with `Context.registerKernelInstance` under its
argument and result types, which chooses the symbol the closure names
(possibly with a type suffix, as `Compiler.GenerateMlir.KernelAbi` describes)
and makes sure the kernel is declared.

-}
instanceClosureResult : Ctx.Context -> String -> Name.Name -> Name.Name -> Name.Name -> Mono.MonoType -> Int -> ExprResult
instanceClosureResult ctx var kernelPrefix home name monoType arity =
    let
        ( argTypes, returnType ) =
            Mono.decomposeFunctionType monoType

        instanceKey : KernelAbi.KernelInstanceKey
        instanceKey =
            { prefix = kernelPrefix
            , home = home
            , name = name
            , argTypes = argTypes
            , resultType = returnType
            }

        ( instanceAbi, ctxWithKernel ) =
            Ctx.registerKernelInstance instanceKey ctx

        kernelResultKind =
            Types.mlirTypeToKind (Types.monoTypeToAbi returnType)

        kernelResultKindAttr =
            if kernelResultKind == 0 then
                Dict.empty

            else
                Dict.singleton "_result_kind" (IntAttr (Just I8) kernelResultKind)

        attrs =
            Dict.union kernelResultKindAttr
                (Dict.fromList
                    [ ( "function", SymbolRefAttr instanceAbi.symbolName )
                    , ( "arity", IntAttr Nothing (Ops.assertStageArity arity) )
                    , ( "num_captured", IntAttr Nothing 0 )
                    ]
                )

        ( ctx2, papOp ) =
            Ops.mlirOp ctxWithKernel "eco.papCreate"
                |> Ops.opBuilder.withResults [ ( var, Types.ecoValue ) ]
                |> Ops.opBuilder.withAttrs attrs
                |> Ops.opBuilder.build
    in
    { ops = [ papOp ]
    , resultVar = var
    , resultType = Types.ecoValue
    , ctx = ctx2
    }



-- ====== LIST GENERATION ======


{-| Generates a list literal. `[]` is the embedded Nil constant. A longer list
is built from the last element forwards, one `eco.construct.list` per element
onto the Nil constant.

The head slot follows the static layout of the element type, as the slots of
tuples and records do. An Int, Float or Char element is coerced to its ABI type
and stored unboxed, which unboxes an element expression that yields
`!eco.value`, and any other element is boxed first. So the kind of a head slot
does not depend on the element's SSA type. The list's type is registered in the
type table either way.

-}
generateList : Ctx.Context -> List Mono.MonoExpr -> Mono.MonoType -> ExprResult
generateList ctx items listType =
    let
        ( _, ctxWithType ) =
            Ctx.getOrCreateTypeIdForMonoType listType ctx
    in
    case items of
        [] ->
            let
                ( var, ctx1 ) =
                    Ctx.freshVar ctxWithType

                ( ctx2, nilOp ) =
                    Ops.ecoConstantNil ctx1 var
            in
            { ops = [ nilOp ]
            , resultVar = var
            , resultType = Types.ecoValue
            , ctx = ctx2
            }

        _ ->
            let
                ( nilVar, ctx1 ) =
                    Ctx.freshVar ctxWithType

                ( ctx2, nilOp ) =
                    Ops.ecoConstantNil ctx1 nilVar

                -- The head slot's type in the static layout: i64, f64 or i32
                -- for an Int, Float or Char element, else !eco.value.
                headSlotType : MlirType
                headSlotType =
                    case listType of
                        Mono.MList elemType ->
                            Types.monoTypeToAbi (Hash.value elemType)

                        _ ->
                            Types.ecoValue

                ( consOpsReversed, finalVar, finalCtx ) =
                    List.foldr
                        (\item ( accOps, tailVar, accCtx ) ->
                            let
                                result : ExprResult
                                result =
                                    generateExpr accCtx item
                            in
                            if Types.isUnboxable headSlotType then
                                let
                                    ( coerceOps, headVar, ctx3 ) =
                                        coerceResultToType result.ctx result.resultVar result.resultType headSlotType

                                    ( consVar, ctx4 ) =
                                        Ctx.freshVar ctx3

                                    ( ctx5, consOp ) =
                                        Ops.ecoConstructList ctx4 consVar ( headVar, headSlotType ) ( tailVar, Types.ecoValue ) True
                                in
                                ( consOp :: List.reverse coerceOps ++ List.reverse result.ops ++ accOps, consVar, ctx5 )

                            else
                                let
                                    ( boxOps, boxedVar, ctx3 ) =
                                        boxToEcoValue result.ctx result.resultVar result.resultType

                                    ( consVar, ctx4 ) =
                                        Ctx.freshVar ctx3

                                    ( ctx5, consOp ) =
                                        Ops.ecoConstructList ctx4 consVar ( boxedVar, Types.ecoValue ) ( tailVar, Types.ecoValue ) False
                                in
                                ( consOp :: List.reverse boxOps ++ List.reverse result.ops ++ accOps, consVar, ctx5 )
                        )
                        ( [], nilVar, ctx2 )
                        items
            in
            { ops = nilOp :: List.reverse consOpsReversed
            , resultVar = finalVar
            , resultType = Types.ecoValue
            , ctx = finalCtx
            }



-- ====== CLOSURE GENERATION ======


{-| Generates a closure value and queues its body, as a `PendingLambda`, to be
emitted as a function of its own.

The captures are generated first, and a Bool capture is boxed
(`boxArgsForClosureBoundary`); other captures keep their SSA type. With no
captures and no parameters the closure is a thunk and is called at once, with
an `eco.call`. Otherwise the value is an `eco.papCreate` whose `arity` counts
captures plus parameters. Without captures its `function` is the lambda's own
name; with captures both `function` and `_fast_evaluator` name the lambda's
`$cap` clone, which takes the captures then the parameters.

The queued lambda sees the enclosing let's sibling placeholders, so that
mutually recursive local closures can name each other; it does not see any
other outer variable, which must be captured explicitly.

-}
generateClosure : Ctx.Context -> Mono.ClosureInfo -> Mono.MonoExpr -> Mono.MonoType -> ExprResult
generateClosure ctx closureInfo body monoType =
    let
        ( captureOpsReversed, captureVarsWithTypesReversed, ctx1 ) =
            List.foldl
                (\( _, expr, _ ) ( accOps, accVars, accCtx ) ->
                    let
                        result : ExprResult
                        result =
                            generateExpr accCtx expr
                    in
                    ( List.reverse result.ops ++ accOps
                    , ( result.resultVar, result.resultType ) :: accVars
                    , result.ctx
                    )
                )
                ( [], [], ctx )
                closureInfo.captures

        captureOps =
            List.reverse captureOpsReversed

        captureVarsWithTypes =
            List.reverse captureVarsWithTypesReversed

        ( boxOps, boxedCaptureVarsWithTypes, ctx1a ) =
            boxArgsForClosureBoundary ctx1 captureVarsWithTypes

        captureVarNames : List String
        captureVarNames =
            List.map Tuple.first boxedCaptureVarsWithTypes

        captureTypesList : List MlirType
        captureTypesList =
            List.map Tuple.second boxedCaptureVarsWithTypes

        ( resultVar, ctx2 ) =
            Ctx.freshVar ctx1a

        numCaptured : Int
        numCaptured =
            List.length closureInfo.captures

        arity : Int
        arity =
            numCaptured + List.length closureInfo.params

        captureTypes : List ( Name.Name, Mono.MonoType )
        captureTypes =
            List.map (\( name, expr, _ ) -> ( name, Mono.typeOf expr )) closureInfo.captures

        baseSiblings : Dict.Dict String Ctx.VarInfo
        baseSiblings =
            ctx.currentLetSiblings

        pendingLambda : Ctx.PendingLambda
        pendingLambda =
            { name = lambdaSymbolOf ctx closureInfo.lambdaId
            , captures = captureTypes
            , params = closureInfo.params
            , body = body
            , returnType = Mono.typeOf body
            , siblingMappings = baseSiblings
            , tailRecSelf = Nothing
            }
    in
    if arity == 0 then
        -- Called, not wrapped: papCreate needs an arity above zero.
        let
            ctx3 : Ctx.Context
            ctx3 =
                { ctx2 | pendingLambdas = pendingLambda :: ctx2.pendingLambdas }

            closureResultType =
                Types.monoTypeToAbi monoType

            ( ctx4, callOp ) =
                Ops.ecoCallNamed ctx3 resultVar (lambdaSymbolOf ctx closureInfo.lambdaId) [] closureResultType
        in
        { ops = captureOps ++ boxOps ++ [ callOp ]
        , resultVar = resultVar
        , resultType = closureResultType
        , ctx = ctx4
        }

    else
        let
            hasCaptures =
                not (List.isEmpty closureInfo.captures)

            baseFuncName =
                lambdaSymbolOf ctx closureInfo.lambdaId

            functionName =
                if hasCaptures then
                    baseFuncName ++ "$cap"

                else
                    baseFuncName

            operandTypesAttr =
                if List.isEmpty captureVarNames then
                    Dict.empty

                else
                    Dict.singleton "_operand_types"
                        (ArrayAttr Nothing (List.map TypeAttr captureTypesList))

            fastEvaluatorAttr =
                if hasCaptures then
                    Dict.singleton "_fast_evaluator" (SymbolRefAttr (baseFuncName ++ "$cap"))

                else
                    Dict.empty

            closureKindAttr =
                case closureInfo.closureKind of
                    Just (Mono.Known (Mono.ClosureKindId kindId)) ->
                        Dict.singleton "_closure_kind" (IntAttr Nothing kindId)

                    Nothing ->
                        Dict.empty

            -- _result_kind is the slot kind of the body's ABI type (0 boxed,
            -- 1 Int, 2 Float, 3 Char), omitted when 0. A body that returns a
            -- further stage returns a function, which is boxed.
            bodyResultKind =
                Types.mlirTypeToKind (Types.monoTypeToAbi (Mono.typeOf body))

            resultKindAttr =
                if bodyResultKind == 0 then
                    Dict.empty

                else
                    Dict.singleton "_result_kind" (IntAttr (Just I8) bodyResultKind)

            papAttrs =
                Dict.union resultKindAttr
                    (Dict.union closureKindAttr
                        (Dict.union fastEvaluatorAttr
                            (Dict.union operandTypesAttr
                                (Dict.fromList
                                    [ ( "function", SymbolRefAttr functionName )
                                    , ( "arity", IntAttr Nothing (Ops.assertStageArity arity) )
                                    , ( "num_captured", IntAttr Nothing numCaptured )
                                    ]
                                    |> Ops.withSlotKinds captureTypesList
                                )
                            )
                        )
                    )

            ( ctx3, papOp ) =
                Ops.mlirOp ctx2 "eco.papCreate"
                    |> Ops.opBuilder.withOperands captureVarNames
                    |> Ops.opBuilder.withResults [ ( resultVar, Types.ecoValue ) ]
                    |> Ops.opBuilder.withAttrs papAttrs
                    |> Ops.opBuilder.build

            ctx4 : Ctx.Context
            ctx4 =
                { ctx3 | pendingLambdas = pendingLambda :: ctx3.pendingLambdas }
        in
        { ops = captureOps ++ boxOps ++ [ papOp ]
        , resultVar = resultVar
        , resultType = Types.ecoValue
        , ctx = ctx4
        }


{-| Returns the MLIR function name of an anonymous lambda: its stable symbol
(`StableNames.lambdaSymbols`) when `Ctx.lambdaSymbols` has one, and otherwise its legacy
symbol `<home>_lambda_<uid>` (`StableNames.legacyLambdaSymbol`).

The uid in a legacy symbol comes from a counter that runs over the whole
program, so with `names.stable` on a lambda missing from the table crashes the
compiler. Two cases keep the legacy symbol even then: a negative uid, which is
that of a closure code generation makes itself, and an empty table, as for a graph
with no closures.

-}
lambdaSymbolOf : Ctx.Context -> Mono.LambdaId -> String
lambdaSymbolOf ctx ((Mono.AnonymousLambda _ uid) as lambdaId) =
    case Dict.get uid ctx.lambdaSymbols of
        Just sym ->
            sym

        Nothing ->
            if ctx.ecoConfig.names.stable && uid >= 0 && not (Dict.isEmpty ctx.lambdaSymbols) then
                crash ("stable names: closure " ++ StableNames.legacyLambdaSymbol lambdaId ++ " has no stable symbol (legacyLambdaSymbols, NAME_001)")

            else
                StableNames.legacyLambdaSymbol lambdaId



-- ====== CALL GENERATION ======


{-| Boxes `var`, whose SSA type is `mlirTy`, to an `!eco.value`. A value that
is already one is returned with no ops; a value aggregate is put on the heap
with `eco.to_heap`; anything else is wrapped with `eco.box`.
-}
boxToEcoValue : Ctx.Context -> String -> MlirType -> ( List MlirOp, String, Ctx.Context )
boxToEcoValue ctx var mlirTy =
    if Types.isEcoValueType mlirTy then
        ( [], var, ctx )

    else if Types.isAggValueType mlirTy then
        let
            ( heapVar, ctx1 ) =
                Ctx.freshVar ctx

            ( ctx2, toHeapOp ) =
                Ops.ecoToHeap ctx1 heapVar ( var, mlirTy )
        in
        ( [ toHeapOp ], heapVar, ctx2 )

    else
        let
            ( boxedVar, ctx1 ) =
                Ctx.freshVar ctx

            attrs =
                Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr mlirTy ])

            ( ctx2, boxOp ) =
                Ops.mlirOp ctx1 "eco.box"
                    |> Ops.opBuilder.withOperands [ var ]
                    |> Ops.opBuilder.withResults [ ( boxedVar, Types.ecoValue ) ]
                    |> Ops.opBuilder.withAttrs attrs
                    |> Ops.opBuilder.build
        in
        ( [ boxOp ], boxedVar, ctx2 )


{-| Returns `intrinsic` if it may be emitted at this call, or `Nothing` to
make the call an ordinary kernel call. `KernelIntrinsics.kernelIntrinsicOn`
decides what op a call could become; this decides whether to use it, given the
configuration and the SSA types of the operands.

An operation that compiles to a span sequence (`spanIntrinsic`) is refused
while `spanIntrinsics` is off. Some intrinsics have a flag of their own:
`stringLengthOp` for `StringLength`, `appendSplit` for `AppendString` and
`AppendList`, `stringOrderIntrinsic` for `StringOrderCompare`, `valueEq` for
`ValueEq`, and `list.consIntrinsic` for `ConstructList`.

`ValueEq`, `StringEq` and `CompositeCompare` need both operands to be an
`!eco.value` already, because the intrinsic path can unbox but not box, and an
operand may arrive as a value aggregate. `ConstructList` admits a primitive head
slot only when the head's SSA type is `!eco.value` or the slot's own type, so
that a mismatched primitive is never written under the wrong head kind; a boxed
head slot needs only the flag. An operation named in neither paragraph is
admitted once it passes the span test.

-}
gateIntrinsic : Ctx.Context -> KernelIntrinsics.Intrinsic ( String, MlirType ) -> Maybe (KernelIntrinsics.Intrinsic ( String, MlirType ))
gateIntrinsic ctx intrinsic =
    let
        admitIf : Bool -> Maybe (KernelIntrinsics.Intrinsic ( String, MlirType ))
        admitIf ok =
            if ok then
                Just intrinsic

            else
                Nothing
    in
    case intrinsic of
        KernelIntrinsics.ConstructList { headMlirType } ( _, headSsaTy ) _ ->
            admitIf
                (ctx.ecoConfig.list.consIntrinsic
                    && (Types.isEcoValueType headMlirType
                            || Types.isEcoValueType headSsaTy
                            || (headSsaTy == headMlirType)
                       )
                )

        KernelIntrinsics.Operation operation ->
            if not ctx.ecoConfig.spanIntrinsics && spanIntrinsic operation then
                Nothing

            else
                case operation of
                    KernelIntrinsics.StringLength _ ->
                        admitIf ctx.ecoConfig.stringLengthOp

                    KernelIntrinsics.AppendString _ _ ->
                        admitIf ctx.ecoConfig.appendSplit

                    KernelIntrinsics.AppendList _ _ _ ->
                        admitIf ctx.ecoConfig.appendSplit

                    KernelIntrinsics.StringOrderCompare _ _ _ ->
                        admitIf ctx.ecoConfig.stringOrderIntrinsic

                    KernelIntrinsics.ValueEq _ ( _, lhsTy ) ( _, rhsTy ) ->
                        admitIf (ctx.ecoConfig.valueEq && Types.isEcoValueType lhsTy && Types.isEcoValueType rhsTy)

                    KernelIntrinsics.StringEq _ ( _, lhsTy ) ( _, rhsTy ) ->
                        admitIf (Types.isEcoValueType lhsTy && Types.isEcoValueType rhsTy)

                    KernelIntrinsics.CompositeCompare _ ( _, lhsTy ) ( _, rhsTy ) ->
                        admitIf (Types.isEcoValueType lhsTy && Types.isEcoValueType rhsTy)

                    _ ->
                        Just intrinsic


{-| Tells whether `operation` compiles to a span sequence
(`Compiler.GenerateMlir.ArraySpan`, `StringSpan`, `ParserSpan`), and so is
admitted only under `spanIntrinsics`. `StringLength`, a single
`eco.span.length` of a String, is left to `stringLengthOp`, and `AppendString`,
which without spans is one `eco.string.append`, to `appendSplit`.
-}
spanIntrinsic : KernelIntrinsics.Operation a -> Bool
spanIntrinsic operation =
    case operation of
        KernelIntrinsics.ArrayGet _ _ _ ->
            True

        KernelIntrinsics.ArraySet _ _ _ _ ->
            True

        KernelIntrinsics.ArrayLength _ ->
            True

        KernelIntrinsics.ArraySingleton _ _ ->
            True

        KernelIntrinsics.ArrayPush _ _ _ ->
            True

        KernelIntrinsics.ArraySlice _ _ _ _ ->
            True

        KernelIntrinsics.ArrayAppendN _ _ _ _ ->
            True

        KernelIntrinsics.StringSlice _ _ _ ->
            True

        KernelIntrinsics.StringReverse _ ->
            True

        KernelIntrinsics.StringAffix _ _ _ ->
            True

        KernelIntrinsics.StringCase _ _ ->
            True

        KernelIntrinsics.StringToInt _ ->
            True

        KernelIntrinsics.StringCons _ _ ->
            True

        KernelIntrinsics.ParserIsAsciiCode _ _ _ ->
            True

        KernelIntrinsics.ParserChompBase10 _ _ ->
            True

        KernelIntrinsics.ParserConsumeBase _ _ _ ->
            True

        KernelIntrinsics.ParserConsumeBase16 _ _ ->
            True

        KernelIntrinsics.ParserIsSubString _ _ _ _ _ ->
            True

        _ ->
            False


{-| Returns the kernel home whose intrinsics a call of an elm/core global of
module `moduleName` may use. `Elm.JsArray`'s definitions are aliases of the
`JsArray` kernel (`Elm.JsArray.unsafeGet = Elm.Kernel.JsArray.unsafeGet`), so a
call of one is matched as a call of the kernel, with the call's own argument and
result types: `Array.get` on an `Array Int` becomes an inline `eco.span.load`
(`Compiler.GenerateMlir.ArraySpan`). Every other module is its own home.
-}
coreIntrinsicHome : String -> String
coreIntrinsicHome moduleName =
    if moduleName == "Elm.JsArray" then
        "JsArray"

    else
        moduleName


{-| Returns the intrinsic a call of kernel function `name` from kernel module
`home` is emitted as, or `Nothing` when it is an ordinary call: the one
`KernelIntrinsics.kernelIntrinsicOn` chooses for the arguments, of monomorphic
types `argTypes`, generated as `argsWithTypes`, when `gateIntrinsic` admits it.
-}
admittedIntrinsic : Ctx.Context -> Name.Name -> Name.Name -> List Mono.MonoType -> List ( String, MlirType ) -> Mono.MonoType -> Maybe (KernelIntrinsics.Intrinsic ( String, MlirType ))
admittedIntrinsic ctx home name argTypes argsWithTypes resultType =
    KernelIntrinsics.kernelIntrinsicOn home name (List.map2 Tuple.pair argsWithTypes argTypes) resultType
        |> Maybe.andThen (gateIntrinsic ctx)


{-| Generates an admitted intrinsic, after `argOps`, the operations that
generated its operands.

For `ConstructList` the tail is boxed, and the head is boxed into a boxed slot
or unboxed into a primitive one, before the `eco.construct.list`. An
`Operation`'s operands are converted by `Intrinsics.unboxOperands`, which only
unboxes, and its operations come from `Intrinsics.generateOperationOps`.
`argTypes` are the Mono types of the call's arguments; a `ValueEq` records the
first one on its `eco.value.eq` under `valueEqTypes` (`Intrinsics.withValueEqType`).

-}
generateIntrinsic : Ctx.Context -> List MlirOp -> List Mono.MonoType -> KernelIntrinsics.Intrinsic ( String, MlirType ) -> ExprResult
generateIntrinsic ctx argOps argTypes intrinsic =
    case intrinsic of
        KernelIntrinsics.ConstructList { headMlirType } ( headVar, headSsaTy ) ( tailVar, tailSsaTy ) ->
            let
                ( headOps, headVar1, ctxH ) =
                    if Types.isEcoValueType headMlirType then
                        boxToEcoValue ctx headVar headSsaTy

                    else if Types.isEcoValueType headSsaTy then
                        Intrinsics.unboxToType ctx headVar headMlirType

                    else
                        ( [], headVar, ctx )

                ( tailOps, tailVar1, ctxT ) =
                    boxToEcoValue ctxH tailVar tailSsaTy

                ( resVar, ctx2 ) =
                    Ctx.freshVar ctxT

                ( ctx3, consOp ) =
                    Ops.ecoConstructList ctx2
                        resVar
                        ( headVar1, headMlirType )
                        ( tailVar1, Types.ecoValue )
                        (Types.isUnboxable headMlirType)
            in
            { ops = argOps ++ headOps ++ tailOps ++ [ consOp ]
            , resultVar = resVar
            , resultType = Types.ecoValue
            , ctx = ctx3
            }

        KernelIntrinsics.Operation operation ->
            let
                ( unboxOps, operands, ctx1 ) =
                    Intrinsics.unboxOperands ctx operation

                ( resVar, ctx2 ) =
                    Ctx.freshVar ctx1

                ( ctx3, operationOps ) =
                    Intrinsics.generateOperationOps ctx2 operands resVar

                ( ctx4, typedOps ) =
                    case ( operation, argTypes ) of
                        ( KernelIntrinsics.ValueEq _ _ _, operandType :: _ ) ->
                            Intrinsics.withValueEqType operandType ctx3 operationOps

                        _ ->
                            ( ctx3, operationOps )
            in
            { ops = argOps ++ unboxOps ++ typedOps
            , resultVar = resVar
            , resultType = Intrinsics.operationResultMlirType operation
            , ctx = ctx4
            }


{-| Converts each argument to the ABI type of the matching entry of
`expectedTypes`, judging by the argument's SSA type: where `!eco.value` is
expected the argument is converted to it (`boxToEcoValue`), and an `!eco.value`
is unboxed where a primitive is expected.
One primitive against another, such as `i64` against `f64`, is passed through unchanged.
Arguments beyond the length of `expectedTypes` are dropped.
-}
boxToMatchSignatureTyped :
    Ctx.Context
    -> List ( String, MlirType )
    -> List Mono.MonoType
    -> ( List MlirOp, List ( String, MlirType ), Ctx.Context )
boxToMatchSignatureTyped ctx actualArgs expectedTypes =
    let
        helper :
            ( ( String, MlirType ), Mono.MonoType )
            -> ( List MlirOp, List ( String, MlirType ), Ctx.Context )
            -> ( List MlirOp, List ( String, MlirType ), Ctx.Context )
        helper ( arg, expectedTy ) ( opsAcc, pairsAcc, ctxAcc ) =
            let
                ( argOps, pair, ctx1 ) =
                    boxArgToAbi ctxAcc arg expectedTy
            in
            ( List.reverse argOps ++ opsAcc, pair :: pairsAcc, ctx1 )

        ( opsReversed, pairsReversed, ctxFinal ) =
            List.foldl helper ( [], [], ctx ) (List.map2 Tuple.pair actualArgs expectedTypes)
    in
    ( List.reverse opsReversed, List.reverse pairsReversed, ctxFinal )


{-| Converts one argument to the ABI type of `expectedTy`, as
`boxToMatchSignatureTyped` does for each of its arguments.
-}
boxArgToAbi : Ctx.Context -> ( String, MlirType ) -> Mono.MonoType -> ( List MlirOp, ( String, MlirType ), Ctx.Context )
boxArgToAbi ctx ( var, actualTy ) expectedTy =
    let
        expectedMlirTy =
            Types.monoTypeToAbi expectedTy
    in
    if expectedMlirTy == actualTy then
        ( [], ( var, actualTy ), ctx )

    else if Types.isEcoValueType expectedMlirTy && not (Types.isEcoValueType actualTy) then
        let
            ( boxOps, boxedVar, ctx1 ) =
                boxToEcoValue ctx var actualTy
        in
        ( boxOps, ( boxedVar, Types.ecoValue ), ctx1 )

    else if not (Types.isEcoValueType expectedMlirTy) && Types.isEcoValueType actualTy then
        let
            ( unboxOps, unboxedVar, ctx1 ) =
                Intrinsics.unboxToType ctx var expectedMlirTy
        in
        ( unboxOps, ( unboxedVar, expectedMlirTy ), ctx1 )

    else
        ( [], ( var, actualTy ), ctx )


{-| Converts `var` from its SSA type `actualTy` to `expectedTy`, returning the
ops and the converted value.

Equal types need nothing. A primitive is converted to `!eco.value` with
`eco.box`, and a value aggregate with `eco.to_heap`, which puts it on the heap.
An `!eco.value` is converted to a value aggregate with
`eco.from_heap`, and to a primitive by unboxing. Any other pair, such as `i64`
to `f64` or one aggregate type to another, crashes the compiler, because such a
mismatch should have been resolved before code generation.

-}
coerceResultToType : Ctx.Context -> String -> MlirType -> MlirType -> ( List MlirOp, String, Ctx.Context )
coerceResultToType ctx var actualTy expectedTy =
    if actualTy == expectedTy then
        ( [], var, ctx )

    else if Types.isEcoValueType expectedTy && not (Types.isEcoValueType actualTy) then
        boxToEcoValue ctx var actualTy

    else if Types.isAggValueType expectedTy && Types.isEcoValueType actualTy then
        let
            ( aggVar, ctx1 ) =
                Ctx.freshVar ctx

            ( ctx2, fromHeapOp ) =
                Ops.ecoFromHeap ctx1 aggVar expectedTy var
        in
        ( [ fromHeapOp ], aggVar, ctx2 )

    else if not (Types.isEcoValueType expectedTy) && Types.isEcoValueType actualTy then
        Intrinsics.unboxToType ctx var expectedTy

    else
        crash <|
            "coerceResultToType: cannot coerce "
                ++ Types.mlirTypeToString actualTy
                ++ " to "
                ++ Types.mlirTypeToString expectedTy
                ++ " for variable "
                ++ var


{-| Generates a call, choosing the kind of op from the `CallInfo` the optimizer
attached to it rather than from the callee's type. A call through a closure
value is coerced to the ABI type of `resultType`; a direct call to a global or
kernel has the result type of what it calls (see
`generateSaturatedCallPlain`). A coercion kernel applied to its closure alone
is not a call at all: its value is the closure (`generateCoercionKernelCall`).

A _fast-dispatch stamp_ is the optimizer's finding that the callee value can
only be one particular closure (`fastEvaluator` with its `captureAbi`). Only
`CallGenericApply`, `CallSegmentationUnknown` and
`CallDirectKnownSegmentation` consult it, except a single-stage saturated
`CallDirectKnownSegmentation` whose callee is a global or kernel reference;
`CallDirectFlat` never does. When such a call carries one and supplies
exactly the closure's next stage of arguments, it becomes a fast dispatch
(`generateFastDispatchCall`) that calls that closure's code directly; when it
supplies more, the first stage can be a fast dispatch and the rest applied
generically (`generateStagedFastDispatchCall`). Without a usable stamp:

  - `CallGenericApply` becomes a generic `eco.papExtend`
    (`generateGenericApply`), which can be split in two when the callee's lambda
    set says its first stage takes fewer arguments than the call passes
    (`hintedGenericCall`).
  - `CallSegmentationUnknown` becomes an `eco.papExtend` without
    `remaining_arity` whose arguments are boxed to what the callee's evaluator
    takes, if that is known (`generateUnknownSegmentationCall`), and is
    split like `CallGenericApply`. With no arguments it is just the callee's
    value, which need not be a closure.
  - `CallDirectFlat` is a saturated call (`generateSaturatedCall`), or a
    partial application when `resultType` is a function. `Debug.log`,
    `Debug.todo` and `Crash.crash` are saturated with the arguments they take,
    even at a function type.
  - `CallDirectKnownSegmentation` is a saturated call when it saturates one
    stage, and a stage-by-stage application otherwise. A saturated call whose
    callee is a global or kernel reference never consults the stamp, because
    a direct `eco.call` to it is cheaper than any closure dispatch.

-}
generateCall : Ctx.Context -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Mono.CallInfo -> ExprResult
generateCall ctx func args resultType callInfo =
    case coercionKernelClosure func args of
        Just closure ->
            generateCoercionKernelCall ctx closure resultType

        Nothing ->
            generateCallByKind ctx func args resultType callInfo


{-| Returns the closure argument when the call is a coercion kernel
(`Compiler.IR.Kernel.Abi.coercionKernels`) applied to it alone, as in
`Elm.Kernel.HtmlAsJson.taggerFunction tagger`, and `Nothing` for any other call.
-}
coercionKernelClosure : Mono.MonoExpr -> List Mono.MonoExpr -> Maybe Mono.MonoExpr
coercionKernelClosure func args =
    case ( func, args ) of
        ( Mono.MonoVarKernel _ _ home name _, [ closure ] ) ->
            if KernelAbiTable.isCoercionKernel home name then
                Just closure

            else
                Nothing

        _ ->
            Nothing


{-| Generates a coercion kernel applied to its closure alone as that closure's
value, with no kernel call and no partial application. The argument already is
the Elm closure the call stands for, so only its Elm type changes (`Tagger` to
`a -> msg`). In SSA both are `!eco.value`, and the value is coerced to the ABI of
`resultType` in case the argument's generated type differs.
-}
generateCoercionKernelCall : Ctx.Context -> Mono.MonoExpr -> Mono.MonoType -> ExprResult
generateCoercionKernelCall ctx closure resultType =
    let
        res =
            generateExpr ctx closure

        expectedType =
            Types.monoTypeToAbi resultType

        ( coerceOps, finalVar, finalCtx ) =
            coerceResultToType res.ctx res.resultVar res.resultType expectedType
    in
    { ops = res.ops ++ coerceOps
    , resultVar = finalVar
    , resultType = expectedType
    , ctx = finalCtx
    }


{-| Generates a call that is not a coercion kernel's, by the call's kind, as
`generateCall` describes.
-}
generateCallByKind : Ctx.Context -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Mono.CallInfo -> ExprResult
generateCallByKind ctx func args resultType callInfo =
    case callInfo.callKind of
        Mono.CallGenericApply ->
            case fastDispatchStamp callInfo args of
                Just ( fastLambdaId, fastAbi, papPrefix ) ->
                    generateFastDispatchCall ctx func args resultType fastLambdaId fastAbi papPrefix

                Nothing ->
                    case fastDispatchStampStaged callInfo args of
                        Just ( fastLambdaId, fastAbi ) ->
                            generateStagedFastDispatchCall ctx func args resultType fastLambdaId fastAbi

                        Nothing ->
                            generateGenericApplyCoerced ctx callInfo.setArity func args resultType

        Mono.CallSegmentationUnknown ->
            case fastDispatchStamp callInfo args of
                Just ( fastLambdaId, fastAbi, papPrefix ) ->
                    generateFastDispatchCall ctx func args resultType fastLambdaId fastAbi papPrefix

                Nothing ->
                    case fastDispatchStampStaged callInfo args of
                        Just ( fastLambdaId, fastAbi ) ->
                            generateStagedFastDispatchCall ctx func args resultType fastLambdaId fastAbi

                        Nothing ->
                            -- A call with no arguments applies nothing: its value
                            -- is the callee's, which may not be a closure (an i1
                            -- Bool, say), so no papExtend is emitted.
                            let
                                unkRes =
                                    if List.isEmpty args then
                                        generateExpr ctx func

                                    else
                                        hintedGenericCall SegUnknownArm ctx callInfo.setArity func args resultType

                                expectedType =
                                    Types.monoTypeToAbi resultType

                                ( coerceOps, finalVar, finalCtx ) =
                                    coerceResultToType unkRes.ctx
                                        unkRes.resultVar
                                        unkRes.resultType
                                        expectedType
                            in
                            { ops = unkRes.ops ++ coerceOps
                            , resultVar = finalVar
                            , resultType = expectedType
                            , ctx = finalCtx
                            }

        Mono.CallDirectFlat ->
            if Types.isFunctionType resultType && not (isDebugLogCall func args) then
                generateClosureApplication ctx DirectFlat func args resultType callInfo

            else
                generateSaturatedCall ctx DirectFlat func args resultType callInfo

        Mono.CallDirectKnownSegmentation ->
            if callInfo.isSingleStageSaturated then
                -- A global or kernel callee may carry a stamp too, but it is
                -- called directly with eco.call, which beats any papExtend;
                -- only a closure value consults the stamp.
                case func of
                    Mono.MonoVarGlobal _ _ _ ->
                        generateSaturatedCall ctx DirectKnownSegmentation func args resultType callInfo

                    Mono.MonoVarKernel _ _ _ _ _ ->
                        generateSaturatedCall ctx DirectKnownSegmentation func args resultType callInfo

                    _ ->
                        case fastDispatchStamp callInfo args of
                            Just ( fastLambdaId, fastAbi, papPrefix ) ->
                                generateFastDispatchCall ctx func args resultType fastLambdaId fastAbi papPrefix

                            Nothing ->
                                generateSaturatedCall ctx DirectKnownSegmentation func args resultType callInfo

            else
                case fastDispatchStamp callInfo args of
                    Just ( fastLambdaId, fastAbi, papPrefix ) ->
                        generateFastDispatchCall ctx func args resultType fastLambdaId fastAbi papPrefix

                    Nothing ->
                        case fastDispatchStampStaged callInfo args of
                            Just ( fastLambdaId, fastAbi ) ->
                                generateStagedFastDispatchCall ctx func args resultType fastLambdaId fastAbi

                            Nothing ->
                                generateClosureApplication ctx DirectKnownSegmentation func args resultType callInfo


{-| Returns the `_gencall_reason` attribute recording why a papExtend is
generic, or nothing when the configuration's `mono.stagingReport` census flag
is off.

The reasons written in this module are 1 to 6 for the shape of the callee
(`gencallCalleeReason`), 7 for a batch after the first in a stage-by-stage
application, 9 for the arguments beyond the first stage of a stamped call, and
11 for the arguments beyond a hinted first stage (`generateHintedSplitCall`).
The pass `EcoPAPSimplify` can write 10 on an extend it fuses from two that carry no reason.

-}
gencallReasonAttr : Ctx.Context -> Int -> List ( String, MlirAttr )
gencallReasonAttr ctx reason =
    if ctx.ecoConfig.mono.stagingReport then
        [ ( "_gencall_reason", IntAttr Nothing reason ) ]

    else
        []


{-| Returns the `_gencall_reason` number for a callee's shape: 1 a local
variable, 2 a call result, 3 a record field, 4 a case or if, 5 a global, and 6
anything else.
-}
gencallCalleeReason : Mono.MonoExpr -> Int
gencallCalleeReason func =
    case func of
        Mono.MonoVarLocal _ _ ->
            1

        Mono.MonoCall _ _ _ _ _ ->
            2

        Mono.MonoRecordAccess _ _ _ ->
            3

        Mono.MonoCase _ _ _ _ _ ->
            4

        Mono.MonoIf _ _ _ ->
            4

        Mono.MonoVarGlobal _ _ _ ->
            5

        _ ->
            6


{-| Generates `func` as the callee of an application: a closure value.

A call of a kernel whose variant is chosen by the type of its result
(`Crash.crash`, `Debug.todo`, `Dynamic.unsafeValue`) is generated with a boxed
result. Here its result is applied to more arguments, so it is a function,
whatever result type the call node records, and a variant with a primitive
result would give `eco.papExtend` a primitive callee.

-}
generateCallee : Ctx.Context -> Mono.MonoExpr -> ExprResult
generateCallee ctx func =
    case func of
        Mono.MonoCall region ((Mono.MonoVarKernel _ _ home name _) as kernel) kernelArgs resultType callInfo ->
            if KernelAbi.selectsByResult home name && Types.isUnboxable (Types.monoTypeToAbi resultType) then
                generateExpr ctx (Mono.MonoCall region kernel kernelArgs (Mono.MVar TypeIds.boxedMVarId Mono.CEcoValue) callInfo)

            else
                generateExpr ctx func

        _ ->
            generateExpr ctx func


{-| Returns whether a call is `Debug.todo msg` or `Eco.Crash.crash msg` with its
one argument, kernels that crash when called. At a function type the
kernel's flattened type has more parameters than the one it takes
(`Debug.todo "fn" : Int -> Int`), so the call is generated as saturated and not
as a partial application, which would crash only when applied: Elm crashes when
the expression is evaluated.
-}
isResultOnlyKernelCall : Mono.MonoExpr -> List Mono.MonoExpr -> Bool
isResultOnlyKernelCall func args =
    case ( func, args ) of
        ( Mono.MonoVarKernel _ _ "Debug" "todo" _, [ _ ] ) ->
            True

        ( Mono.MonoVarKernel _ _ "Crash" "crash" _, [ _ ] ) ->
            True

        _ ->
            False


{-| Generates `Debug.todo msg` or `Eco.Crash.crash msg` (`isResultOnlyKernelCall`)
at a type whose ABI is not a primitive, as a call of the kernel's root symbol
with the type `(!eco.value) -> !eco.value`. The call never returns, so its result
can stand for a value of the call's type, a closure included.
-}
generateResultOnlyKernelCall : Ctx.Context -> Mono.MonoExpr -> List Mono.MonoExpr -> ExprResult
generateResultOnlyKernelCall ctx func args =
    case func of
        Mono.MonoVarKernel _ kernelPrefix home name _ ->
            let
                ( argOps, argsWithTypes, ctx1 ) =
                    generateExprListTyped ctx args

                ( boxOps, argVarPairs, ctx1b ) =
                    boxToMatchSignatureTyped ctx1 argsWithTypes [ Mono.MString ]

                ( instanceAbi, ctx1c ) =
                    Ctx.registerKernelInstance
                        { prefix = kernelPrefix, home = home, name = name, argTypes = [ Mono.MString ], resultType = Mono.MUnit }
                        ctx1b

                ( resVar, ctx2 ) =
                    Ctx.freshVar ctx1c

                ( ctx3, callOp ) =
                    Ops.ecoCallNamed ctx2 resVar instanceAbi.symbolName argVarPairs instanceAbi.abiResultType
            in
            { ops = argOps ++ boxOps ++ [ callOp ]
            , resultVar = resVar
            , resultType = instanceAbi.abiResultType
            , ctx = ctx3
            }

        _ ->
            crash "GenerateMlir.Expr.generateResultOnlyKernelCall: not a kernel"


{-| Crashes for a kernel call with more arguments than the kernel's type has
parameters. Earlier passes should not let one through.
-}
kernelOverApplied : String -> String -> Int -> Int -> Ctx.Context -> a
kernelOverApplied home name argCount paramCount ctx =
    crash
        ("MONO_037: kernel "
            ++ home
            ++ "."
            ++ name
            ++ " called with "
            ++ String.fromInt argCount
            ++ " arguments, but its type has "
            ++ String.fromInt paramCount
            ++ " parameters [in "
            ++ ctx.currentFuncName
            ++ "]"
        )


{-| Returns whether a call is `Debug.log label value` with both arguments. It
logs at once, as Elm does, even when `value` is a function, so it is generated
as a saturated kernel call and not as a partial application of the kernel's
flattened type; a wrapper of a function erased by `EraseWrappers` then still
prints its constructor.
-}
isDebugLogCall : Mono.MonoExpr -> List Mono.MonoExpr -> Bool
isDebugLogCall func args =
    case ( func, args ) of
        ( Mono.MonoVarKernel _ _ "Debug" "log" _, [ _, _ ] ) ->
            True

        _ ->
            False


{-| The call kinds that `generateCall` sends to `generateClosureApplication`
and `generateSaturatedCall`: `Mono.CallDirectFlat` and
`Mono.CallDirectKnownSegmentation`. A stage-by-stage application records it as
the `_call_kind` of its first `eco.papExtend`.
-}
type DirectCallKind
    = DirectFlat
    | DirectKnownSegmentation


{-| Returns the `_call_kind` attribute text for a direct call kind, the kind's
name in snake case.
-}
directCallKindAttr : DirectCallKind -> String
directCallKindAttr kind =
    case kind of
        DirectFlat ->
            "direct_flat"

        DirectKnownSegmentation ->
            "direct_known_segmentation"


{-| Generates a generic application of the callee value to `args`: one
`eco.papExtend` with `_call_kind` `generic_apply` and no `remaining_arity`, so
that the runtime decides from the closure whether the call is saturated.

Only Bool arguments are boxed; Int, Float and Char arguments are passed
unboxed, with their kinds in `slot_kinds`. A `stageHint` is written as
`_stage_hint`. The op's result type follows the ABI
of `resultType`: a primitive, with the matching `_result_kind`, when that is
`i64`, `f64` or `i32`, and `!eco.value` otherwise. The result is not coerced
further.

-}
generateGenericApply : Ctx.Context -> Maybe Int -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> ExprResult
generateGenericApply ctx stageHint func args resultType =
    let
        funcResult : ExprResult
        funcResult =
            generateCallee ctx func

        ( argOps, argsWithTypes, ctx1 ) =
            generateExprListTyped funcResult.ctx args

        ( boxOps, argsForClosure, ctx2 ) =
            boxArgsForClosureBoundary ctx1 argsWithTypes

        ext =
            emitGenericPapExtend ctx2
                { callKind = "generic_apply", reason = gencallCalleeReason func, stageHint = stageHint }
                ( funcResult.resultVar, funcResult.resultType )
                argsForClosure
                resultType
    in
    { ext | ops = funcResult.ops ++ argOps ++ boxOps ++ ext.ops }


{-| Returns an `eco.papExtend` without `remaining_arity` that applies the
closure `( closureVar, closureType )` to the prepared `args`.

`callKind` is the `_call_kind`, `reason` the `_gencall_reason` (written only
under the census, `gencallReasonAttr`) and `stageHint` the `_stage_hint`,
written when present. The op's result type follows the ABI of
`resultType`: a primitive, with the matching `_result_kind`, when that is
`i64`, `f64` or `i32`, and `!eco.value` otherwise.

-}
emitGenericPapExtend :
    Ctx.Context
    -> { callKind : String, reason : Int, stageHint : Maybe Int }
    -> ( String, MlirType )
    -> List ( String, MlirType )
    -> Mono.MonoType
    -> ExprResult
emitGenericPapExtend ctx how ( closureVar, closureType ) args resultType =
    let
        ( resVar, ctx1 ) =
            Ctx.freshVar ctx

        callResultMlirType =
            Types.monoTypeToAbi resultType

        resultKind =
            Types.mlirTypeToKind callResultMlirType

        resultMlirType =
            if resultKind == 0 then
                Types.ecoValue

            else
                callResultMlirType

        resultKindAttr =
            if resultKind == 0 then
                []

            else
                [ ( "_result_kind", IntAttr (Just I8) resultKind ) ]

        stageHintAttr =
            case how.stageHint of
                Just h ->
                    [ ( "_stage_hint", IntAttr Nothing h ) ]

                Nothing ->
                    []

        papExtendAttrs =
            Dict.fromList
                ([ ( "_operand_types"
                   , ArrayAttr Nothing
                        (List.map TypeAttr (closureType :: List.map Tuple.second args))
                   )
                 , ( "slot_kinds", Ops.slotKindsAttr (List.map Tuple.second args) )
                 , ( "_call_kind", StringAttr how.callKind )
                 ]
                    ++ gencallReasonAttr ctx how.reason
                    ++ resultKindAttr
                    ++ stageHintAttr
                )

        ( ctx2, papExtendOp ) =
            Ops.mlirOp ctx1 "eco.papExtend"
                |> Ops.opBuilder.withOperands (closureVar :: List.map Tuple.first args)
                |> Ops.opBuilder.withResults [ ( resVar, resultMlirType ) ]
                |> Ops.opBuilder.withAttrs papExtendAttrs
                |> Ops.opBuilder.build
    in
    { ops = [ papExtendOp ], resultVar = resVar, resultType = resultMlirType, ctx = ctx2 }


{-| Generates an application of the callee value to `args` when the callee's
stages are not known: one `eco.papExtend` with `_call_kind`
`segmentation_unknown` and no `remaining_arity`.

Apart from its call kind, it differs from `generateGenericApply` only in how
arguments are prepared:
a primitive argument is boxed when the matching parameter of the callee's
evaluator, if that is known, is `!eco.value`, and a Bool argument always is
(`boxArgsToEvaluatorParams`). The result type follows
the ABI of `resultType` as in `generateGenericApply`.

-}
generateUnknownSegmentationCall : Ctx.Context -> Maybe Int -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> ExprResult
generateUnknownSegmentationCall ctx stageHint func args resultType =
    let
        funcResult : ExprResult
        funcResult =
            generateCallee ctx func

        ( argOps, argsWithTypes, ctx1 ) =
            generateExprListTyped funcResult.ctx args

        ( boxOps, argsForClosure, ctx2 ) =
            boxArgsToEvaluatorParams (knownEvaluatorParamAbi ctx func) ctx1 argsWithTypes

        ext =
            emitGenericPapExtend ctx2
                { callKind = "segmentation_unknown", reason = gencallCalleeReason func, stageHint = stageHint }
                ( funcResult.resultVar, funcResult.resultType )
                argsForClosure
                resultType
    in
    { ext | ops = funcResult.ops ++ argOps ++ boxOps ++ ext.ops }


{-| Returns the fast-dispatch stamp of a call that supplies more arguments than
the stamped closure's next stage takes, or `Nothing`. Only a stamp on the
closure itself qualifies, not one on a partial application of it
(`fastPapPrefix` set), and the stage must take at least one argument.
-}
fastDispatchStampStaged : Mono.CallInfo -> List Mono.MonoExpr -> Maybe ( FastRef, Mono.CaptureABI )
fastDispatchStampStaged callInfo args =
    case ( callInfo.fastEvaluator, callInfo.captureAbi, callInfo.fastPapPrefix ) of
        ( Just fastLambdaId, Just abi, Nothing ) ->
            if not (List.isEmpty abi.paramTypes) && List.length args > List.length abi.paramTypes then
                Just ( ( fastLambdaId, callInfo.fastEvaluatorSpec ), abi )

            else
                Nothing

        _ ->
            Nothing


{-| Generates a stamped call that supplies more arguments than the stamped
closure's next stage takes. The first stage's arguments go to a fast dispatch
(`generateFastDispatchCall`), whose result is a closure computed at run time;
the remaining arguments are applied to it with one `segmentation_unknown`
`eco.papExtend` (`applySegUnknownToVar`), and the value is coerced to the ABI of
`resultType`.
-}
generateStagedFastDispatchCall : Ctx.Context -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> FastRef -> Mono.CaptureABI -> ExprResult
generateStagedFastDispatchCall ctx func args resultType fastRef abi =
    let
        stage1Count =
            List.length abi.paramTypes

        batch1 =
            List.take stage1Count args

        rest =
            List.drop stage1Count args

        -- Typed at the closure's own return type, a function, so that the
        -- inner coercion does nothing and the result is the next closure.
        innerRes =
            generateFastDispatchCall ctx func batch1 abi.returnType fastRef abi 0

        tailRes =
            applySegUnknownToVar innerRes.ctx 9 innerRes.resultVar innerRes.resultType rest resultType
    in
    { ops = innerRes.ops ++ tailRes.ops
    , resultVar = tailRes.resultVar
    , resultType = tailRes.resultType
    , ctx = tailRes.ctx
    }


{-| Generates the application of `args` to the closure already held in
`funcVar`: one `eco.papExtend` with `_call_kind` `segmentation_unknown`, no
`remaining_arity` and `_gencall_reason` `reason`, coerced to the ABI of
`resultType`. Nothing is known about the closure, so only Bool arguments are
boxed.
-}
applySegUnknownToVar : Ctx.Context -> Int -> String -> MlirType -> List Mono.MonoExpr -> Mono.MonoType -> ExprResult
applySegUnknownToVar ctx reason funcVar funcMlirType args resultType =
    let
        ( argOps, argsWithTypes, ctx1 ) =
            generateExprListTyped ctx args

        ( boxOps, argsForClosure, ctx2 ) =
            boxArgsForClosureBoundary ctx1 argsWithTypes

        ext =
            emitGenericPapExtend ctx2
                { callKind = "segmentation_unknown", reason = reason, stageHint = Nothing }
                ( funcVar, funcMlirType )
                argsForClosure
                resultType

        callResultMlirType =
            Types.monoTypeToAbi resultType

        ( coerceOps, finalVar, finalCtx ) =
            coerceResultToType ext.ctx ext.resultVar ext.resultType callResultMlirType
    in
    { ops = argOps ++ boxOps ++ ext.ops ++ coerceOps
    , resultVar = finalVar
    , resultType = callResultMlirType
    , ctx = finalCtx
    }


{-| Generates a generic application, using the call's lambda-set hint
(`hintedGenericCall`), and coerces its value to the ABI of `resultType`.
-}
generateGenericApplyCoerced : Ctx.Context -> Maybe Int -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> ExprResult
generateGenericApplyCoerced ctx setArity func args resultType =
    let
        genericRes =
            hintedGenericCall GenericApplyArm ctx setArity func args resultType

        expectedType =
            Types.monoTypeToAbi resultType

        ( coerceOps, finalVar, finalCtx ) =
            coerceResultToType genericRes.ctx
                genericRes.resultVar
                genericRes.resultType
                expectedType
    in
    { ops = genericRes.ops ++ coerceOps
    , resultVar = finalVar
    , resultType = expectedType
    , ctx = finalCtx
    }


{-| The largest stage hint this module writes. The guarded `sat[N]` fast
edge exists only for sites of 1 to 8 new arguments (`emitSatBegin` in
EcoToLLVMClosures.cpp), and a hint is worth acting on only where it lets a call
take that edge: splitting a wider call would make two runtime calls where the
unsplit call makes one.
-}
stageHintMaxArgs : Int
stageHintMaxArgs =
    8


{-| The two generic call kinds a lambda-set hint applies to, which differ in
the `_call_kind` of the extend and in how arguments are boxed
(`generateGenericApply`, `generateUnknownSegmentationCall`).
-}
type GenericArm
    = GenericApplyArm
    | SegUnknownArm


{-| Generates a generic call using `setArity`, the first-stage arity all
members of the callee's lambda set agree on. A hint `h` of 1 to
`stageHintMaxArgs` is written as `_stage_hint = h` on the extend, so that
EcoPAPSimplify does not fuse a following extend past it; when the call passes
more than `h` arguments it is split there (`generateHintedSplitCall`). The
fast path the hint opens is the guarded `sat[N]` edge, so a wrong hint costs
speed only. The result is not coerced.
-}
hintedGenericCall : GenericArm -> Ctx.Context -> Maybe Int -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> ExprResult
hintedGenericCall arm ctx setArity func args resultType =
    let
        hint =
            case setArity of
                Just h ->
                    if h >= 1 && h <= stageHintMaxArgs then
                        Just h

                    else
                        Nothing

                Nothing ->
                    Nothing
    in
    case hint of
        Just h ->
            if h < List.length args then
                generateHintedSplitCall arm ctx func h args resultType

            else
                genericArmCall arm ctx hint func args resultType

        Nothing ->
            genericArmCall arm ctx Nothing func args resultType


{-| Generates the single generic extend of `arm` (`generateGenericApply` or
`generateUnknownSegmentationCall`).
-}
genericArmCall : GenericArm -> Ctx.Context -> Maybe Int -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> ExprResult
genericArmCall arm =
    case arm of
        GenericApplyArm ->
            generateGenericApply

        SegUnknownArm ->
            generateUnknownSegmentationCall


{-| Generates a generic call that passes more than `h` arguments, where `h` is
the arity its callee's lambda set agrees on, as two extends: one of the first
`h` arguments, carrying `_stage_hint = h`, which can take the guarded `sat[h]`
edge, and a `segmentation_unknown` extend of the rest applied to its result
(`_gencall_reason` 11). The runtime's generic apply does the same with the
unsplit call: when it has enough arguments it calls the closure, and it applies
the rest to the result.

All the arguments are evaluated before either extend, as in the unsplit call,
so a `Debug.log` in the closure's first stage still logs after them. The first
batch is boxed as `arm` boxes, and the rest as for any closure.

-}
generateHintedSplitCall : GenericArm -> Ctx.Context -> Mono.MonoExpr -> Int -> List Mono.MonoExpr -> Mono.MonoType -> ExprResult
generateHintedSplitCall arm ctx func h args resultType =
    let
        funcResult : ExprResult
        funcResult =
            generateCallee ctx func

        ( argOps, argsWithTypes, ctx1 ) =
            generateExprListTyped funcResult.ctx args

        ( boxOps1, batch1, ctx2 ) =
            case arm of
                GenericApplyArm ->
                    boxArgsForClosureBoundary ctx1 (List.take h argsWithTypes)

                SegUnknownArm ->
                    boxArgsToEvaluatorParams (knownEvaluatorParamAbi ctx func) ctx1 (List.take h argsWithTypes)

        ( boxOps2, rest, ctx3 ) =
            boxArgsForClosureBoundary ctx2 (List.drop h argsWithTypes)

        firstKind =
            case arm of
                GenericApplyArm ->
                    "generic_apply"

                SegUnknownArm ->
                    "segmentation_unknown"

        first =
            emitGenericPapExtend ctx3
                { callKind = firstKind, reason = gencallCalleeReason func, stageHint = Just h }
                ( funcResult.resultVar, funcResult.resultType )
                batch1
                (Mono.peelArgs h (Mono.typeOf func))

        restRes =
            emitGenericPapExtend first.ctx
                { callKind = "segmentation_unknown", reason = 11, stageHint = Nothing }
                ( first.resultVar, first.resultType )
                rest
                resultType
    in
    { restRes | ops = funcResult.ops ++ argOps ++ boxOps1 ++ boxOps2 ++ first.ops ++ restRes.ops }


{-| Returns the call's fast-dispatch stamp when the call supplies exactly the
arguments the stamped closure's next stage takes, at least one: the reference
to the closure, its `CaptureABI`, and the number of arguments a stamped partial
application already holds (`fastPapPrefix`, 0 when the stamp is on the closure
itself).
-}
fastDispatchStamp : Mono.CallInfo -> List Mono.MonoExpr -> Maybe ( FastRef, Mono.CaptureABI, Int )
fastDispatchStamp callInfo args =
    case ( callInfo.fastEvaluator, callInfo.captureAbi ) of
        ( Just fastLambdaId, Just abi ) ->
            if not (List.isEmpty abi.paramTypes) && List.length args == List.length abi.paramTypes then
                Just ( ( fastLambdaId, callInfo.fastEvaluatorSpec ), abi, Maybe.withDefault 0 callInfo.fastPapPrefix )

            else
                Nothing

        _ ->
            Nothing


{-| Generates a call through a callee value that the fast-dispatch stamp says
can only be one particular closure, given exactly that closure's next stage of
arguments. The result is one saturating `eco.papExtend` with `_call_kind`
`singleton_fast`, `remaining_arity` equal to the number of arguments, and
`_fast_evaluator` naming the closure's code, which lets the lowering call that
code directly instead of dispatching through the closure.

Each argument is coerced to the ABI of the matching parameter type in `abi`,
and `_capture_abi` lists the ABI types of `abi.captureTypes`. The symbol is the
closure's `$cap` clone when the closure has captures of its own, and its plain
name when it has none; when the stamp is on a partial application holding
`papPrefix` arguments, those arguments are counted in `captureTypes` but not
as captures, and `_pap_prefix` records them. The op's result has the ABI of
`abi.returnType` and is coerced to the ABI of `resultType`.

The stamp is trusted: nothing here checks that the callee value really is that
closure.

-}
generateFastDispatchCall : Ctx.Context -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> FastRef -> Mono.CaptureABI -> Int -> ExprResult
generateFastDispatchCall ctx func args resultType fastRef abi papPrefix =
    let
        funcResult : ExprResult
        funcResult =
            generateCallee ctx func

        ( argOps, argsWithTypes, ctx1 ) =
            generateExprListTyped funcResult.ctx args

        paramAbiTypes =
            List.map Types.monoTypeToAbi abi.paramTypes

        ( coerceArgOpsRev, coercedArgsRev, ctx2 ) =
            List.foldl
                (\( ( argVar, argTy ), wantTy ) ( opsAcc, argsAcc, ctxAcc ) ->
                    let
                        ( ops, v, c ) =
                            coerceResultToType ctxAcc argVar argTy wantTy
                    in
                    ( List.reverse ops ++ opsAcc, ( v, wantTy ) :: argsAcc, c )
                )
                ( [], [], ctx1 )
                (List.map2 Tuple.pair argsWithTypes paramAbiTypes)

        coercedArgs =
            List.reverse coercedArgsRev

        fastSymbol =
            -- captureTypes includes the papPrefix arguments a stamped
            -- partial application holds; they are not the closure's own
            -- captures, and a closure without captures has no $cap clone.
            if List.length abi.captureTypes - papPrefix <= 0 then
                fastRefBaseName ctx fastRef

            else
                fastRefBaseName ctx fastRef ++ "$cap"

        retAbiType =
            Types.monoTypeToAbi abi.returnType

        allOperandNames =
            funcResult.resultVar :: List.map Tuple.first coercedArgs

        allOperandTypes =
            funcResult.resultType :: List.map Tuple.second coercedArgs

        newargsSlotKinds =
            Ops.slotKindsAttr (List.map Tuple.second coercedArgs)

        ( resVar, ctx3 ) =
            Ctx.freshVar ctx2

        papExtendAttrs =
            Dict.fromList
                ([ ( "_operand_types"
                   , ArrayAttr Nothing
                        (List.map TypeAttr allOperandTypes)
                   )
                 , ( "slot_kinds", newargsSlotKinds )
                 , ( "remaining_arity", IntAttr Nothing (List.length args) )
                 , ( "_call_kind", StringAttr "singleton_fast" )
                 , ( "_fast_evaluator", SymbolRefAttr fastSymbol )
                 , ( "_capture_abi"
                   , ArrayAttr Nothing (List.map (\t -> TypeAttr (Types.monoTypeToAbi t)) abi.captureTypes)
                   )
                 ]
                    ++ (if papPrefix > 0 then
                            [ ( "_pap_prefix", IntAttr Nothing papPrefix ) ]

                        else
                            []
                       )
                )

        ( ctx4, papExtendOp ) =
            Ops.mlirOp ctx3 "eco.papExtend"
                |> Ops.opBuilder.withOperands allOperandNames
                |> Ops.opBuilder.withResults [ ( resVar, retAbiType ) ]
                |> Ops.opBuilder.withAttrs papExtendAttrs
                |> Ops.opBuilder.build

        expectedType =
            Types.monoTypeToAbi resultType

        ( coerceOps, finalVar, finalCtx ) =
            coerceResultToType ctx4 resVar retAbiType expectedType
    in
    { ops = funcResult.ops ++ argOps ++ List.reverse coerceArgOpsRev ++ [ papExtendOp ] ++ coerceOps
    , resultVar = finalVar
    , resultType = expectedType
    , ctx = finalCtx
    }


{-| Applies `args` to the closure `funcVar` one stage at a time, as a chain of
`eco.papExtend` ops, each taking at most the arguments its closure still needs.

`sourceRemaining` is the number of arguments the closure still takes in its
current stage. When a batch completes a stage, the result is the closure the
stage returns, and the next batch is sized from `remainingStageArities`. Only the
op that completes the last stage with no arguments left over has the type
`saturatedReturnType`, with the matching `_result_kind`; every other op returns a
closure of type `funcMlirType`. `saturatedReturnType` must be the ABI return type
of the function that last op runs, which can differ from the ABI type of the
call itself.

Only the first batch carries `remaining_arity`, which is `sourceRemaining`, and
the call kind `kind`. A later batch is applied to a closure computed at run time,
which can be any function of its type, so it is a `segmentation_unknown` op
without `remaining_arity`.

If `sourceRemaining` is zero or less while arguments remain, those arguments
are dropped and the current value is returned.

-}
applyByStages :
    Ctx.Context
    -> String -- funcVar: the closure
    -> MlirType -- funcMlirType: the closure's type
    -> Int -- sourceRemaining: arguments the closure takes in its current stage
    -> List Int -- remainingStageArities: arities of the stages after it
    -> MlirType -- saturatedReturnType: ABI result of the last stage's function
    -> DirectCallKind -- kind: _call_kind of the first op only
    -> List ( String, MlirType ) -- args: arguments still to apply
    -> List MlirOp -- accumulated ops, in reverse order
    -> List MlirType -- accCaptureTypes: types of arguments already applied; [] on the first batch
    -> ExprResult
applyByStages ctx funcVar funcMlirType sourceRemaining remainingStageArities saturatedReturnType kind args accOps accCaptureTypes =
    case args of
        [] ->
            { ops = List.reverse accOps, resultVar = funcVar, resultType = funcMlirType, ctx = ctx }

        _ ->
            if sourceRemaining <= 0 then
                -- The remaining args are dropped here.
                { ops = List.reverse accOps, resultVar = funcVar, resultType = funcMlirType, ctx = ctx }

            else
                let
                    batchSize =
                        min sourceRemaining (List.length args)

                    batch =
                        List.take batchSize args

                    rest =
                        List.drop batchSize args

                    newargsSlotKinds =
                        Ops.slotKindsAttr (List.map Tuple.second batch)

                    ( resVar, ctx1 ) =
                        Ctx.freshVar ctx

                    allOperandNames =
                        funcVar :: List.map Tuple.first batch

                    allOperandTypes =
                        funcMlirType :: List.map Tuple.second batch

                    -- remaining_arity counts what the closure takes before this
                    -- op, not what the result takes.
                    remainingArity =
                        sourceRemaining

                    rawResultRemaining =
                        sourceRemaining - batchSize

                    ( resultRemaining, nextStageArities ) =
                        if rawResultRemaining <= 0 then
                            case remainingStageArities of
                                nextArity :: restArities ->
                                    ( nextArity, restArities )

                                [] ->
                                    ( 0, [] )

                        else
                            ( rawResultRemaining, remainingStageArities )

                    isSaturatedCall =
                        rawResultRemaining <= 0 && List.isEmpty rest && List.isEmpty remainingStageArities

                    resultMlirType =
                        if isSaturatedCall then
                            saturatedReturnType

                        else
                            funcMlirType

                    -- An earlier stage returns a boxed closure, so only the last
                    -- stage may carry a primitive _result_kind.
                    saturatedResultKind =
                        if isSaturatedCall then
                            Types.mlirTypeToKind saturatedReturnType

                        else
                            0

                    resultKindAttrs =
                        if saturatedResultKind == 0 then
                            []

                        else
                            [ ( "_result_kind", IntAttr (Just I8) saturatedResultKind ) ]

                    -- A batch after the first extends whatever closure the
                    -- previous stage returned at run time, which can be any
                    -- function, so nothing about its layout or arity is
                    -- claimed.
                    isCrossStage =
                        not (List.isEmpty accCaptureTypes)

                    baseAttrs =
                        [ ( "_operand_types"
                          , ArrayAttr Nothing
                                (List.map TypeAttr allOperandTypes)
                          )
                        , ( "slot_kinds", newargsSlotKinds )
                        ]
                            ++ (if isCrossStage then
                                    []

                                else
                                    [ ( "remaining_arity", IntAttr Nothing remainingArity ) ]
                               )
                            ++ resultKindAttrs

                    callKindAttrs =
                        if isCrossStage then
                            ( "_call_kind", StringAttr "segmentation_unknown" ) :: gencallReasonAttr ctx 7

                        else
                            [ ( "_call_kind", StringAttr (directCallKindAttr kind) ) ]

                    papExtendAttrs =
                        Dict.fromList (baseAttrs ++ callKindAttrs)

                    ( ctx2, papExtendOp ) =
                        Ops.mlirOp ctx1 "eco.papExtend"
                            |> Ops.opBuilder.withOperands allOperandNames
                            |> Ops.opBuilder.withResults [ ( resVar, resultMlirType ) ]
                            |> Ops.opBuilder.withAttrs papExtendAttrs
                            |> Ops.opBuilder.build

                    nextOps =
                        papExtendOp :: accOps

                    nextCaptureTypes =
                        accCaptureTypes ++ List.map Tuple.second batch
                in
                if List.isEmpty rest then
                    { ops = List.reverse nextOps, resultVar = resVar, resultType = resultMlirType, ctx = ctx2 }

                else
                    applyByStages ctx2 resVar resultMlirType resultRemaining nextStageArities saturatedReturnType kind rest nextOps nextCaptureTypes


{-| Generates a partial application of an external or kernel function, which
takes all its arguments in one flat call: the function's closure value, then
one `eco.papExtend` whose `remaining_arity` is the function's total number of
parameters over all stages. Arguments are boxed to the function's parameter
types as `boxArgsToEvaluatorParams` does, and the result has the ABI type of
`resultType`.
-}
generateFlattenedPartialApplication :
    Ctx.Context
    -> Mono.MonoExpr
    -> List Mono.MonoExpr
    -> Mono.MonoType
    -> ExprResult
generateFlattenedPartialApplication ctx func args resultType =
    let
        funcResult : ExprResult
        funcResult =
            generateCallee ctx func

        ( argOps, argsWithTypes, ctx1 ) =
            generateExprListTyped funcResult.ctx args

        totalArity =
            case func of
                Mono.MonoVarGlobal _ specId _ ->
                    List.length (Ctx.signatureOf specId ctx).paramTypes

                Mono.MonoVarKernel _ _ home name kernelType ->
                    let
                        params =
                            List.length (Ctx.kernelFuncSignatureFromType kernelType).paramTypes
                    in
                    if List.length args > params then
                        kernelOverApplied home name (List.length args) params ctx

                    else
                        params

                _ ->
                    Types.countTotalArity (Mono.typeOf func)

        ( boxOps, boxedArgsWithTypes, ctx1b ) =
            boxArgsToEvaluatorParams (knownEvaluatorParamAbi ctx func) ctx1 argsWithTypes

        ( resVar, ctx2 ) =
            Ctx.freshVar ctx1b

        allOperandNames =
            funcResult.resultVar :: List.map Tuple.first boxedArgsWithTypes

        allOperandTypes =
            funcResult.resultType :: List.map Tuple.second boxedArgsWithTypes

        newargsSlotKinds =
            Ops.slotKindsAttr (List.map Tuple.second boxedArgsWithTypes)

        remainingArity =
            totalArity

        resultMlirType =
            Types.monoTypeToAbi resultType

        flatPapResultKind =
            Types.mlirTypeToKind resultMlirType

        flatPapResultKindAttr =
            if flatPapResultKind == 0 then
                []

            else
                [ ( "_result_kind", IntAttr (Just I8) flatPapResultKind ) ]

        papExtendAttrs =
            Dict.fromList
                ([ ( "_operand_types"
                   , ArrayAttr Nothing
                        (List.map TypeAttr allOperandTypes)
                   )
                 , ( "remaining_arity", IntAttr Nothing remainingArity )
                 , ( "slot_kinds", newargsSlotKinds )
                 ]
                    ++ flatPapResultKindAttr
                )

        ( ctx3, papExtendOp ) =
            Ops.mlirOp ctx2 "eco.papExtend"
                |> Ops.opBuilder.withOperands allOperandNames
                |> Ops.opBuilder.withResults [ ( resVar, resultMlirType ) ]
                |> Ops.opBuilder.withAttrs papExtendAttrs
                |> Ops.opBuilder.build
    in
    { ops = funcResult.ops ++ argOps ++ boxOps ++ [ papExtendOp ]
    , resultVar = resVar
    , resultType = resultMlirType
    , ctx = ctx3
    }


{-| Returns the ABI type of the call's `evaluatorReturnType`. For a callee applied
stage by stage that is the type of what the callee returns once it has the
arguments of all its known stages, whether or not this call supplies them all.
It is the type `applyByStages` gives to the op that completes the last of those
stages. It can differ from the ABI type of the call's own result, which is boxed
or not by the type the call site sees.
-}
evaluatorAbiResultType : Mono.CallInfo -> MlirType
evaluatorAbiResultType callInfo =
    Types.monoTypeToAbi callInfo.evaluatorReturnType


{-| Generates an application through a closure by `eco.papExtend`, for a
partial application or a call spanning several stages.

An external or kernel callee (`FlattenedExternal`) goes to
`generateFlattenedPartialApplication`, except that `Debug.todo` and `Crash.crash`
with their one argument are called (`generateResultOnlyKernelCall`).
Any other callee has its arguments boxed
to the callee's known parameter types (`boxArgsToEvaluatorParams`) and applied
stage by stage from the `CallInfo` arities (`applyByStages`); the value is
then coerced to the ABI of `resultType`. A callee whose value is not
`!eco.value`, applied to no arguments, is already the call's value and is only
coerced.

-}
generateClosureApplication : Ctx.Context -> DirectCallKind -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Mono.CallInfo -> ExprResult
generateClosureApplication ctx kind func args resultType callInfo =
    case callInfo.callModel of
        Mono.FlattenedExternal ->
            if isResultOnlyKernelCall func args then
                generateResultOnlyKernelCall ctx func args

            else
                generateFlattenedPartialApplication ctx func args resultType

        Mono.StageCurried ->
            let
                funcResult : ExprResult
                funcResult =
                    generateCallee ctx func

                callResultMlirType =
                    Types.monoTypeToAbi resultType

                evaluatorResultMlirType =
                    evaluatorAbiResultType callInfo
            in
            if not (Types.isEcoValueType funcResult.resultType) && List.isEmpty args then
                let
                    ( coerceOps, finalVar, ctx1 ) =
                        coerceResultToType funcResult.ctx funcResult.resultVar funcResult.resultType callResultMlirType
                in
                { ops = funcResult.ops ++ coerceOps
                , resultVar = finalVar
                , resultType = callResultMlirType
                , ctx = ctx1
                }

            else
                let
                    ( argOps, argsWithTypes, ctx1 ) =
                        generateExprListTyped funcResult.ctx args

                    ( boxOps, boxedArgsWithTypes, ctx1b ) =
                        boxArgsToEvaluatorParams (knownEvaluatorParamAbi ctx func) ctx1 argsWithTypes

                    initialRemaining =
                        callInfo.initialRemaining

                    remainingStageArities =
                        callInfo.remainingStageArities

                    papResult =
                        applyByStages ctx1b funcResult.resultVar funcResult.resultType initialRemaining remainingStageArities evaluatorResultMlirType kind boxedArgsWithTypes [] []

                    -- The last stage's function may return a different ABI type
                    -- from the call's own, e.g. a boxed polymorphic result.
                    ( coerceOps, finalVar, ctxFinal ) =
                        coerceResultToType papResult.ctx papResult.resultVar papResult.resultType callResultMlirType
                in
                { ops = funcResult.ops ++ argOps ++ boxOps ++ papResult.ops ++ coerceOps
                , resultVar = finalVar
                , resultType = callResultMlirType
                , ctx = ctxFinal
                }


{-| Boxes the Bool (`i1`) values among `argsWithTypes` and leaves every other
value, including Int, Float and Char, as it is. This is the preparation for
passing values into a closure when nothing is known about what it takes.
-}
boxArgsForClosureBoundary : Ctx.Context -> List ( String, MlirType ) -> ( List MlirOp, List ( String, MlirType ), Ctx.Context )
boxArgsForClosureBoundary ctx argsWithTypes =
    let
        ( opsReversed, argsReversed, ctxFinal ) =
            List.foldl
                (\( var, mlirTy ) ( opsAcc, argsAcc, ctxAcc ) ->
                    if mlirTy == I1 then
                        let
                            ( boxOps, boxedVar, ctx1 ) =
                                boxToEcoValue ctxAcc var mlirTy
                        in
                        ( List.reverse boxOps ++ opsAcc, ( boxedVar, Types.ecoValue ) :: argsAcc, ctx1 )

                    else
                        ( opsAcc, ( var, mlirTy ) :: argsAcc, ctxAcc )
                )
                ( [], [], ctx )
                argsWithTypes
    in
    ( List.reverse opsReversed, List.reverse argsReversed, ctxFinal )


{-| Boxes each argument that the closure's function takes as `!eco.value`,
given `paramAbis`, the ABI types of that function's leading parameters (`[]`
when they are not known). Argument _i_ is boxed when it is not already an
`!eco.value` and parameter _i_ is one, as happens when the function keeps a
type variable boxed that the call site has made an Int. A Bool argument is
always boxed. Arguments beyond `paramAbis` are treated as
`boxArgsForClosureBoundary` treats them.
-}
boxArgsToEvaluatorParams : List MlirType -> Ctx.Context -> List ( String, MlirType ) -> ( List MlirOp, List ( String, MlirType ), Ctx.Context )
boxArgsToEvaluatorParams paramAbis ctx argsWithTypes =
    let
        step ( var, mlirTy ) ( params, ( opsAcc, argsAcc, ctxAcc ) ) =
            let
                ( paramIsBoxed, restParams ) =
                    case params of
                        p :: ps ->
                            ( Types.isEcoValueType p, ps )

                        [] ->
                            ( False, [] )

                needsBoxing =
                    mlirTy == I1 || (paramIsBoxed && not (Types.isEcoValueType mlirTy))
            in
            if needsBoxing then
                let
                    ( boxOps, boxedVar, ctx1 ) =
                        boxToEcoValue ctxAcc var mlirTy
                in
                ( restParams, ( List.reverse boxOps ++ opsAcc, ( boxedVar, Types.ecoValue ) :: argsAcc, ctx1 ) )

            else
                ( restParams, ( opsAcc, ( var, mlirTy ) :: argsAcc, ctxAcc ) )

        ( _, ( opsReversed, argsReversed, ctxFinal ) ) =
            List.foldl step ( paramAbis, ( [], [], ctx ) ) argsWithTypes
    in
    ( List.reverse opsReversed, List.reverse argsReversed, ctxFinal )


{-| Returns the ABI parameter types of the function a callee expression
names, when that is known: a global specialization's signature, a kernel's
signature, or, for a local variable, what `trackLocalEvaluatorParams` recorded
for it. Any other callee gives `[]`.
-}
knownEvaluatorParamAbi : Ctx.Context -> Mono.MonoExpr -> List MlirType
knownEvaluatorParamAbi ctx func =
    case func of
        Mono.MonoVarGlobal _ specId _ ->
            List.map Types.monoTypeToAbi (Ctx.signatureOf specId ctx).paramTypes

        Mono.MonoVarKernel _ _ _ _ kernelType ->
            List.map Types.monoTypeToAbi (Ctx.kernelFuncSignatureFromType kernelType).paramTypes

        Mono.MonoVarLocal name _ ->
            Dict.get name ctx.localEvaluatorParams |> Maybe.withDefault []

        _ ->
            []


{-| Returns the context with the ABI parameter types of the function `expr`
names recorded for the let-bound local `name`, so that calls through the local
box their arguments as calls through that function would. When `expr` names no
known function, any entry for `name` is removed, so a rebinding of the same
name never inherits an old one.
-}
trackLocalEvaluatorParams : String -> Mono.MonoExpr -> Ctx.Context -> Ctx.Context
trackLocalEvaluatorParams name expr ctx =
    case knownEvaluatorParamAbi ctx expr of
        [] ->
            if Dict.member name ctx.localEvaluatorParams then
                { ctx | localEvaluatorParams = Dict.remove name ctx.localEvaluatorParams }

            else
                ctx

        paramAbis ->
            { ctx | localEvaluatorParams = Dict.insert name paramAbis ctx.localEvaluatorParams }


{-| Tries to generate the let `def` with `body` as a fused bytes decode, and
returns `Nothing` when it is not one or the decoder cannot be fused.

An inlined `Bytes.Decode.decode` has this shape: one or more let bindings, one
of which holds the decoder, then a destructuring, then a kernel `Bytes.decode`
call with the bytes as its second argument.

    MonoLet (MonoDef name decoderExpr)
        (MonoDestruct ...
            (MonoCall (MonoVarKernel "Bytes" "decode") [ _, bytesExpr ] ...))

Unlike encoder fusion, this is attempted whatever the configuration's
`bytesFusion.enabled` flag says; it is not attempted while `bytesFusion.decode`
is off (the let is then compiled normally, and the decode stays a kernel call).

-}
tryInlinedDecodeFusion : Ctx.Context -> Mono.MonoDef -> Mono.MonoExpr -> Maybe ExprResult
tryInlinedDecodeFusion ctx def body =
    if not ctx.ecoConfig.bytesFusion.decode then
        Nothing

    else
        case def of
            Mono.MonoDef defName decoderExpr ->
                tryDecodeFusionWithBindings ctx [ ( defName, decoderExpr ) ] body

            Mono.MonoTailDef _ _ _ ->
                Nothing


{-| Produces the callback bytes fusion uses to compile an ordinary expression
left inside a fused encoder or decoder.

Reification walks past let bindings without compiling them, so such an
expression can name a variable that was never given an SSA value. Before
compiling, such a variable is replaced by the expression `fusedLets` binds it to,
as `resolveFusedLets` describes.
A variable that is in `varMappings` is left alone.

-}
bfExprCompiler : Dict.Dict Name.Name Mono.MonoExpr -> BFEmit.ExprCompiler
bfExprCompiler fusedLets monoExpr compilerCtx =
    let
        result =
            generateExpr compilerCtx (resolveFusedLets fusedLets compilerCtx monoExpr)
    in
    { ops = result.ops
    , resultVar = result.resultVar
    , resultType = result.resultType
    , ctx = result.ctx
    }


{-| Returns `expr` with each variable expression whose name has no entry in
`varMappings`, and that nothing inside `expr` binds (a destructuring, a `let` or a
closure parameter), replaced by the expression it is bound to in `fusedLets`,
recursively. A variable not found there is left as it is.
-}
resolveFusedLets : Dict.Dict Name.Name Mono.MonoExpr -> Ctx.Context -> Mono.MonoExpr -> Mono.MonoExpr
resolveFusedLets fusedLets ctx expr =
    let
        -- A name bound inside `expr` is defined where it is used, so it is not
        -- looked up elsewhere: a let of the same name in some inlined body is
        -- a different variable. Leaving it also keeps a closure inside `expr`
        -- exactly as written: a lambda compiled both here and from its own
        -- binding must be the same code, since both have one name.
        destructured : Set.Set Name.Name
        destructured =
            MonoTraverse.foldExpr
                (\e acc ->
                    case e of
                        Mono.MonoDestruct (Mono.MonoDestructor n _ _) _ _ ->
                            Set.insert n acc

                        Mono.MonoLet (Mono.MonoDef n _) _ _ ->
                            Set.insert n acc

                        Mono.MonoLet (Mono.MonoTailDef n params _) _ _ ->
                            List.foldl (\( p, _ ) a -> Set.insert p a) (Set.insert n acc) params

                        Mono.MonoClosure info _ _ ->
                            List.foldl (\( p, _ ) a -> Set.insert p a) acc info.params

                        _ ->
                            acc
                )
                Set.empty
                expr
    in
    MonoTraverse.mapExpr
        (\e ->
            case e of
                Mono.MonoVarLocal name _ ->
                    if Dict.member name ctx.varMappings || Set.member name destructured then
                        Nothing

                    else
                        case Dict.get name fusedLets of
                            Just bound ->
                                Just (resolveFusedLets fusedLets ctx bound)

                            Nothing ->
                                Nothing

                _ ->
                    Nothing
        )
        expr


{-| Returns the let bindings anywhere in `expr`, by name, leaving out tail-recursive
definitions. Where a name is bound twice, the binding the fold visits last wins.
-}
collectFusedLets : Mono.MonoExpr -> Dict.Dict Name.Name Mono.MonoExpr
collectFusedLets expr =
    MonoTraverse.foldExpr
        (\e acc ->
            case e of
                Mono.MonoLet (Mono.MonoDef n b) _ _ ->
                    Dict.insert n b acc

                _ ->
                    acc
        )
        Dict.empty
        expr


{-| Returns, by name, the bindings of `chain` and those that `collectFusedLets`
finds inside their bound expressions and inside `body`, for `bfExprCompiler`.
-}
fusedLetsFromChain : List ( Name.Name, Mono.MonoExpr ) -> Mono.MonoExpr -> Dict.Dict Name.Name Mono.MonoExpr
fusedLetsFromChain chain body =
    List.foldl
        (\( n, b ) acc -> Dict.union (collectFusedLets b) (Dict.insert n b acc))
        (collectFusedLets body)
        chain


{-| Returns the let bindings inside the decoder `expr` is, leaving out tail-recursive
definitions, for the expressions a fused decoder leaves to `bfExprCompiler`. A local
variable is followed through the context's decoder expressions (`decoderExprs`) to
the expression it names, for a few steps at most.

A decoder that reached fusion inlined keeps the arguments of its combinators in
`let`s of its own body (`map`'s function, `succeed`'s value). When the decoder is
passed to `decode` through a variable, that body was compiled as the variable's
value, not here, so those names are not in scope where the fused decoder is
emitted; `resolveFusedLets` takes them from here.

-}
decoderLets : Ctx.Context -> Mono.MonoExpr -> Dict.Dict Name.Name Mono.MonoExpr
decoderLets ctx expr =
    let
        follow fuel e =
            case e of
                Mono.MonoVarLocal name _ ->
                    if fuel <= 0 then
                        Dict.empty

                    else
                        case Dict.get name ctx.decoderExprs of
                            Just bound ->
                                follow (fuel - 1) bound

                            Nothing ->
                                Dict.empty

                _ ->
                    collectFusedLets e
    in
    follow 8 expr


{-| Returns the let bindings inside any of `exprs`, by name, as `collectFusedLets` does.
-}
fusedLetsFromExprs : List Mono.MonoExpr -> Dict.Dict Name.Name Mono.MonoExpr
fusedLetsFromExprs exprs =
    List.foldl (\e acc -> Dict.union (collectFusedLets e) acc) Dict.empty exprs


{-| Looks through a chain of lets, collecting their bindings in `bindings`
(innermost first), for a destructuring whose body is a kernel `Bytes.decode`
call, and generates a fused decode when the decoder can be found among the
bindings and reified.

On success the collected bindings are compiled first, so that expressions
inside the fused decoder can refer to them, and the result is the fused
decoder's `!eco.value`. Otherwise it returns `Nothing` and the let is compiled
normally.

-}
tryDecodeFusionWithBindings : Ctx.Context -> List ( Name.Name, Mono.MonoExpr ) -> Mono.MonoExpr -> Maybe ExprResult
tryDecodeFusionWithBindings ctx bindings body =
    case body of
        Mono.MonoDestruct _ innerBody _ ->
            case findKernelDecodeCall innerBody of
                Just bytesExpr ->
                    case resolveDecoderExpr ctx.registry ctx.decoderExprs bindings of
                        Just decoderNode ->
                            let
                                ( bindingOps, ctx0 ) =
                                    compileSkippedBindings ctx (List.reverse bindings)

                                ( bytesOps, bytesArgsWithTypes, ctx1 ) =
                                    generateExprListTyped ctx0 [ bytesExpr ]

                                bytesVar : String
                                bytesVar =
                                    case bytesArgsWithTypes of
                                        [ ( bVar, _ ) ] ->
                                            bVar

                                        _ ->
                                            "invalid_bytes"

                                decoderOps =
                                    BFReify.decoderNodeToOps decoderNode

                                exprCompiler : BFEmit.ExprCompiler
                                exprCompiler =
                                    bfExprCompiler (fusedLetsFromChain bindings body)

                                ( mlirOps, resultVar, ctx2 ) =
                                    BFEmit.emitFusedDecoder (nullWordOf ctx (Mono.typeOf innerBody)) exprCompiler ctx1 bytesVar decoderOps
                            in
                            Just
                                { ops = bindingOps ++ bytesOps ++ mlirOps
                                , resultVar = resultVar
                                , resultType = Types.ecoValue
                                , ctx = ctx2
                                }

                        Nothing ->
                            Nothing

                Nothing ->
                    Nothing

        Mono.MonoLet (Mono.MonoDef innerName innerExpr) innerBody _ ->
            tryDecodeFusionWithBindings ctx (( innerName, innerExpr ) :: bindings) innerBody

        _ ->
            Nothing


{-| Returns the first of `bindings` (innermost first) whose expression reifies
as a decoder. A binding that is a variable can be followed to the expression it
names, in the context's cache of decoder expressions or in an outer binding of
the chain (`resolveDecoderByName`).
-}
resolveDecoderExpr : Mono.SpecializationRegistry -> Dict.Dict String Mono.MonoExpr -> List ( Name.Name, Mono.MonoExpr ) -> Maybe BFReify.DecoderNode
resolveDecoderExpr registry decoderExprs bindings =
    case bindings of
        [] ->
            Nothing

        ( _, expr ) :: rest ->
            case BFReify.reifyDecoder registry decoderExprs expr of
                Just node ->
                    Just node

                Nothing ->
                    case expr of
                        Mono.MonoVarLocal name _ ->
                            case resolveDecoderByName registry decoderExprs name rest of
                                Just node ->
                                    Just node

                                Nothing ->
                                    case Dict.get name decoderExprs of
                                        Just outerExpr ->
                                            case BFReify.reifyDecoder registry decoderExprs outerExpr of
                                                Just node ->
                                                    Just node

                                                Nothing ->
                                                    resolveDecoderExpr registry decoderExprs rest

                                        Nothing ->
                                            resolveDecoderExpr registry decoderExprs rest

                        _ ->
                            resolveDecoderExpr registry decoderExprs rest


{-| Returns the decoder that the binding of `targetName` in `bindings`
reifies to, following a chain of variable-to-variable bindings outwards.
-}
resolveDecoderByName : Mono.SpecializationRegistry -> Dict.Dict String Mono.MonoExpr -> Name.Name -> List ( Name.Name, Mono.MonoExpr ) -> Maybe BFReify.DecoderNode
resolveDecoderByName registry decoderExprs targetName bindings =
    case bindings of
        [] ->
            Nothing

        ( name, expr ) :: rest ->
            if name == targetName then
                case BFReify.reifyDecoder registry decoderExprs expr of
                    Just node ->
                        Just node

                    Nothing ->
                        case expr of
                            Mono.MonoVarLocal innerName _ ->
                                resolveDecoderByName registry decoderExprs innerName rest

                            _ ->
                                Nothing

            else
                resolveDecoderByName registry decoderExprs targetName rest


{-| Returns `expr` reified as a decoder, if it can be. Reification can see
through a variable to a decoder expression recorded in the context's
`decoderExprs`. While `bytesFusion.decode` is off nothing is reified, so the
saturated `Bytes.decode` calls that use this stay kernel calls.
-}
resolveDecoderNode : Ctx.Context -> Mono.MonoExpr -> Maybe BFReify.DecoderNode
resolveDecoderNode ctx expr =
    if ctx.ecoConfig.bytesFusion.decode then
        BFReify.reifyDecoder ctx.registry ctx.decoderExprs expr

    else
        Nothing


{-| Generates each of `bindings` in order and maps its name to the value, so
that later code, including expressions inside a fused encoder or decoder, can
refer to it. The mappings are left in the returned context.
-}
compileSkippedBindings : Ctx.Context -> List ( Name.Name, Mono.MonoExpr ) -> ( List MlirOp, Ctx.Context )
compileSkippedBindings ctx bindings =
    case bindings of
        [] ->
            ( [], ctx )

        ( name, expr ) :: rest ->
            let
                exprResult =
                    generateExpr ctx expr

                ctx1 =
                    Ctx.addVarMapping name exprResult.resultVar exprResult.resultType exprResult.ctx

                ( restOps, ctxFinal ) =
                    compileSkippedBindings ctx1 rest
            in
            ( exprResult.ops ++ restOps, ctxFinal )


{-| Returns, outermost first, the bindings of `innermostFirst` (a let chain,
innermost binding first) that `exprs` need, directly or through other needed
bindings.

Of the bindings above a fused encoder, only these are compiled. The others can be what
built the encoder that fusion replaces, such as the list of item encoders
of `sequence (List.map f xs)`, and compiling those would build the unused
encoder at run time.

-}
liveBindings : List Mono.MonoExpr -> List ( Name.Name, Mono.MonoExpr ) -> List ( Name.Name, Mono.MonoExpr )
liveBindings exprs innermostFirst =
    let
        localsOf : Mono.MonoExpr -> Set.Set Name.Name -> Set.Set Name.Name
        localsOf expr acc =
            MonoTraverse.foldExpr
                (\e names ->
                    case e of
                        Mono.MonoVarLocal n _ ->
                            Set.insert n names

                        Mono.MonoTailCall n _ _ ->
                            Set.insert n names

                        Mono.MonoClosure info _ _ ->
                            List.foldl (\( n, _, _ ) ns -> Set.insert n ns) names info.captures

                        Mono.MonoCase _ root _ _ _ ->
                            Set.insert root names

                        Mono.MonoDestruct (Mono.MonoDestructor _ path _) _ _ ->
                            Set.insert (MonoTraverse.pathRoot path) names

                        _ ->
                            names
                )
                acc
                expr
    in
    List.foldl
        (\( name, expr ) ( needed, kept ) ->
            if Set.member name needed then
                ( localsOf expr needed, ( name, expr ) :: kept )

            else
                ( needed, kept )
        )
        ( List.foldl localsOf Set.empty exprs, [] )
        innermostFirst
        |> Tuple.second


{-| Generates a fused encode of `encoderExpr`, or returns `Nothing` when the
configuration's `bytesFusion.enabled` flag is off or the encoder cannot be
reified.

The lets at the head of `encoderExpr` are collected into `accumulated` and
the expression under them is reified, with the collected bindings visible to
reification. On success the bindings that the values left inside the fused
encoder need are compiled first (`liveBindings`, `compileSkippedBindings`), and
the result is the encoded bytes as an `!eco.value`.

-}
tryEncoderFusionWithBindings :
    Ctx.Context
    -> List ( Name.Name, Mono.MonoExpr )
    -> Mono.MonoExpr
    -> Maybe ExprResult
tryEncoderFusionWithBindings ctx accumulated encoderExpr =
    case encoderExpr of
        Mono.MonoLet (Mono.MonoDef innerName innerExpr) innerBody _ ->
            tryEncoderFusionWithBindings ctx
                (( innerName, innerExpr ) :: accumulated)
                innerBody

        _ ->
            let
                localCache : Dict.Dict String Mono.MonoExpr
                localCache =
                    List.foldl
                        (\( n, e ) acc -> Dict.insert n e acc)
                        ctx.decoderExprs
                        accumulated
            in
            case
                if ctx.ecoConfig.bytesFusion.enabled then
                    BFReify.reifyEncoderWith ctx.inlineBodies ctx.registry localCache encoderExpr

                else
                    Nothing
            of
                Just reifiedNodes ->
                    let
                        ( loopLists, nodes ) =
                            BFReify.bindLoopLists reifiedNodes

                        loopOps =
                            BFReify.nodesToOps nodes

                        exprCompiler : BFEmit.ExprCompiler
                        exprCompiler =
                            bfExprCompiler (fusedLetsFromChain accumulated encoderExpr)

                        ( bindingOps, ctxAfterBindings ) =
                            compileSkippedBindings ctx (liveBindings (BFReify.nodeExprs reifiedNodes) accumulated)

                        -- Each list a loop counts at run time, compiled once.
                        ( loopListOps, ctxAfterLists ) =
                            List.foldl
                                (\( name, listExpr ) ( opsAcc, ctxAcc ) ->
                                    let
                                        listResult =
                                            exprCompiler listExpr ctxAcc
                                    in
                                    ( opsAcc ++ listResult.ops
                                    , Ctx.addVarMapping name listResult.resultVar listResult.resultType listResult.ctx
                                    )
                                )
                                ( [], ctxAfterBindings )
                                loopLists

                        ( mlirOps, bufferVar, ctx2 ) =
                            BFEmit.emitFusedEncoder exprCompiler ctxAfterLists loopOps
                    in
                    Just
                        { ops = bindingOps ++ loopListOps ++ mlirOps
                        , resultVar = bufferVar
                        , resultType = Types.ecoValue
                        , ctx = queueSkippedLambdas (encoderExpr :: List.map Tuple.second accumulated) ctx2
                        }

                Nothing ->
                    Nothing


{-| Queues, as pending lambdas, the outermost closures of `exprs`.

Fusion can compile an encoder's item lambdas inline without generating the
closures, but the specializations the monomorphizer made for them stay in the
registry, such as the `List.map` of `sequence (List.map f xs)`. Those name the
lambda as a callee or fast evaluator, so it must still be defined. A lambda
that was also compiled the usual way is queued twice and generated once
(`Lambdas.processLambdaRounds`). Nested closures are left to the body of the
closure around them, which queues them in its own scope.

-}
queueSkippedLambdas : List Mono.MonoExpr -> Ctx.Context -> Ctx.Context
queueSkippedLambdas exprs ctx =
    let
        closuresIn : Mono.MonoExpr -> Dict.Dict String Ctx.PendingLambda -> Dict.Dict String Ctx.PendingLambda
        closuresIn expr acc =
            MonoTraverse.foldExpr
                (\e found ->
                    case e of
                        Mono.MonoClosure info body _ ->
                            Dict.insert (lambdaSymbolOf ctx info.lambdaId)
                                { name = lambdaSymbolOf ctx info.lambdaId
                                , captures = List.map (\( name, capture, _ ) -> ( name, Mono.typeOf capture )) info.captures
                                , params = info.params
                                , body = body
                                , returnType = Mono.typeOf body
                                , siblingMappings = ctx.currentLetSiblings
                                , tailRecSelf = Nothing
                                }
                                found

                        _ ->
                            found
                )
                acc
                expr

        all : Dict.Dict String Ctx.PendingLambda
        all =
            List.foldl closuresIn Dict.empty exprs

        nested : Dict.Dict String Ctx.PendingLambda
        nested =
            Dict.foldl (\_ lambda acc -> closuresIn lambda.body acc) Dict.empty all

        outermost : List Ctx.PendingLambda
        outermost =
            Dict.values (Dict.diff all nested)
    in
    { ctx | pendingLambdas = outermost ++ ctx.pendingLambdas }


{-| Generates a fused encode when `func` applied to `args` is
`Bytes.Encode.encode` (as a global of elm/bytes, or as the kernel
`Bytes.encode`) with one argument, as `tryEncoderFusionWithBindings` does.
Returns `Nothing` for any other call, or when fusion fails.
-}
tryBytesEncodeFusion : Ctx.Context -> Mono.MonoExpr -> List Mono.MonoExpr -> Maybe ExprResult
tryBytesEncodeFusion ctx func args =
    let
        isEncode : Bool
        isEncode =
            case func of
                Mono.MonoVarGlobal _ specId _ ->
                    globalBytesFunction ctx specId == Just "encode"

                Mono.MonoVarKernel _ _ "Bytes" "encode" _ ->
                    True

                _ ->
                    False
    in
    case args of
        [ encoderExpr ] ->
            if isEncode then
                tryEncoderFusionWithBindings ctx [] encoderExpr

            else
                Nothing

        _ ->
            Nothing


{-| Returns `"encode"` when `specId` is a specialization of
`Bytes.Encode.encode` (elm/bytes), `"decode"` when it is one of
`Bytes.Decode.decode`, and `Nothing` otherwise.
-}
globalBytesFunction : Ctx.Context -> Int -> Maybe String
globalBytesFunction ctx specId =
    case Registry.lookupSpecKey specId ctx.registry of
        Just ( Mono.Global (ModuleName.Canonical pkg moduleName) name, _ ) ->
            if pkg == Pkg.bytes && moduleName == "Bytes.Encode" && name == "encode" then
                Just "encode"

            else if pkg == Pkg.bytes && moduleName == "Bytes.Decode" && name == "decode" then
                Just "decode"

            else
                Nothing

        _ ->
            Nothing


{-| Returns the null word of the type `t` if it is nullable.
-}
nullWordOf : Ctx.Context -> Mono.MonoType -> Maybe Mono.NullWord
nullWordOf ctx t =
    Ctx.nullableInfo "Expr.nullWordOf" ctx t |> Maybe.map .nullWord


{-| Generates the call of the kernel `Bytes.decode` with a decoder function and the bytes, whose result `resVar` is a
`Maybe` of type `resultType`. If that type is nullable the kernel is given the null word and returns the value itself.
-}
decodeCall : Ctx.Context -> String -> List ( String, MlirType ) -> Mono.MonoType -> ( List MlirOp, Ctx.Context )
decodeCall ctx resVar args resultType =
    case nullWordOf ctx resultType of
        Just nullWord ->
            let
                ( nullVar, ctx1 ) =
                    Ctx.freshVar ctx

                ( ctx2, nullOp ) =
                    Ops.ecoNullWord ctx1 nullVar nullWord

                ( ctx3, callOp ) =
                    Ops.ecoCallNamed ctx2 resVar "Elm_Kernel_Bytes_decodeNullable" (args ++ [ ( nullVar, Types.ecoValue ) ]) Types.ecoValue
            in
            ( [ nullOp, callOp ], ctx3 )

        Nothing ->
            let
                ( ctx1, callOp ) =
                    Ops.ecoCallNamed ctx resVar "Elm_Kernel_Bytes_decode" args Types.ecoValue
            in
            ( [ callOp ], ctx1 )


{-| Returns the bytes argument of a two-argument kernel `Bytes.decode` call,
found at `expr` or under any number of lets.
-}
findKernelDecodeCall : Mono.MonoExpr -> Maybe Mono.MonoExpr
findKernelDecodeCall expr =
    case expr of
        Mono.MonoCall _ (Mono.MonoVarKernel _ _ "Bytes" "decode" _) args _ _ ->
            case args of
                [ _, bytesExpr ] ->
                    Just bytesExpr

                _ ->
                    Nothing

        Mono.MonoLet _ innerBody _ ->
            findKernelDecodeCall innerBody

        _ ->
            Nothing


{-| Generates a call that supplies all the arguments its callee takes. The
first of these that applies is used: a constructor call built in place
(`tryCtorInline`), a call to the callee's `$psplit` worker (`tryPsplitCall`), a
fused bytes encode (`tryBytesEncodeFusion`), and otherwise
`generateSaturatedCallNoFusion`.
-}
generateSaturatedCall : Ctx.Context -> DirectCallKind -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Mono.CallInfo -> ExprResult
generateSaturatedCall ctx kind func args resultType callInfo =
    case tryCtorInline ctx func args resultType of
        Just inlined ->
            inlined

        Nothing ->
            case tryPsplitCall ctx func args of
                Just migrated ->
                    migrated

                Nothing ->
                    generateSaturatedCallFusionGate ctx kind func args resultType callInfo


{-| Generates a saturated call as a fused bytes encode when it is one, and
through `generateSaturatedCallNoFusion` otherwise.
-}
generateSaturatedCallFusionGate : Ctx.Context -> DirectCallKind -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Mono.CallInfo -> ExprResult
generateSaturatedCallFusionGate ctx kind func args resultType callInfo =
    case () of
        _ ->
            case tryBytesEncodeFusion ctx func args of
                Just fusedResult ->
                    fusedResult

                Nothing ->
                    generateSaturatedCallNoFusion ctx kind func args resultType callInfo


{-| Generates a saturated call to a global that has a `$psplit` worker as a
call to that worker, or returns `Nothing` to leave it an ordinary call.

A `$psplit` worker takes some tuple or constructor parameters as their fields,
one argument per field (see `Context.PsplitInfo`). The call is redirected when the
argument at one such position at least can supply its fields without reading them
from a heap object (`psplitArg`). The fields of the others are read from their
objects here, as the ordinary function would do. With no such argument the
ordinary function, which takes the boxed values, is called.

-}
tryPsplitCall : Ctx.Context -> Mono.MonoExpr -> List Mono.MonoExpr -> Maybe ExprResult
tryPsplitCall ctx func args =
    if Dict.isEmpty ctx.psplitPromoted then
        Nothing

    else
        case func of
            Mono.MonoVarGlobal _ specId _ ->
                case Dict.get specId ctx.psplitPromoted of
                    Just info ->
                        if List.length args == List.length info.paramPlans then
                            let
                                callArgs : List PsplitCallArg
                                callArgs =
                                    List.map2
                                        (\mPlan arg ->
                                            case mPlan of
                                                Just plan ->
                                                    PsplitPromoted plan (Maybe.withDefault (PsplitBoxed arg) (psplitArg ctx plan arg))

                                                Nothing ->
                                                    PsplitPlain arg
                                        )
                                        info.paramPlans
                                        args

                                inPieces : PsplitCallArg -> Bool
                                inPieces callArg =
                                    case callArg of
                                        PsplitPromoted _ (PsplitBoxed _) ->
                                            False

                                        PsplitPromoted _ _ ->
                                            True

                                        PsplitPlain _ ->
                                            False
                            in
                            if List.any inPieces callArgs then
                                Just (emitPsplitCall ctx specId callArgs)

                            else
                                Nothing

                        else
                            Nothing

                    Nothing ->
                        Nothing

            _ ->
                Nothing


{-| One argument of a call to a `$psplit` worker: an argument passed as it is,
or one supplying the slots of a promoted parameter's `SlotPlan`.
-}
type PsplitCallArg
    = PsplitPlain Mono.MonoExpr
    | PsplitPromoted Ctx.SlotPlan PsplitArg


{-| How an argument supplies the slots of a promoted parameter: read from the object
of an expression with `PsplitBoxed`, and otherwise without a heap read
(`psplitArg`), as `PsplitElements`, the elements of a tuple literal or
the arguments of a constructor call, one per slot; as `PsplitSretCall`, the
results of a call to a global's `$sret` worker with these arguments; as
`PsplitSlots`, the slots of a variable already held as slots; or as
`PsplitAggVar`, a variable holding a value aggregate.
-}
type PsplitArg
    = PsplitElements (List Mono.MonoExpr)
    | PsplitSretCall Int (List Mono.MonoExpr) Ctx.SretInfo
    | PsplitSlots (List ( String, MlirType ))
    | PsplitAggVar Name.Name
    | PsplitBoxed Mono.MonoExpr


{-| Returns how `arg` can supply the slots of `plan` without a heap read, or
`Nothing` when it cannot: a tuple literal of the plan's arity; a call to the
constructor the plan splits with one argument per field; a call to a global
whose `$sret` worker returns exactly the plan's tuple slots; a variable
already held as slots of the plan's types; or a variable holding a value
aggregate of the plan's type.
-}
psplitArg : Ctx.Context -> Ctx.SlotPlan -> Mono.MonoExpr -> Maybe PsplitArg
psplitArg ctx plan arg =
    case arg of
        Mono.MonoTupleCreate _ es _ ->
            case plan.spec of
                Ctx.SplitTuple layout ->
                    if Mono.tupleArity es == Mono.tupleArity layout.elements then
                        Just (PsplitElements (Mono.tupleToList es))

                    else
                        Nothing

                _ ->
                    Nothing

        Mono.MonoCall _ (Mono.MonoVarGlobal _ sid _) cargs _ _ ->
            case ( plan.spec, Kv.get sid ctx.ctorBySpec ) of
                ( Ctx.SplitCtor clayout, Just shape ) ->
                    if shape.name == clayout.name && List.length cargs == List.length clayout.fields then
                        Just (PsplitElements cargs)

                    else
                        Nothing

                _ ->
                    case ( plan.spec, Kv.get sid ctx.sretPromoted ) of
                        ( Ctx.SplitTuple _, Just sinfo ) ->
                            if Mono.tupleToList sinfo.slotTypes == plan.slotTypes then
                                Just (PsplitSretCall sid cargs sinfo)

                            else
                                Nothing

                        _ ->
                            Nothing

        Mono.MonoVarLocal v _ ->
            case Dict.get v ctx.splitAggParams of
                Just entry ->
                    if List.map Tuple.second entry.slots == plan.slotTypes then
                        Just (PsplitSlots entry.slots)

                    else
                        Nothing

                Nothing ->
                    case Dict.get v ctx.varMappings of
                        Just vi ->
                            if vi.mlirType == psplitAggType plan then
                                Just (PsplitAggVar v)

                            else
                                Nothing

                        Nothing ->
                            Nothing

        _ ->
            Nothing


{-| Returns the value-aggregate type, tuple or constructor, whose fields are
the plan's slots.
-}
psplitAggType : Ctx.SlotPlan -> MlirType
psplitAggType plan =
    case plan.spec of
        Ctx.SplitTuple _ ->
            Ops.aggTupleType plan.slotTypes

        Ctx.SplitCtor _ ->
            Ops.aggCustomType plan.slotTypes


{-| Generates the call to the `$psplit` worker of `specId`: each promoted
argument contributes its slots (`emitPsplitSlotArg`), and every other argument
is coerced to the ABI of the matching parameter in the function's signature.
The result has the ABI of the signature's return type.
-}
emitPsplitCall : Ctx.Context -> Int -> List PsplitCallArg -> ExprResult
emitPsplitCall ctx specId callArgs =
    let
        funcName =
            specIdToFuncName ctx.registry specId

        sig =
            Ctx.signatureOf specId ctx

        sigParamAbi idx =
            List.head (List.drop idx sig.paramTypes)
                |> Maybe.map Types.monoTypeToAbi

        ( opsRev, operandsRev, ctxA ) =
            List.foldl
                (\( idx, callArg ) ( opsAcc, argsAcc, ctxAcc ) ->
                    case callArg of
                        PsplitPlain arg ->
                            let
                                r =
                                    generateExpr ctxAcc arg

                                ( coOps, fv, ctxCo ) =
                                    case sigParamAbi idx of
                                        Just abiTy ->
                                            coerceResultToType r.ctx r.resultVar r.resultType abiTy

                                        Nothing ->
                                            ( [], r.resultVar, r.ctx )

                                fvTy =
                                    Maybe.withDefault r.resultType (sigParamAbi idx)
                            in
                            ( List.reverse (r.ops ++ coOps) ++ opsAcc, ( fv, fvTy ) :: argsAcc, ctxCo )

                        PsplitPromoted plan parg ->
                            let
                                ( sOps, slotPairs, ctxS ) =
                                    emitPsplitSlotArg ctxAcc plan parg
                            in
                            ( List.reverse sOps ++ opsAcc, List.reverse slotPairs ++ argsAcc, ctxS )
                )
                ( [], [], ctx )
                (List.indexedMap Tuple.pair callArgs)

        returnAbi =
            Types.monoTypeToAbi sig.returnType

        ( resultVar, ctxB ) =
            Ctx.freshVar ctxA

        ( ctxC, callOp ) =
            Ops.ecoCallNamed ctxB resultVar (funcName ++ "$psplit") (List.reverse operandsRev) returnAbi
    in
    { ops = List.reverse opsRev ++ [ callOp ]
    , resultVar = resultVar
    , resultType = returnAbi
    , ctx = ctxC
    }


{-| Generates the slot values an argument supplies for one promoted parameter,
as `psplitArg` classified it: the elements of a literal or constructor call,
each coerced to its slot type; the results of a `$sret` call; the slots of a
variable already held as slots; projections from a value-aggregate
variable; or projections from the object of any other expression.
-}
emitPsplitSlotArg : Ctx.Context -> Ctx.SlotPlan -> PsplitArg -> ( List MlirOp, List ( String, MlirType ), Ctx.Context )
emitPsplitSlotArg ctx plan parg =
    let
        inlineElements es =
            List.foldl
                (\( e, slotTy ) ( opsAcc, pairsAcc, ctxAcc ) ->
                    let
                        r =
                            generateExpr ctxAcc e

                        ( co, fv, ctxC ) =
                            coerceResultToType r.ctx r.resultVar r.resultType slotTy
                    in
                    ( opsAcc ++ r.ops ++ co, pairsAcc ++ [ ( fv, slotTy ) ], ctxC )
                )
                ( [], [], ctx )
                (List.map2 Tuple.pair es plan.slotTypes)
    in
    case parg of
        PsplitElements es ->
            inlineElements es

        PsplitSretCall sid cargs sinfo ->
            let
                ( ops, pairs, ctx1 ) =
                    emitSretCallMulti ctx sid cargs sinfo
            in
            ( ops, Mono.tupleToList pairs, ctx1 )

        PsplitSlots slots ->
            ( [], slots, ctx )

        PsplitAggVar v ->
            let
                ( varName, varTy ) =
                    Ctx.lookupVar ctx v

                -- The value has no slots but those of the split.
                kinds =
                    Ops.projectionLayout ctx (\_ -> List.map Types.mlirTypeToKind plan.slotTypes)

                ( opsRev, pairsRev, ctxOut ) =
                    List.foldl
                        (\( idx, slotTy ) ( oa, pa, ca ) ->
                            let
                                ( pv, ca1 ) =
                                    Ctx.freshVar ca

                                ( ca2, projOp ) =
                                    case plan.spec of
                                        Ctx.SplitTuple layout ->
                                            if Mono.tupleArity layout.elements == 2 then
                                                Ops.ecoProjectTuple2Agg ca1 pv idx kinds slotTy ( varName, varTy )

                                            else
                                                Ops.ecoProjectTuple3Agg ca1 pv idx kinds slotTy ( varName, varTy )

                                        Ctx.SplitCtor _ ->
                                            Ops.ecoProjectCustomAgg ca1 pv idx kinds slotTy ( varName, varTy )
                            in
                            ( projOp :: oa, ( pv, slotTy ) :: pa, ca2 )
                        )
                        ( [], [], ctx )
                        (List.indexedMap Tuple.pair plan.slotTypes)
            in
            ( List.reverse opsRev, List.reverse pairsRev, ctxOut )

        PsplitBoxed arg ->
            let
                r =
                    generateExpr ctx arg

                ( coerceOps, boxedVar, ctxB ) =
                    coerceResultToType r.ctx r.resultVar r.resultType Types.ecoValue

                -- A split has one slot per field: these kinds are the whole object's.
                kinds =
                    Ops.projectionLayout ctx (\_ -> List.map Types.mlirTypeToKind plan.slotTypes)

                ( opsRev, pairsRev, ctxOut ) =
                    List.foldl
                        (\( idx, slotTy ) ( oa, pa, ca ) ->
                            let
                                ( pv, ca1 ) =
                                    Ctx.freshVar ca

                                ( ca2, projOp ) =
                                    case plan.spec of
                                        Ctx.SplitTuple layout ->
                                            if Mono.tupleArity layout.elements == 2 then
                                                Ops.ecoProjectTuple2 ca1 pv idx kinds slotTy boxedVar

                                            else
                                                Ops.ecoProjectTuple3 ca1 pv idx kinds slotTy boxedVar

                                        Ctx.SplitCtor _ ->
                                            Ops.ecoProjectCustom ca1 pv idx kinds slotTy boxedVar
                            in
                            ( projOp :: oa, ( pv, slotTy ) :: pa, ca2 )
                        )
                        ( [], [], ctxB )
                        (List.indexedMap Tuple.pair plan.slotTypes)
            in
            ( r.ops ++ coerceOps ++ List.reverse opsRev, List.reverse pairsRev, ctxOut )


{-| Generates a saturated call to a constructor with fields in the caller, instead
of a call to the constructor's function.

The field constructor of a nullable type is tried first, whatever the
configuration: its value is its argument, so nothing is allocated for it. Any
other constructor is built in place only while the `ctorInline` flag is on
(`tryCtorInlineHeap`). Returns `Nothing` for any other call.

-}
tryCtorInline : Ctx.Context -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Maybe ExprResult
tryCtorInline ctx func args resultType =
    case nullableValueCall ctx func args resultType of
        Just arg ->
            Just (generateNullableValue ctx arg)

        Nothing ->
            tryCtorInlineHeap ctx func args resultType


{-| Returns the argument of a saturated call to the field constructor of a
nullable type, such as `Just x` of a `Maybe` whose values need no box of their
own, and `Nothing` for any other call. The value of such a call is the argument
itself.
-}
nullableValueCall : Ctx.Context -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Maybe Mono.MonoExpr
nullableValueCall ctx func args resultType =
    -- The type lookup last: most calls are not of a one-field constructor.
    case ( func, args ) of
        ( Mono.MonoVarGlobal _ specId _, [ arg ] ) ->
            case Kv.get specId ctx.ctorBySpec of
                Just shape ->
                    case Ctx.nullableInfo "Expr.nullableValueCall" ctx resultType of
                        Just info ->
                            if shape.name == info.valueCtor then
                                Just arg

                            else
                                Nothing

                        Nothing ->
                            Nothing

                Nothing ->
                    Nothing

        _ ->
            Nothing


{-| Generates the value of a nullable type's field constructor applied to
`arg`: `arg` itself, as an `!eco.value` (a Bool is boxed to its constant).
-}
generateNullableValue : Ctx.Context -> Mono.MonoExpr -> ExprResult
generateNullableValue ctx arg =
    let
        argResult =
            generateExpr ctx arg

        ( coerceOps, var, ctx1 ) =
            coerceResultToType argResult.ctx argResult.resultVar argResult.resultType Types.ecoValue
    in
    { ops = argResult.ops ++ coerceOps
    , resultVar = var
    , resultType = Types.ecoValue
    , ctx = ctx1
    }


{-| Generates a saturated call to a constructor with fields in place, when the
configuration's `ctorInline` flag is on. A constructor of a tagged union is
built by `generateTaggedCreate`, which makes no object for the constructor when it is
represented by its field alone; any other is allocated on the heap by
`generateCustomCreateHeap`.

Returns `Nothing` for a call whose result is a function, for a constructor
without fields, and for any other callee.

-}
tryCtorInlineHeap : Ctx.Context -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Maybe ExprResult
tryCtorInlineHeap ctx func args resultType =
    if not ctx.ecoConfig.ctorInline then
        Nothing

    else if isFunctionMonoType resultType then
        Nothing

    else
        case func of
            Mono.MonoVarGlobal _ specId _ ->
                case Kv.get specId ctx.ctorBySpec of
                    Just shape ->
                        if
                            (List.length args == List.length shape.fieldTypes)
                                && not (List.isEmpty args)
                        then
                            case Ctx.tagFormOf "Expr.tryCtorInlineHeap" ctx resultType shape.name of
                                Just ( index, form ) ->
                                    Just (generateTaggedCreate ctx shape args index form)

                                Nothing ->
                                    Just (generateCustomCreateHeap ctx shape args)

                        else
                            Nothing

                    Nothing ->
                        Nothing

            _ ->
                Nothing


{-| Generates a saturated call, first as a `Hash.hashed` whose argument has a
spine or calls a function with a `$hashed` worker (`tryHashedSpineCall`), and
otherwise through `generateSaturatedCallPlain`.
-}
generateSaturatedCallNoFusion : Ctx.Context -> DirectCallKind -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Mono.CallInfo -> ExprResult
generateSaturatedCallNoFusion ctx kind func args resultType callInfo =
    case tryHashedSpineCall ctx func args resultType callInfo of
        Just result ->
            result

        Nothing ->
            generateSaturatedCallPlain ctx kind func args resultType callInfo


{-| Generates `Hash.hashed arg` when `hashedSpine` and `hashIntrinsic` are on and
the call can be moved closer to where `arg` is built, and returns `Nothing` for
any other call.

When `arg` is a call to a function with a `$hashed` worker
(`HashedSpine.promotedCallee`), the worker is called instead, and returns the
`Hashed` itself. Otherwise, when `HashedSpine.worthPushing` says so, the call is
pushed through the lets and branches of `arg` to its leaves, and the resulting
expression is generated. Its leaves are `Hash.hashed` calls of their own, which
are not pushed again because a leaf has no branches.

-}
tryHashedSpineCall : Ctx.Context -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Mono.CallInfo -> Maybe ExprResult
tryHashedSpineCall ctx func args resultType callInfo =
    if ctx.ecoConfig.hashIntrinsic && ctx.ecoConfig.hashedSpine then
        case ( func, args ) of
            ( Mono.MonoVarKernel region _ "FNV" "hashed" _, [ arg ] ) ->
                case ( HashedSpine.promotedCallee ctx.hashedPromoted arg, arg ) of
                    ( Just specId, Mono.MonoCall _ _ calleeArgs _ _ ) ->
                        Just (generateHashedWorkerCall ctx specId calleeArgs)

                    _ ->
                        if HashedSpine.worthPushing ctx.ctorBySpec ctx.hashedPromoted arg then
                            Just
                                (generateExpr ctx
                                    (HashedSpine.push
                                        { region = region, func = func, resultType = resultType, callInfo = callInfo }
                                        arg
                                    )
                                )

                        else
                            Nothing

            _ ->
                Nothing

    else
        Nothing


{-| Generates a call to the `$hashed` worker of `specId` with `args`: the
arguments boxed to the function's signature, as for a call to the function
itself, and a result that is already a `Hashed` view, `!eco.value`.
-}
generateHashedWorkerCall : Ctx.Context -> Mono.SpecId -> List Mono.MonoExpr -> ExprResult
generateHashedWorkerCall ctx specId args =
    let
        ( argOps, argsWithTypes, ctx1 ) =
            generateExprListTyped ctx args

        sig : Ctx.FuncSignature
        sig =
            Ctx.signatureOf specId ctx

        ( boxOps, argVarPairs, ctx2 ) =
            boxToMatchSignatureTyped ctx1 argsWithTypes sig.paramTypes

        ( resultVar, ctx3 ) =
            Ctx.freshVar ctx2

        ( ctx4, callOp ) =
            Ops.ecoCallNamed ctx3 resultVar (specIdToFuncName ctx.registry specId ++ "$hashed") argVarPairs Types.ecoValue
    in
    { ops = argOps ++ boxOps ++ [ callOp ]
    , resultVar = resultVar
    , resultType = Types.ecoValue
    , ctx = ctx4
    }


{-| Generates a call that supplies all its callee's arguments, by the shape of
the callee.

A global is first checked against a few elm/bytes functions.
`Bytes.Encode.encode` becomes a call to the kernel symbol
`Elm_Kernel_Bytes_encode`: a fused encode was already tried, by
`generateSaturatedCallFusionGate`. `Bytes.Decode.decode` becomes a fused decode
when the decoder reifies (`resolveDecoderNode`), and otherwise a call to
`Elm_Kernel_Bytes_decode` with field 0 of the `Decoder` value, its inner
function, because that is what the kernel takes. A global of elm/core can become a
callback op (`generateArrayTemplate`), or an intrinsic when `KernelIntrinsics`
recognises it and `gateIntrinsic` admits it. Otherwise a global is an `eco.call` to its
function; arguments are converted by `boxToMatchSignatureTyped` and the call is typed by
the signature's return type.

Some kernels have code of their own here:

  - `Basics.logBase` becomes two `eco.float.log` ops and a division.
  - `Debug.log` becomes an `eco.dbg` op on the label and the value, naming the
    types of both. An Int, Float or Char is logged unboxed, and any other
    value is boxed for the op. The call's value is the argument as it was
    generated, before boxing, so it keeps its SSA type.
  - `Debug.toString` becomes a call to `Elm_Kernel_Debug_toString_typed` with the
    value and its type id, or to a variant of it that takes an Int, Float or
    Char unboxed.
  - `Bytes.encode` calls its kernel symbol, and `Bytes.decode` is fused when
    possible, as for the globals, and otherwise calls its kernel symbol.
  - The value hash kernels `FNV.hash`, `FNV.hashed` and `FNV.value` become ops
    where that is possible and `hashIntrinsic` is on.
  - `Dynamic.from` and `Dynamic.witnessFor` of the `Eco` prefix are also given the
    id of a type (`generateDynamicTypedCall`).
  - `VirtualDom.lazy` to `lazy8` capture their arguments in a thunk
    (`generateLazyThunk`).

A call of a kernel that takes a callback can become a callback op
(`generateArrayTemplate`). Any other kernel is an intrinsic when admitted, and
otherwise an `eco.call` to the symbol `Context.registerKernelInstance` chooses for
its argument and result types. Its result type is the kernel ABI's, except where
the call's own result type selects a variant of the kernel
(`KernelAbi.callInstanceResultType`).

A local variable or any other callee expression is applied by `eco.papExtend`,
ordinarily stage by stage as in `generateClosureApplication`, and its value has
the ABI type of `resultType`. A call to a global or kernel is not coerced: its
value has the type of what it calls.

-}
generateSaturatedCallPlain : Ctx.Context -> DirectCallKind -> Mono.MonoExpr -> List Mono.MonoExpr -> Mono.MonoType -> Mono.CallInfo -> ExprResult
generateSaturatedCallPlain ctx kind func args resultType callInfo =
    case func of
        Mono.MonoVarGlobal _ specId funcType ->
            let
                ( argOps, argsWithTypes, ctx1 ) =
                    generateExprListTyped ctx args

                argTypes : List Mono.MonoType
                argTypes =
                    List.map Mono.typeOf args

                maybeCoreInfo : Maybe ( String, String )
                maybeCoreInfo =
                    case Registry.lookupSpecKey specId ctx.registry of
                        Just ( Mono.Global (ModuleName.Canonical pkg moduleName) name, _ ) ->
                            if pkg == Pkg.core then
                                Just ( coreIntrinsicHome moduleName, name )

                            else
                                Nothing

                        Just ( Mono.Accessor _, _ ) ->
                            Nothing

                        Nothing ->
                            Nothing
            in
            case ( globalBytesFunction ctx specId, List.map2 Tuple.pair args argsWithTypes ) of
                ( Just "encode", [ _ ] ) ->
                    let
                        sig : Ctx.FuncSignature
                        sig =
                            Ctx.kernelFuncSignatureFromType funcType

                        ( boxOps, argVarPairs, ctx1b ) =
                            boxToMatchSignatureTyped ctx1 argsWithTypes sig.paramTypes

                        ( resVar, ctx2 ) =
                            Ctx.freshVar ctx1b

                        kernelName : String
                        kernelName =
                            "Elm_Kernel_Bytes_encode"

                        callResultType =
                            Types.monoTypeToAbi sig.returnType

                        ( ctx3, callOp ) =
                            Ops.ecoCallNamed ctx2 resVar kernelName argVarPairs callResultType
                    in
                    { ops = argOps ++ boxOps ++ [ callOp ]
                    , resultVar = resVar
                    , resultType = callResultType
                    , ctx = ctx3
                    }

                ( Just "decode", [ ( decoderExpr, decoderArg ), ( _, bytesArg ) ] ) ->
                    case resolveDecoderNode ctx decoderExpr of
                        Just decoderNode ->
                            let
                                decoderOps =
                                    BFReify.decoderNodeToOps decoderNode

                                exprCompiler : BFEmit.ExprCompiler
                                exprCompiler =
                                    bfExprCompiler (Dict.union (fusedLetsFromExprs args) (decoderLets ctx decoderExpr))

                                ( mlirOps, resultVar, ctx2 ) =
                                    BFEmit.emitFusedDecoder (nullWordOf ctx resultType) exprCompiler ctx1 (Tuple.first bytesArg) decoderOps
                            in
                            { ops = argOps ++ mlirOps
                            , resultVar = resultVar
                            , resultType = Types.ecoValue
                            , ctx = ctx2
                            }

                        Nothing ->
                            -- The kernel takes the function inside the
                            -- Decoder, not the Decoder, so field 0 is
                            -- projected out of it here.
                            let
                                ( decoderBoxOps, decoderVar, ctx1a ) =
                                    boxArgToAbi ctx1 decoderArg Mono.MUnit

                                ( bytesBoxOps, bytesVarPair, ctx1b ) =
                                    boxArgToAbi ctx1a bytesArg Mono.MUnit

                                ( innerVar, ctx1c ) =
                                    Ctx.freshVar ctx1b

                                ( ctx1d, projectOp ) =
                                    -- A Decoder has one field, which is boxed.
                                    Ops.ecoProjectCustom ctx1c innerVar 0 (Ops.projectionLayout ctx1c (\_ -> [ 0 ])) Types.ecoValue (Tuple.first decoderVar)

                                kernelArgPairs : List ( String, MlirType )
                                kernelArgPairs =
                                    [ ( innerVar, Types.ecoValue ), bytesVarPair ]

                                ( resVar, ctx2 ) =
                                    Ctx.freshVar ctx1d

                                callResultType =
                                    Types.ecoValue

                                ( callOps, ctx3 ) =
                                    decodeCall ctx2 resVar kernelArgPairs resultType
                            in
                            { ops = argOps ++ decoderBoxOps ++ bytesBoxOps ++ (projectOp :: callOps)
                            , resultVar = resVar
                            , resultType = callResultType
                            , ctx = ctx3
                            }

                _ ->
                    case maybeCoreInfo |> Maybe.andThen (\( kHome, kName ) -> generateArrayTemplate ctx1 argOps kHome kName args argsWithTypes resultType callInfo) of
                        Just templateResult ->
                            templateResult

                        Nothing ->
                            let
                                maybeIntrinsic =
                                    maybeCoreInfo
                                        |> Maybe.andThen
                                            (\( moduleName, name ) ->
                                                admittedIntrinsic ctx1 moduleName name argTypes argsWithTypes resultType
                                            )
                            in
                            case maybeIntrinsic of
                                Just intrinsic ->
                                    generateIntrinsic ctx1 argOps argTypes intrinsic

                                Nothing ->
                                    let
                                        funcName : String
                                        funcName =
                                            specIdToFuncName ctx.registry specId

                                        sig : Ctx.FuncSignature
                                        sig =
                                            Ctx.signatureOf specId ctx

                                        ( boxOps, argVarPairs, ctx1b ) =
                                            boxToMatchSignatureTyped ctx1 argsWithTypes sig.paramTypes

                                        ( resultVar, ctx2 ) =
                                            Ctx.freshVar ctx1b

                                        resultMlirType =
                                            Types.monoTypeToAbi sig.returnType

                                        ( ctx3, callOp ) =
                                            Ops.ecoCallNamed ctx2 resultVar funcName argVarPairs resultMlirType
                                    in
                                    { ops = argOps ++ boxOps ++ [ callOp ]
                                    , resultVar = resultVar
                                    , resultType = resultMlirType
                                    , ctx = ctx3
                                    }

        Mono.MonoVarKernel kernelRegion kernelPrefix home name funcType ->
            let
                ( argOps, argsWithTypes, ctx1 ) =
                    generateExprListTyped ctx args

                argTypes : List Mono.MonoType
                argTypes =
                    List.map Mono.typeOf args

                -- The kernel call itself, or the intrinsic it is admitted as.
                genericKernelCall () =
                    case admittedIntrinsic ctx1 home name argTypes argsWithTypes resultType of
                        Just intrinsic ->
                            generateIntrinsic ctx1 argOps argTypes intrinsic

                        Nothing ->
                            let
                                policy : KernelAbi.KernelBackendAbiPolicy
                                policy =
                                    KernelAbi.kernelBackendAbiPolicy
                            in
                            case policy of
                                KernelAbi.ElmDerived ->
                                    -- The declared ABI and boxToMatchSignatureTyped
                                    -- both come from monoTypeToAbi of the same
                                    -- types, so the arguments match the declaration.
                                    let
                                        elmSig : Ctx.FuncSignature
                                        elmSig =
                                            Ctx.kernelFuncSignatureFromType funcType

                                        -- A boxed type-variable parameter that the call gives an
                                        -- Int, Float or Char can select the variant that takes it
                                        -- unboxed (KernelAbi.callInstanceArgTypes).
                                        key0 : KernelAbi.KernelInstanceKey
                                        key0 =
                                            { prefix = kernelPrefix
                                            , home = home
                                            , name = name
                                            , argTypes = elmSig.paramTypes
                                            , resultType = KernelAbi.callInstanceResultType home name elmSig.returnType resultType
                                            }

                                        keyArgs : List Mono.MonoType
                                        keyArgs =
                                            if List.length argTypes > List.length elmSig.paramTypes then
                                                kernelOverApplied home name (List.length argTypes) (List.length elmSig.paramTypes) ctx

                                            else
                                                KernelAbi.callInstanceArgTypes key0 argTypes

                                        ( boxOps, argVarPairs, ctx1b ) =
                                            boxToMatchSignatureTyped ctx1 argsWithTypes keyArgs

                                        instanceKey : KernelAbi.KernelInstanceKey
                                        instanceKey =
                                            { key0 | argTypes = keyArgs }

                                        ( instanceAbi, ctx1c ) =
                                            Ctx.registerKernelInstance instanceKey ctx1b

                                        ( resVar, ctx2 ) =
                                            Ctx.freshVar ctx1c

                                        kernelName : String
                                        kernelName =
                                            instanceAbi.symbolName

                                        resultMlirType : MlirType
                                        resultMlirType =
                                            instanceAbi.abiResultType

                                        ( ctx3, callOp ) =
                                            Ops.ecoCallNamed ctx2 resVar kernelName argVarPairs resultMlirType
                                    in
                                    { ops = argOps ++ boxOps ++ [ callOp ]
                                    , resultVar = resVar
                                    , resultType = resultMlirType
                                    , ctx = ctx3
                                    }
            in
            case ( home, name, List.map2 Tuple.pair args argsWithTypes ) of
                ( "Basics", "logBase", [ ( _, ( baseVar, baseType ) ), ( _, ( xVar, xType ) ) ] ) ->
                    let
                        ( unboxBaseOps, unboxedBaseVar, ctx1a ) =
                            if Types.isEcoValueType baseType then
                                Intrinsics.unboxToType ctx1 baseVar F64

                            else
                                ( [], baseVar, ctx1 )

                        ( unboxXOps, unboxedXVar, ctx1b ) =
                            if Types.isEcoValueType xType then
                                Intrinsics.unboxToType ctx1a xVar F64

                            else
                                ( [], xVar, ctx1a )

                        ( logXVar, ctx2 ) =
                            Ctx.freshVar ctx1b

                        ( logBaseVar, ctx3 ) =
                            Ctx.freshVar ctx2

                        ( resVar, ctx4 ) =
                            Ctx.freshVar ctx3

                        ( ctx5, logXOp ) =
                            Ops.ecoUnaryOp ctx4 "eco.float.log" logXVar ( unboxedXVar, F64 ) F64

                        ( ctx6, logBaseOp ) =
                            Ops.ecoUnaryOp ctx5 "eco.float.log" logBaseVar ( unboxedBaseVar, F64 ) F64

                        ( ctx7, divOp ) =
                            Ops.ecoBinaryOp ctx6 "eco.float.div" resVar ( logXVar, F64 ) ( logBaseVar, F64 ) F64
                    in
                    { ops = argOps ++ unboxBaseOps ++ unboxXOps ++ [ logXOp, logBaseOp, divOp ]
                    , resultVar = resVar
                    , resultType = Types.ecoFloat
                    , ctx = ctx7
                    }

                ( "Debug", "log", [ ( _, ( labelVar, _ ) ), ( valueExpr, ( valueVar, valueType ) ) ] ) ->
                    let
                        valueMonoType : Mono.MonoType
                        valueMonoType =
                            Maybe.withDefault (Mono.typeOf valueExpr) callInfo.printType

                        ( labelTypeId, ctx1a_ ) =
                            Ctx.getOrCreateTypeIdForMonoType Mono.MString ctx1

                        ( typeId, ctx1b ) =
                            Ctx.getOrCreateTypeIdForMonoType valueMonoType ctx1a_

                        -- An Int, Float or Char is logged unboxed: the lowering passes its
                        -- slot kind with the type id. Any other value is boxed.
                        ( boxOps, ( boxedValueVar, loggedType ), ctx1c ) =
                            case rawPrimitiveSuffix valueType of
                                Just _ ->
                                    ( [], ( valueVar, valueType ), ctx1b )

                                Nothing ->
                                    let
                                        ( ops_, v_, c_ ) =
                                            boxIfUnboxed ctx1b valueVar valueType
                                    in
                                    ( ops_, ( v_, Types.ecoValue ), c_ )

                        ( ctx2, dbgOp ) =
                            Ops.mlirOp ctx1c "eco.dbg"
                                |> Ops.opBuilder.withOperands [ labelVar, boxedValueVar ]
                                |> Ops.opBuilder.withAttrs
                                    (Dict.fromList
                                        [ ( "_operand_types"
                                          , ArrayAttr Nothing [ TypeAttr Types.ecoValue, TypeAttr loggedType ]
                                          )
                                        , if Ctx.typeDescsOn ctx1c then
                                            -- The descriptors' symbols, not numbers.
                                            ( "arg_types"
                                            , ArrayAttr Nothing
                                                [ Ctx.typeIdAttr ctx1c labelTypeId
                                                , Ctx.typeIdAttr ctx1c typeId
                                                ]
                                            )

                                          else
                                            ( "arg_type_ids"
                                            , ArrayAttr (Just I64)
                                                [ IntAttr Nothing labelTypeId
                                                , IntAttr Nothing typeId
                                                ]
                                            )
                                        ]
                                    )
                                |> Ops.opBuilder.build
                    in
                    { ops = argOps ++ boxOps ++ [ dbgOp ]
                    , resultVar = valueVar
                    , resultType = valueType
                    , ctx = ctx2
                    }

                ( "FNV", "hashed", [ ( _, ( valueVar, _ ) ) ] ) ->
                    -- Hash.hashed of a constructor built here is that object with a hash
                    -- slot, seen through a view, so no wrapper is allocated. For any
                    -- other argument the kernel is called.
                    case ( ctx1.ecoConfig.hashIntrinsic, generateHashedConstruct ctx1 argOps valueVar ) of
                        ( True, Just result ) ->
                            result

                        _ ->
                            genericKernelCall ()

                ( "FNV", "hash", [ ( valueExpr, ( valueVar, valueType ) ) ] ) ->
                    -- eco/system's value hash (Hash.hash, FNV.hash). An FNV.hash used as
                    -- a function value is not a call, and still names the kernel.
                    if ctx1.ecoConfig.hashIntrinsic then
                        generateHashOp ctx1 argOps valueExpr valueVar valueType

                    else
                        genericKernelCall ()

                ( "FNV", "value", [ ( _, ( hashedVar, hashedType ) ) ] ) ->
                    -- Hash.value, read inline. A Hashed holds an Int, Float or Char
                    -- unboxed, and the op reads it unboxed at such a result type. At a
                    -- type-variable result only the Hashed itself knows the kind, so the
                    -- kernel is called, which boxes such a value.
                    let
                        resAbi : MlirType
                        resAbi =
                            Types.monoTypeToAbi resultType

                        isTypeVariable : Bool
                        isTypeVariable =
                            case resultType of
                                Mono.MVar _ Mono.CEcoValue ->
                                    True

                                _ ->
                                    False
                    in
                    if ctx1.ecoConfig.hashIntrinsic && Types.isEcoValueType hashedType && not isTypeVariable then
                        let
                            opResultType : MlirType
                            opResultType =
                                if Types.isUnboxable resAbi then
                                    resAbi

                                else
                                    Types.ecoValue

                            ( resVar, ctx2 ) =
                                Ctx.freshVar ctx1

                            ( ctx3, valueOp ) =
                                Ops.ecoUnaryOp ctx2 "eco.hashed.value" resVar ( hashedVar, Types.ecoValue ) opResultType
                        in
                        { ops = argOps ++ [ valueOp ]
                        , resultVar = resVar
                        , resultType = opResultType
                        , ctx = ctx3
                        }

                    else
                        genericKernelCall ()

                ( "Dynamic", "from", [ ( _, ( valueVar, valueType ) ) ] ) ->
                    -- eco/experimental's Dynamic: the kernel gets the id of the type the
                    -- value had before wrapper erasure, which
                    -- Monomorphize.DynamicTypes put in printType.
                    if kernelPrefix == "Eco" then
                        generateDynamicTypedCall ctx1 argOps "Eco_Kernel_Dynamic_from_typed" callInfo.printType valueVar valueType

                    else
                        genericKernelCall ()

                ( "Dynamic", "witnessFor", [ ( _, ( unitVar, unitType ) ) ] ) ->
                    -- The id of the witnessed type, from printType likewise.
                    if kernelPrefix == "Eco" then
                        generateDynamicTypedCall ctx1 argOps "Eco_Kernel_Dynamic_witnessFor_typed" callInfo.printType unitVar unitType

                    else
                        genericKernelCall ()

                ( "Debug", "toString", [ ( valueExpr, ( valueVar, valueType ) ) ] ) ->
                    -- The type id lets the typed kernel print constructor names. A
                    -- Debug.toString used as a function value names the one-parameter
                    -- kernel Elm_Kernel_Debug_toString instead.
                    let
                        valueMonoType : Mono.MonoType
                        valueMonoType =
                            Maybe.withDefault (Mono.typeOf valueExpr) callInfo.printType

                        ( typeId, ctx1b ) =
                            Ctx.getOrCreateTypeIdForMonoType valueMonoType ctx1

                        rawSuffix : Maybe String
                        rawSuffix =
                            rawPrimitiveSuffix valueType

                        ( boxOps, ( boxedValueVar, calleeValueType ), ctx1c ) =
                            case rawSuffix of
                                Just _ ->
                                    ( [], ( valueVar, valueType ), ctx1b )

                                Nothing ->
                                    let
                                        ( ops_, v_, c_ ) =
                                            boxIfUnboxed ctx1b valueVar valueType
                                    in
                                    ( ops_, ( v_, Types.ecoValue ), c_ )

                        ( typeIdVar, ctx2a ) =
                            Ctx.freshVar ctx1c

                        ( ctx2b, typeIdOp ) =
                            Ops.arithConstantTypeId ctx2a typeIdVar typeId

                        ( resultVar, ctx2c ) =
                            Ctx.freshVar ctx2b

                        ( ctx2d, callOp ) =
                            Ops.ecoCallNamed ctx2c
                                resultVar
                                ("Elm_Kernel_Debug_toString_typed" ++ Maybe.withDefault "" rawSuffix)
                                [ ( boxedValueVar, calleeValueType )
                                , ( typeIdVar, Types.ecoInt )
                                ]
                                Types.ecoValue
                    in
                    { ops = argOps ++ boxOps ++ [ typeIdOp, callOp ]
                    , resultVar = resultVar
                    , resultType = Types.ecoValue
                    , ctx = ctx2d
                    }

                ( "Bytes", "encode", [ _ ] ) ->
                    let
                        ( boxOps, argVarPairs, ctx1b ) =
                            boxToMatchSignatureTyped ctx1 argsWithTypes [ Mono.MUnit ]

                        ( resVar, ctx2 ) =
                            Ctx.freshVar ctx1b

                        ( ctx3, callOp ) =
                            Ops.ecoCallNamed ctx2 resVar "Elm_Kernel_Bytes_encode" argVarPairs Types.ecoValue
                    in
                    { ops = argOps ++ boxOps ++ [ callOp ]
                    , resultVar = resVar
                    , resultType = Types.ecoValue
                    , ctx = ctx3
                    }

                ( "Bytes", "decode", [ ( decoderExpr, _ ), ( _, ( bytesVar, _ ) ) ] ) ->
                    case resolveDecoderNode ctx decoderExpr of
                        Just decoderNode ->
                            let
                                decoderOps =
                                    BFReify.decoderNodeToOps decoderNode

                                exprCompiler : BFEmit.ExprCompiler
                                exprCompiler =
                                    bfExprCompiler (Dict.union (fusedLetsFromExprs args) (decoderLets ctx decoderExpr))

                                ( mlirOps, resultVar, ctx2 ) =
                                    BFEmit.emitFusedDecoder (nullWordOf ctx resultType) exprCompiler ctx1 bytesVar decoderOps
                            in
                            { ops = argOps ++ mlirOps
                            , resultVar = resultVar
                            , resultType = Types.ecoValue
                            , ctx = ctx2
                            }

                        Nothing ->
                            let
                                ( boxOps, argVarPairs, ctx1b ) =
                                    boxToMatchSignatureTyped ctx1 argsWithTypes [ Mono.MUnit, Mono.MUnit ]

                                ( resVar, ctx2 ) =
                                    Ctx.freshVar ctx1b

                                ( callOps, ctx3 ) =
                                    decodeCall ctx2 resVar argVarPairs resultType
                            in
                            { ops = argOps ++ boxOps ++ callOps
                            , resultVar = resVar
                            , resultType = Types.ecoValue
                            , ctx = ctx3
                            }

                ( "VirtualDom", _, _ ) ->
                    case lazyArity name of
                        Just n ->
                            if List.length args == n + 1 then
                                generateLazyThunk ctx1 argOps kernelRegion args argsWithTypes resultType

                            else
                                genericKernelCall ()

                        Nothing ->
                            genericKernelCall ()

                _ ->
                    case generateArrayTemplate ctx1 argOps home name args argsWithTypes resultType callInfo of
                        Just templateResult ->
                            templateResult

                        Nothing ->
                            genericKernelCall ()


        Mono.MonoVarLocal name _ ->
            let
                ( funcVarName, funcVarType ) =
                    Ctx.lookupVar ctx name

                callResultMlirType =
                    Types.monoTypeToAbi resultType

                evaluatorResultMlirType =
                    evaluatorAbiResultType callInfo
            in
            case callInfo.callModel of
                Mono.FlattenedExternal ->
                    -- A local naming an external or kernel function.
                    generateFlattenedPartialApplication ctx func args resultType

                Mono.StageCurried ->
                    -- A variable that is not a closure, applied to nothing, is
                    -- already the value.
                    if not (Types.isEcoValueType funcVarType) && List.isEmpty args then
                        let
                            ( coerceOps, finalVar, ctx1 ) =
                                coerceResultToType ctx funcVarName funcVarType callResultMlirType
                        in
                        { ops = coerceOps
                        , resultVar = finalVar
                        , resultType = callResultMlirType
                        , ctx = ctx1
                        }

                    else
                        let
                            ( argOps, argsWithTypes, ctx1 ) =
                                generateExprListTyped ctx args

                            ( boxOps, boxedArgsWithTypes, ctx1b ) =
                                boxArgsToEvaluatorParams (knownEvaluatorParamAbi ctx func) ctx1 argsWithTypes

                            initialRemaining =
                                callInfo.initialRemaining

                            remainingStageArities =
                                callInfo.remainingStageArities

                            papResult =
                                applyByStages ctx1b funcVarName funcVarType initialRemaining remainingStageArities evaluatorResultMlirType kind boxedArgsWithTypes [] []

                            ( coerceOps, finalVar, ctxFinal ) =
                                coerceResultToType papResult.ctx papResult.resultVar papResult.resultType callResultMlirType
                        in
                        { ops = argOps ++ boxOps ++ papResult.ops ++ coerceOps
                        , resultVar = finalVar
                        , resultType = callResultMlirType
                        , ctx = ctxFinal
                        }

        _ ->
            let
                funcResult : ExprResult
                funcResult =
                    generateCallee ctx func

                callResultMlirType =
                    Types.monoTypeToAbi resultType

                evaluatorResultMlirType =
                    evaluatorAbiResultType callInfo
            in
            if not (Types.isEcoValueType funcResult.resultType) && List.isEmpty args then
                let
                    ( coerceOps, finalVar, ctx1 ) =
                        coerceResultToType funcResult.ctx funcResult.resultVar funcResult.resultType callResultMlirType
                in
                { ops = funcResult.ops ++ coerceOps
                , resultVar = finalVar
                , resultType = callResultMlirType
                , ctx = ctx1
                }

            else
                let
                    ( argOps, argsWithTypes, ctx1 ) =
                        generateExprListTyped funcResult.ctx args

                    -- knownEvaluatorParamAbi gives [] for these callees, so
                    -- only Bool is boxed.
                    ( boxOps, boxedArgsWithTypes, ctx1b ) =
                        boxArgsToEvaluatorParams (knownEvaluatorParamAbi ctx func) ctx1 argsWithTypes

                    initialRemaining =
                        callInfo.initialRemaining

                    remainingStageArities =
                        callInfo.remainingStageArities

                    papResult =
                        applyByStages ctx1b funcResult.resultVar funcResult.resultType initialRemaining remainingStageArities evaluatorResultMlirType kind boxedArgsWithTypes [] []

                    ( coerceOps, finalVar, ctxFinal ) =
                        coerceResultToType papResult.ctx papResult.resultVar papResult.resultType callResultMlirType
                in
                { ops = funcResult.ops ++ argOps ++ boxOps ++ papResult.ops ++ coerceOps
                , resultVar = finalVar
                , resultType = callResultMlirType
                , ctx = ctxFinal
                }


{-| Generates `exprs` in order, threading the context, and returns their ops
with each value and the SSA type it actually has, which is the type to box or
unbox from rather than what the expression's Mono type maps to.
-}
generateExprListTyped : Ctx.Context -> List Mono.MonoExpr -> ( List MlirOp, List ( String, MlirType ), Ctx.Context )
generateExprListTyped ctx exprs =
    let
        ( opsReversed, varsReversed, ctxFinal ) =
            List.foldl
                (\expr ( accOps, accVarsWithTypes, accCtx ) ->
                    let
                        result : ExprResult
                        result =
                            generateExpr accCtx expr
                    in
                    ( List.reverse result.ops ++ accOps
                    , ( result.resultVar, result.resultType ) :: accVarsWithTypes
                    , result.ctx
                    )
                )
                ( [], [], ctx )
                exprs
    in
    ( List.reverse opsReversed, List.reverse varsReversed, ctxFinal )



-- ====== TAIL CALL GENERATION ======


{-| Returns the message `generateExpr` crashes with when it is handed a
`MonoTailCall` to function `name`.

`Compiler.GenerateMlir.TailRec.compileTailFuncToWhile` lowers a
tail-recursive function to a loop, turning each `MonoTailCall` into a step to
the next iteration, so none should reach `generateExpr`. No `eco.joinpoint` is
ever emitted, so an `eco.jump` built here would have nothing to target. A
`MonoTailCall` that does reach `generateExpr` is therefore a compiler bug, and
compilation stops with this message.

-}
unscopedTailCallError : Name.Name -> String
unscopedTailCallError name =
    "Expr.generateExpr: tail call to `"
        ++ name
        ++ "` outside its tail-recursive loop. TailRec.compileTailFuncToWhile must lower every MonoTailCall"
        ++ " as a loop continue; there is no eco.joinpoint for an eco.jump to target (CGEN_030)."



-- ====== IF GENERATION ======


{-| Generates `if c1 then t1 else if c2 then t2 else ... final` as nested
value-producing `eco.case` ops on `i1` conditions, with `case_kind` `bool` and
tags 1 for the then branch and 0 for the else branch. A condition that arrives
as `!eco.value` is unboxed first.

The case's result type is the ABI type of the Elm type when that is an Int,
Float or Char (`i64`, `f64`, `i32`), and otherwise the then branch's SSA type;
each branch is coerced to it. So a then branch of `!eco.value` in an Int `if` is
unboxed, instead of the else branch being boxed, and a Bool `if` has the SSA
type of its then branch. On the result spine the case's result type is instead
that of `spineResultMlirType`, and both branches yield through
`emitSpineYield`. The condition is generated off the spine.

-}
generateIf : Ctx.Context -> List ( Mono.MonoExpr, Mono.MonoExpr ) -> Mono.MonoExpr -> Mono.MonoType -> ExprResult
generateIf ctx branches final resultMonoType =
    case branches of
        [] ->
            generateExpr ctx final

        ( condExpr, thenExpr ) :: restBranches ->
            let
                -- The condition is not on the result spine; a case used as a
                -- condition would otherwise be built as an aggregate.
                condRes =
                    generateExpr { ctx | sretTailLayout = Nothing } condExpr

                ( condUnboxOps, condVar, condCtx ) =
                    if Types.isEcoValueType condRes.resultType then
                        Intrinsics.unboxToType condRes.ctx condRes.resultVar I1

                    else
                        ( [], condRes.resultVar, condRes.ctx )

                condOpsAll =
                    condRes.ops ++ condUnboxOps

                -- The branches are on the spine if the if is.
                condCtxSpine =
                    { condCtx | sretTailLayout = ctx.sretTailLayout }

                thenRes =
                    generateExpr condCtxSpine thenExpr

                resultMlirType =
                    case ctx.sretTailLayout of
                        Nothing ->
                            let
                                elmAbi =
                                    Types.monoTypeToAbi resultMonoType
                            in
                            if Types.isUnboxable elmAbi then
                                -- The Elm type's ABI, so that a then branch of `!eco.value` is
                                -- unboxed rather than the else branch boxed.
                                elmAbi

                            else
                                thenRes.resultType

                        Just _ ->
                            spineResultMlirType ctx resultMonoType

                ( thenCoerceOps, thenFinalVar, thenFinalCtx ) =
                    coerceResultToType thenRes.ctx thenRes.resultVar thenRes.resultType resultMlirType

                -- Names bound in the then branch are not visible in the else.
                elseCtx =
                    let
                        sibling =
                            Ctx.ctxForSiblingRegion condCtx thenFinalCtx
                    in
                    { sibling | sretTailLayout = ctx.sretTailLayout }

                elseRes =
                    generateIf elseCtx restBranches final resultMonoType

                ( elseCoerceOps, elseFinalVar, elseFinalCtx ) =
                    coerceResultToType elseRes.ctx elseRes.resultVar elseRes.resultType resultMlirType

                ( elseProjOps, elseYieldOp, ctx2 ) =
                    emitSpineYield elseFinalCtx elseFinalVar resultMlirType

                elseRegion =
                    Ops.mkRegion [] (elseRes.ops ++ elseCoerceOps ++ elseProjOps) elseYieldOp

                ( thenProjOps, thenEcoYield, _ ) =
                    emitSpineYield thenFinalCtx thenFinalVar resultMlirType

                thenRegionEco =
                    Ops.mkRegion [] (thenRes.ops ++ thenCoerceOps ++ thenProjOps) thenEcoYield

                spineCase =
                    finishSpineCase ctx2
                        resultMlirType
                        (\cS vS tS -> Ops.ecoCase cS vS condVar I1 "bool" [ 1, 0 ] [ thenRegionEco, elseRegion ] tS)
                        (\cM pairsM -> Ops.ecoCaseMany cM condVar I1 "bool" [ 1, 0 ] [ thenRegionEco, elseRegion ] pairsM)
            in
            { ops = condOpsAll ++ spineCase.ops
            , resultVar = spineCase.resultVar
            , resultType = spineCase.resultType
            , ctx = Ctx.ctxAfterBranchOp condCtx spineCase.ctx
            }



-- ====== LET GENERATION ======


{-| Returns the number of arguments after the function that `VirtualDom.lazyN`
takes: 1 for `lazy`, 2 for `lazy2`, up to 8, or `Nothing` for any other
VirtualDom kernel.
-}
lazyArity : String -> Maybe Int
lazyArity name =
    case name of
        "lazy" ->
            Just 1

        _ ->
            if String.startsWith "lazy" name then
                String.toInt (String.dropLeft 4 name)
                    |> Maybe.andThen
                        (\n ->
                            if n >= 2 && n <= 8 then
                                Just n

                            else
                                Nothing
                        )

            else
                Nothing


{-| Returns the symbol of a local function minted in the function being
generated (a `_tail_` function or a `_lazy` thunk), and the context after it.

With `names.stable` on, the symbol is `stable ordinal enclosing`, where
`enclosing` is `currentFuncName` without a diagnostic tag (`enclosingSymbol`)
and `ordinal` is `localFnOrdinal`, the count of local functions minted so far in
that function, which this increments. A body generated with no
enclosing function crashes. With it off, the symbol is `legacy` and the context
is unchanged.

-}
localFnSymbol : Ctx.Context -> String -> (Int -> String -> String) -> ( String, Ctx.Context )
localFnSymbol ctx legacy stable =
    if ctx.ecoConfig.names.stable then
        if String.isEmpty ctx.currentFuncName then
            crash "localFnSymbol: a local function minted outside any enclosing function (NAME_001)"

        else
            ( stable ctx.localFnOrdinal (enclosingSymbol ctx.currentFuncName)
            , { ctx | localFnOrdinal = ctx.localFnOrdinal + 1 }
            )

    else
        ( legacy, ctx )


{-| Returns the symbol of the function being generated, given its
`currentFuncName`: the name up to its first `/`. Bytes encoder fusion appends
`/bf-enc` to `currentFuncName` for crash messages
(`Compiler.GenerateMlir.BytesFusion.Emit.emitFusedEncoder`), and the context it
returns keeps the tag for the rest of the body; a symbol never holds a `/`
(`StableNames.sanitizeName`), so dropping from the first `/` on gives the
enclosing symbol back, and a local function minted after an encoder is named
like one minted before it.
-}
enclosingSymbol : String -> String
enclosingSymbol currentFuncName =
    case String.indexes "/" currentFuncName of
        i :: _ ->
            String.left i currentFuncName

        [] ->
            currentFuncName


{-| Generates a saturated `VirtualDom.lazyN f a1 … an` as a call of
`Elm_Kernel_VirtualDom_lazyThunk` on a thunk: a partial application with one `()`
parameter left, whose captures are `f, a1, …, an` in that order. Applying the
thunk to `()` makes the call `f a1 … an`.

`argOps` and `argsWithTypes` are the already generated `f` and arguments, in
that order. The thunk's code is a pending lambda named after the enclosing
function (`localFnSymbol`), and its body applies the captured `f` through the
generic apply that handles any staging (`CallSegmentationUnknown`). An Int,
Float or Char argument is captured unboxed, and a Bool as its embedded constant
(`boxArgsForClosureBoundary`).

-}
generateLazyThunk : Ctx.Context -> List MlirOp -> Region -> List Mono.MonoExpr -> List ( String, MlirType ) -> Mono.MonoType -> ExprResult
generateLazyThunk ctx1 argOps region args argsWithTypes resultType =
    let
        ( captureBoxOps, captureVars, ctx2 ) =
            boxArgsForClosureBoundary ctx1 argsWithTypes

        captureNames : List String
        captureNames =
            "_lz_f" :: List.indexedMap (\i _ -> "_lz_a" ++ String.fromInt (i + 1)) (List.drop 1 args)

        -- The argument's own type when its ABI is the captured operand's type,
        -- else the type that ABI implies.
        captureTypes : List ( String, Mono.MonoType )
        captureTypes =
            List.map3
                (\capName arg ( _, mlirTy ) ->
                    if Types.monoTypeToAbi (Mono.typeOf arg) == mlirTy then
                        ( capName, Mono.typeOf arg )

                    else
                        ( capName, mlirTypeToApproxMonoType mlirTy )
                )
                captureNames
                args
                captureVars

        captureMlirTypes : List MlirType
        captureMlirTypes =
            List.map Tuple.second captureVars

        body : Mono.MonoExpr
        body =
            case captureTypes of
                ( fName, fType ) :: argCaptures ->
                    Mono.MonoCall region
                        (Mono.MonoVarLocal fName fType)
                        (List.map (\( capName, capType ) -> Mono.MonoVarLocal capName capType) argCaptures)
                        resultType
                        segmentationUnknownCallInfo

                [] ->
                    crash "generateLazyThunk: a lazy call without its function"

        segmentationUnknownCallInfo : Mono.CallInfo
        segmentationUnknownCallInfo =
            let
                info =
                    Mono.defaultCallInfo
            in
            { info | callKind = Mono.CallSegmentationUnknown }

        ( thunkName, ctx2Named ) =
            localFnSymbol ctx2
                (StableNames.legacyLazySymbol (List.length args - 1) ctx2.currentFuncName ctx2.nextOpId)
                (StableNames.lazySymbol (List.length args - 1))

        functionName : String
        functionName =
            thunkName ++ "$cap"

        pendingLambda : Ctx.PendingLambda
        pendingLambda =
            { name = thunkName
            , captures = captureTypes
            , params = [ ( "_lz_u", Mono.MUnit ) ]
            , body = body
            , returnType = resultType
            , siblingMappings = Dict.empty
            , tailRecSelf = Nothing
            }

        numCaptured : Int
        numCaptured =
            List.length captureVars

        papAttrs =
            Dict.union
                (Dict.singleton "_fast_evaluator" (SymbolRefAttr functionName))
                (Dict.union
                    (Dict.singleton "_operand_types" (ArrayAttr Nothing (List.map TypeAttr captureMlirTypes)))
                    (Dict.fromList
                        [ ( "function", SymbolRefAttr functionName )
                        , ( "arity", IntAttr Nothing (Ops.assertStageArity (numCaptured + 1)) )
                        , ( "num_captured", IntAttr Nothing numCaptured )
                        ]
                        |> Ops.withSlotKinds captureMlirTypes
                    )
                )

        ( thunkVar, ctx3 ) =
            Ctx.freshVar { ctx2Named | pendingLambdas = pendingLambda :: ctx2Named.pendingLambdas }

        ( ctx4, papOp ) =
            Ops.mlirOp ctx3 "eco.papCreate"
                |> Ops.opBuilder.withOperands (List.map Tuple.first captureVars)
                |> Ops.opBuilder.withResults [ ( thunkVar, Types.ecoValue ) ]
                |> Ops.opBuilder.withAttrs papAttrs
                |> Ops.opBuilder.build

        ( instanceAbi, ctx5 ) =
            Ctx.registerKernelInstance
                { prefix = "Elm"
                , home = "VirtualDom"
                , name = "lazyThunk"
                , argTypes = [ Mono.mFunction Mono.topSynth [ Mono.MUnit ] resultType ]
                , resultType = resultType
                }
                ctx4

        ( resVar, ctx6 ) =
            Ctx.freshVar ctx5

        ( ctx7, callOp ) =
            Ops.ecoCallNamed ctx6 resVar instanceAbi.symbolName [ ( thunkVar, Types.ecoValue ) ] instanceAbi.abiResultType
    in
    { ops = argOps ++ captureBoxOps ++ [ papOp, callOp ]
    , resultVar = resVar
    , resultType = instanceAbi.abiResultType
    , ctx = ctx7
    }


{-| Returns a Mono type to stand for that of a capture whose SSA type is
`mlirType`: Int for `i64`, Float for `f64`, Char for `i32`,
Bool for `i1` (whose ABI type is `!eco.value`, as a captured Bool is boxed),
and Unit for anything else. `Types.monoTypeToAbi` of the result gives back
`mlirType` for `i64`, `f64`, `i32` and `!eco.value`.
-}
mlirTypeToApproxMonoType : MlirType -> Mono.MonoType
mlirTypeToApproxMonoType mlirType =
    case mlirType of
        I64 ->
            Mono.MInt

        F64 ->
            Mono.MFloat

        I32 ->
            Mono.MChar

        I1 ->
            Mono.MBool

        _ ->
            Mono.MUnit


{-| Returns the names bound by the chain of lets at the head of `expr`, outermost
first, stopping at the first expression that is not a let.
-}
collectLetBoundNames : Mono.MonoExpr -> List Name.Name
collectLetBoundNames expr =
    case expr of
        Mono.MonoLet def body _ ->
            let
                defName =
                    case def of
                        Mono.MonoDef name _ ->
                            name

                        Mono.MonoTailDef name _ _ ->
                            name
            in
            defName :: collectLetBoundNames body

        _ ->
            []


{-| Returns the context with a _placeholder_ for each of `names`: a fresh SSA
name of type `!eco.value`, mapped to the name before anything defines it, so
that a closure in a let chain can capture a binding that comes later in the
chain. The placeholder is defined only if the binding's value is later given
that SSA name.

A name that already has an entry in `currentLetSiblings`, because an enclosing
call made placeholders for the whole chain, keeps that entry and gets no new
placeholder. Other existing mappings of the name, such as a parameter of the
same name, are overridden.

-}
addPlaceholderMappings : List Name.Name -> Ctx.Context -> Ctx.Context
addPlaceholderMappings names ctx =
    List.foldl
        (\name acc ->
            case Dict.get name acc.currentLetSiblings of
                Just _ ->
                    acc

                Nothing ->
                    let
                        ( ssaVar, acc1 ) =
                            Ctx.freshVar acc

                        acc2 =
                            Ctx.addVarMapping name ssaVar Types.ecoValue acc1
                    in
                    acc2
        )
        ctx
        names


{-| Generates a let and its body.

At the head of a let chain (a binding not already among `currentLetSiblings`),
and when the configuration's `aggPromote` flag is on, the chain is scanned once
for forward references (`scanChainForwardRefs`), and the result is kept in the
context's `fwdRefdLetNames` while the chain is generated, then restored. A
group of mutually recursive closures at the head goes to `generateLetGroup`;
anything else to `generateLetSingle`.

-}
generateLet : Ctx.Context -> Mono.MonoDef -> Mono.MonoExpr -> ExprResult
generateLet ctx def body =
    let
        headName =
            case def of
                Mono.MonoDef n _ ->
                    n

                Mono.MonoTailDef n _ _ ->
                    n

        isChainHead =
            not (Dict.member headName ctx.currentLetSiblings)

        ctxScanned =
            if ctx.ecoConfig.aggPromote && isChainHead then
                { ctx | fwdRefdLetNames = scanChainForwardRefs ctx def body }

            else
                ctx

        result =
            case LetGroup.detectMutualRecGroup def body of
                Just ( members, restBody ) ->
                    generateLetGroup ctxScanned members restBody

                Nothing ->
                    generateLetSingle ctxScanned def body

        resCtx =
            result.ctx
    in
    { result | ctx = { resCtx | fwdRefdLetNames = ctx.fwdRefdLetNames } }


{-| Returns the names bound by the let chain that starts with `def` and
continues through `body` which are referred to by an earlier binding of the
same chain.

An earlier closure can capture the placeholder of the later name, so a name in this
set is not promoted. The scan is skipped, giving the empty set, when the chain has
fewer than two bindings, or when none of them is a tuple literal
or a call to a constructor's global.

-}
scanChainForwardRefs : Ctx.Context -> Mono.MonoDef -> Mono.MonoExpr -> Set.Set Name.Name
scanChainForwardRefs ctx def body =
    let
        links =
            chainLinks def body

        isCandidateRhs rhs =
            case rhs of
                Mono.MonoTupleCreate _ _ _ ->
                    True

                Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) _ _ _ ->
                    Kv.member specId ctx.ctorBySpec

                _ ->
                    False

        hasCandidate =
            List.any (\( _, rhs ) -> isCandidateRhs rhs) links
    in
    if List.length links < 2 || not hasCandidate then
        Set.empty

    else
        -- Back to front, carrying the names bound later in the chain.
        List.foldr
            (\( name, rhs ) ( laterNames, acc ) ->
                ( Set.insert name laterNames
                , if Set.isEmpty laterNames then
                    acc

                  else
                    Set.union acc (occursAnyNames laterNames rhs)
                )
            )
            ( Set.empty, Set.empty )
            links
            |> Tuple.second


{-| Returns each binding of the let chain that starts with `def` and continues
through `body`, as its name and bound expression, in order. A tail-recursive
definition gives its body.
-}
chainLinks : Mono.MonoDef -> Mono.MonoExpr -> List ( Name.Name, Mono.MonoExpr )
chainLinks def body =
    let
        link d =
            case d of
                Mono.MonoDef n rhs ->
                    ( n, rhs )

                Mono.MonoTailDef n _ rhs ->
                    ( n, rhs )
    in
    link def
        :: (case body of
                Mono.MonoLet def2 body2 _ ->
                    chainLinks def2 body2

                _ ->
                    []
           )


{-| Returns those of `targets` that `expr` refers to anywhere: as a variable,
as either name of a case scrutinee, as the root of a destructuring path, or as
the name of a closure capture.
-}
occursAnyNames : Set.Set Name.Name -> Mono.MonoExpr -> Set.Set Name.Name
occursAnyNames targets expr =
    MonoTraverse.foldExpr
        (\e acc ->
            let
                hit n a =
                    if Set.member n targets then
                        Set.insert n a

                    else
                        a
            in
            case e of
                Mono.MonoVarLocal x _ ->
                    hit x acc

                Mono.MonoCase s1 s2 _ _ _ ->
                    hit s1 (hit s2 acc)

                Mono.MonoDestruct (Mono.MonoDestructor _ path _) _ _ ->
                    hit (MonoTraverse.pathRoot path) acc

                Mono.MonoClosure info _ _ ->
                    List.foldl (\( c, _, _ ) a -> hit c a) acc info.captures

                _ ->
                    acc
        )
        Set.empty
        expr


{-| Generates one let binding and then its body.

Every name of the chain from `def` on is first given a placeholder
(`addPlaceholderMappings`), and those names alone become `currentLetSiblings`,
so that a closure can capture a later sibling but sees no other outer
variable through its siblings. The bound expression is generated off the
result spine; the body is generated with the caller's spine flag, and
`currentLetSiblings` is restored afterwards.

For a plain definition, a `$sret` binding is tried first (`trySretLetBinding`).
Otherwise a tuple literal or constructor call may be built as a value
aggregate, when the `aggPromote` flag is on, the name is not forward-referenced
and the escape walk admits the uses of the name in the body
(`tupleBinderPromotable`,
`promotableCtorCall`). When the binding's own ops define its value, the value
is renamed onto the placeholder (`forceResultVar`), after a capture of the
placeholder by the binding's own closure is replaced by a Unit constant
(`fixSelfCaptures`). When the bound expression emits no ops, or its value is
defined outside its own ops, the name is mapped to that value and the
placeholder is left undefined. A placeholder that is already defined, meaning
the same name was bound twice on the chain, crashes the compiler. Names bound
only inside the bound expression are dropped from the context afterwards.

A tail-recursive definition is queued as a tail-recursive `PendingLambda`
named by `localFnSymbol`, and its value is an `eco.papCreate` defining the
placeholder. Its captures are the free locals of its body that are not
siblings; one held as scalar slots is rebuilt as a value first, a Bool is
boxed, and a free local with no mapping is left out.

-}
generateLetSingle : Ctx.Context -> Mono.MonoDef -> Mono.MonoExpr -> ExprResult
generateLetSingle ctx def body =
    let
        boundNames =
            collectLetBoundNames (Mono.MonoLet def body Mono.MUnit)

        outerSiblings =
            ctx.currentLetSiblings

        groupVarMappings =
            addPlaceholderMappings boundNames ctx

        letBoundSiblings =
            List.foldl
                (\name acc ->
                    case Dict.get name groupVarMappings.varMappings of
                        Just info ->
                            Dict.insert name info acc

                        Nothing ->
                            acc
                )
                Dict.empty
                boundNames

        ctxWithPlaceholders =
            -- tailRecLetBody belongs to this binding only, so lets nested in
            -- the bound expression must not see it.
            { groupVarMappings | currentLetSiblings = letBoundSiblings, tailRecLetBody = Nothing, sretTailLayout = Nothing }
    in
    case def of
        Mono.MonoDef name expr ->
            case trySretLetBinding ctx ctxWithPlaceholders name expr body of
                Just sretResult ->
                    sretResult

                Nothing ->
                    let
                        ( placeholderVar, _ ) =
                            Ctx.lookupVar ctxWithPlaceholders name

                        -- A Unit body may be a stand-in for a loop body generated
                        -- elsewhere, which tailRecLetBody then holds; the escape
                        -- walk must see the real body, and with none it cannot
                        -- approve promotion.
                        ( analysisBody, promotionBodyOk ) =
                            case body of
                                Mono.MonoUnit ->
                                    case ctx.tailRecLetBody of
                                        Just realBody ->
                                            ( realBody, True )

                                        Nothing ->
                                            ( body, False )

                                _ ->
                                    ( body, True )

                        chainHeadSafe =
                            promotionBodyOk && not (Set.member name ctx.fwdRefdLetNames)

                        rawResult : ExprResult
                        rawResult =
                            case expr of
                                Mono.MonoTupleCreate _ elements monoType ->
                                    if
                                        ctx.ecoConfig.aggPromote
                                            && chainHeadSafe
                                            && tupleBinderPromotable ctx.splitAggParams ctx.psplitPromoted ctx.fwdRefdLetNames name (Mono.tupleContainerKind elements) analysisBody
                                    then
                                        generateTupleCreateValue ctxWithPlaceholders elements monoType

                                    else
                                        generateExpr ctxWithPlaceholders expr

                                Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) cargs callResultType callInfo ->
                                    case
                                        if chainHeadSafe then
                                            promotableCtorCall ctx name specId cargs callResultType callInfo analysisBody

                                        else
                                            Nothing
                                    of
                                        Just shape ->
                                            generateCustomCreateValue ctxWithPlaceholders shape cargs

                                        Nothing ->
                                            generateExpr ctxWithPlaceholders expr

                                _ ->
                                    generateExpr ctxWithPlaceholders expr

                        ( fixedResult, _ ) =
                            if hasSelfCapture placeholderVar rawResult.ops then
                                let
                                    ( unitVar, ctxWithUnit ) =
                                        Ctx.freshVar rawResult.ctx

                                    ( ctxWithUnit2, unitOp ) =
                                        Ops.ecoConstantUnit ctxWithUnit unitVar

                                    resultWithUnit =
                                        { rawResult | ops = unitOp :: rawResult.ops, ctx = ctxWithUnit2 }
                                in
                                fixSelfCaptures placeholderVar unitVar ctxWithUnit2 resultWithUnit

                            else
                                ( rawResult, rawResult.ctx )

                        ( exprResult, effectiveVar ) =
                            if List.isEmpty fixedResult.ops then
                                ( fixedResult, fixedResult.resultVar )

                            else if not (isVarDefinedInOps fixedResult.resultVar fixedResult.ops) then
                                -- Such as Debug.log returning a value it was
                                -- given: renaming it would break its other uses.
                                ( fixedResult, fixedResult.resultVar )

                            else if isVarDefinedInOps placeholderVar fixedResult.ops then
                                -- Renaming again would define the SSA name twice.
                                -- Let-bound names on a chain are expected to be
                                -- unique by this point.
                                crash
                                    ("generateLetSingle: SSA placeholder "
                                        ++ placeholderVar
                                        ++ " for let-bound name '"
                                        ++ name
                                        ++ "' is already defined - duplicate let name reached codegen (in "
                                        ++ ctx.currentFuncName
                                        ++ ")"
                                    )

                            else
                                ( forceResultVar placeholderVar fixedResult, placeholderVar )

                        -- Names bound only inside the bound expression go out of scope.
                        scopedCtx : Ctx.Context
                        scopedCtx =
                            let
                                exprCtx =
                                    exprResult.ctx

                                innerOnly =
                                    Dict.foldl
                                        (\k v acc ->
                                            if Dict.member k ctxWithPlaceholders.varMappings then
                                                acc

                                            else
                                                ( k, v.ssaVar ) :: acc
                                        )
                                        []
                                        exprCtx.varMappings
                            in
                            case innerOnly of
                                [] ->
                                    exprCtx

                                _ ->
                                    { exprCtx
                                        | varMappings =
                                            List.foldl (\( k, _ ) acc -> Dict.remove k acc) exprCtx.varMappings innerOnly
                                    }

                        ctx1 : Ctx.Context
                        ctx1 =
                            Ctx.addVarMapping name effectiveVar exprResult.resultType scopedCtx
                                |> Ctx.addDecoderExpr name expr
                                |> trackLocalEvaluatorParams name expr

                        bodyResult : ExprResult
                        bodyResult =
                            generateExpr { ctx1 | sretTailLayout = ctx.sretTailLayout } body

                        bodyCtx : Ctx.Context
                        bodyCtx =
                            bodyResult.ctx

                        ctxOut : Ctx.Context
                        ctxOut =
                            { bodyCtx | currentLetSiblings = outerSiblings }
                    in
                    { ops = exprResult.ops ++ bodyResult.ops
                    , resultVar = bodyResult.resultVar
                    , resultType = bodyResult.resultType
                    , ctx = ctxOut
                    }

        Mono.MonoTailDef name params tailBody ->
            let
                ( placeholderVar, _ ) =
                    Ctx.lookupVar ctxWithPlaceholders name

                paramNames =
                    List.map Tuple.first params

                boundSet =
                    Set.fromList (name :: paramNames)

                freeVarNames =
                    Closure.findFreeLocals boundSet tailBody

                captureNames =
                    List.filter
                        (\n -> not (Dict.member n ctxWithPlaceholders.currentLetSiblings))
                        freeVarNames
                        |> Set.fromList
                        |> Set.toList

                -- A name held as scalar slots has no var mapping, so it is
                -- rebuilt from its slots, as a whole-value use of it would be.
                ( captureMaterializeOpsRev, captureInfosRev, ctxCaptured ) =
                    List.foldl
                        (\capName ( opsAcc, infosAcc, ctxAcc ) ->
                            case Dict.get capName ctxAcc.splitAggParams of
                                Just splitInfo ->
                                    let
                                        ( matOps, matVar, ctxM ) =
                                            Patterns.materializeSplitParam ctxAcc splitInfo
                                    in
                                    ( List.reverse matOps ++ opsAcc, ( capName, matVar, Types.ecoValue ) :: infosAcc, ctxM )

                                Nothing ->
                                    case Dict.get capName ctxAcc.varMappings of
                                        Just info ->
                                            ( opsAcc, ( capName, info.ssaVar, info.mlirType ) :: infosAcc, ctxAcc )

                                        Nothing ->
                                            ( opsAcc, infosAcc, ctxAcc )
                        )
                        ( [], [], ctxWithPlaceholders )
                        captureNames

                captureMaterializeOps =
                    List.reverse captureMaterializeOpsRev

                captureInfos =
                    List.reverse captureInfosRev

                captureTypes =
                    List.map
                        (\( capName, _, mlirTy ) -> ( capName, mlirTypeToApproxMonoType mlirTy ))
                        captureInfos

                -- The lambda takes a Bool capture as !eco.value
                -- (mlirTypeToApproxMonoType gives MBool for i1).
                ( captureBoxOps, boxedCaptures, ctxBoxed ) =
                    boxArgsForClosureBoundary
                        ctxCaptured
                        (List.map (\( _, ssaVar, mlirTy ) -> ( ssaVar, mlirTy )) captureInfos)

                captureVarNames =
                    List.map Tuple.first boxedCaptures

                captureMlirTypes =
                    List.map Tuple.second boxedCaptures

                ( tailFuncName, ctxNamed ) =
                    localFnSymbol ctxBoxed
                        (StableNames.legacyTailSymbol name ctxWithPlaceholders.nextOpId)
                        (StableNames.tailSymbol name)

                pendingLambda : Ctx.PendingLambda
                pendingLambda =
                    { name = tailFuncName
                    , captures = captureTypes
                    , params = params
                    , body = tailBody
                    , returnType = Mono.typeOf tailBody
                    , siblingMappings = ctxWithPlaceholders.currentLetSiblings
                    , tailRecSelf = Just name
                    }

                ctx1 =
                    { ctxNamed
                        | pendingLambdas = pendingLambda :: ctxNamed.pendingLambdas
                    }

                hasCaptures =
                    not (List.isEmpty captureInfos)

                numCaptured =
                    List.length captureInfos

                arity =
                    numCaptured + List.length params

                functionName =
                    if hasCaptures then
                        tailFuncName ++ "$cap"

                    else
                        tailFuncName

                ( resultVar, ctx2 ) =
                    Ctx.freshVar ctx1

                operandTypesAttr =
                    if List.isEmpty captureMlirTypes then
                        Dict.empty

                    else
                        Dict.singleton "_operand_types"
                            (ArrayAttr Nothing (List.map TypeAttr captureMlirTypes))

                fastEvaluatorAttr =
                    if hasCaptures then
                        Dict.singleton "_fast_evaluator" (SymbolRefAttr (tailFuncName ++ "$cap"))

                    else
                        Dict.empty

                -- The slot kind of the body's ABI type, omitted when boxed.
                tailResultKind =
                    Types.mlirTypeToKind (Types.monoTypeToAbi (Mono.typeOf tailBody))

                tailResultKindAttr =
                    if tailResultKind == 0 then
                        Dict.empty

                    else
                        Dict.singleton "_result_kind" (IntAttr (Just I8) tailResultKind)

                papAttrs =
                    Dict.union tailResultKindAttr
                        (Dict.union fastEvaluatorAttr
                            (Dict.union operandTypesAttr
                                (Dict.fromList
                                    [ ( "function", SymbolRefAttr functionName )
                                    , ( "arity", IntAttr Nothing (Ops.assertStageArity arity) )
                                    , ( "num_captured", IntAttr Nothing numCaptured )
                                    ]
                                    |> Ops.withSlotKinds captureMlirTypes
                                )
                            )
                        )

                ( ctx3, papOp ) =
                    Ops.mlirOp ctx2 "eco.papCreate"
                        |> Ops.opBuilder.withOperands captureVarNames
                        |> Ops.opBuilder.withResults [ ( resultVar, Types.ecoValue ) ]
                        |> Ops.opBuilder.withAttrs papAttrs
                        |> Ops.opBuilder.build

                rawResult =
                    { ops = captureMaterializeOps ++ captureBoxOps ++ [ papOp ]
                    , resultVar = resultVar
                    , resultType = Types.ecoValue
                    , ctx = ctx3
                    }

                exprResult =
                    forceResultVar placeholderVar rawResult

                ctx4 =
                    Ctx.addVarMapping name placeholderVar exprResult.resultType exprResult.ctx

                bodyResult =
                    generateExpr { ctx4 | sretTailLayout = ctx.sretTailLayout } body

                bodyCtx =
                    bodyResult.ctx

                ctxOut =
                    { bodyCtx | currentLetSiblings = outerSiblings }
            in
            { ops = exprResult.ops ++ bodyResult.ops
            , resultVar = bodyResult.resultVar
            , resultType = bodyResult.resultType
            , ctx = ctxOut
            }


{-| Generates a group of mutually recursive closures, `members`, as one
`eco.papCreateGroup` op, and then `body`.

Separate `eco.papCreate` ops cannot express closures that capture each other,
because whichever is built first would capture a value not yet defined. The
group op creates all the closures together, and the captures between them are
given as cross edges rather than as operands. Each member's capture slots
hold its other captures first, which may be unboxed, then its captures of
members, which are boxed; each capture of a member is a _cross edge_
(producer, consumer, slot). That is the order of its `captures`, which
`Compiler.MonoOpt.LetGroup.orderGroupCaptures` set before the calls to it were
stamped, so it is checked here and not changed. Each member is
created under the name of its `$cap` clone, defines its own placeholder, and
is queued as a `PendingLambda` whose captures follow the same order.

Placeholders are made for every name of the chain, including those bound
after the group, and the body is generated with the caller's spine flag.

-}
generateLetGroup :
    Ctx.Context
    -> List ClosureBinding
    -> Mono.MonoExpr
    -> ExprResult
generateLetGroup ctx members body =
    let
        memberNames =
            List.map .name members

        boundNames =
            collectLetBoundNames (wrapDefsIntoLet members body)

        outerSiblings =
            ctx.currentLetSiblings

        groupVarMappings =
            addPlaceholderMappings boundNames ctx

        letBoundSiblings =
            List.foldl
                (\n acc ->
                    case Dict.get n groupVarMappings.varMappings of
                        Just info ->
                            Dict.insert n info acc

                        Nothing ->
                            acc
                )
                Dict.empty
                boundNames

        ctxWithPlaceholders =
            { groupVarMappings | currentLetSiblings = letBoundSiblings, sretTailLayout = Nothing }

        memberNameSet =
            Set.fromList memberNames

        memberIndex : Dict.Dict Name.Name Int
        memberIndex =
            List.indexedMap (\i n -> ( n, i )) memberNames |> Dict.fromList

        buildSiblingData ( consumerIdx, member ) acc =
            let
                closureInfo =
                    checkSiblingCapturesLast memberNameSet member

                ( siblingCaptures, nonSiblingCaptures ) =
                    List.partition (LetGroup.isSiblingCapture memberNameSet) closureInfo.captures

                ( captureOpsRev, captureVarsRev, ctxAfter ) =
                    List.foldl
                        (\( _, expr, _ ) ( ops, vars, ctx2 ) ->
                            let
                                r =
                                    generateExpr ctx2 expr
                            in
                            ( List.reverse r.ops ++ ops
                            , ( r.resultVar, r.resultType ) :: vars
                            , r.ctx
                            )
                        )
                        ( [], [], acc.ctx )
                        nonSiblingCaptures

                capVars0 =
                    List.reverse captureVarsRev

                -- Only Bool is boxed here.
                ( boxOps, capVarsBoxed, ctxAfterBox ) =
                    boxArgsForClosureBoundary ctxAfter capVars0

                captureVarNames =
                    List.map Tuple.first capVarsBoxed

                captureTypes =
                    List.map Tuple.second capVarsBoxed

                nonSiblingCount =
                    List.length capVarsBoxed

                crossEdgesForSibling =
                    List.indexedMap
                        (\j ( _, captureExpr, _ ) ->
                            case captureExpr of
                                Mono.MonoVarLocal refName _ ->
                                    case Dict.get refName memberIndex of
                                        Just producerIdx ->
                                            Just
                                                ( producerIdx
                                                , consumerIdx
                                                , nonSiblingCount + j
                                                )

                                        Nothing ->
                                            Nothing

                                _ ->
                                    Nothing
                        )
                        siblingCaptures
                        |> List.filterMap identity

                numCaptured =
                    nonSiblingCount + List.length siblingCaptures

                slotKinds =
                    captureTypes ++ List.repeat (List.length siblingCaptures) Types.ecoValue

                baseFuncName =
                    lambdaSymbolOf ctx closureInfo.lambdaId

                bodyAbi =
                    Types.monoTypeToAbi (Mono.typeOf member.lambdaBody)

                siblingResultKind =
                    Types.mlirTypeToKind bodyAbi

                siblingMeta =
                    { functionName = baseFuncName ++ "$cap"
                    , fastEvaluator = baseFuncName ++ "$cap"
                    , arity = numCaptured + List.length closureInfo.params
                    , numCaptured = numCaptured
                    , slotKinds = slotKinds
                    , resultKind = siblingResultKind
                    , captureVars = captureVarNames
                    , captureTypes = captureTypes
                    }

                thisOps =
                    List.reverse captureOpsRev ++ boxOps
            in
            { ctx = ctxAfterBox
            , siblingsRev = siblingMeta :: acc.siblingsRev
            , crossEdges = crossEdgesForSibling ++ acc.crossEdges
            , opsRev = List.reverse thisOps ++ acc.opsRev
            }

        groupAcc =
            List.foldl
                buildSiblingData
                { ctx = ctxWithPlaceholders
                , siblingsRev = []
                , crossEdges = []
                , opsRev = []
                }
                (List.indexedMap Tuple.pair members)

        ctxAfterSiblings =
            groupAcc.ctx

        siblingMetaList =
            List.reverse groupAcc.siblingsRev

        crossEdges =
            groupAcc.crossEdges

        captureOpsAll =
            List.reverse groupAcc.opsRev

        resultVars =
            List.map
                (\m -> Ctx.lookupVar ctxAfterSiblings m.name |> Tuple.first)
                members

        ( ctxWithGroupOp, groupOp ) =
            Ops.ecoPapCreateGroup
                ctxAfterSiblings
                siblingMetaList
                crossEdges
                resultVars

        pendingLambdas =
            List.map
                (\member ->
                    let
                        closureInfo =
                            member.closureInfo

                        -- In slot order, which `checkSiblingCapturesLast` checked.
                        capturesOrdered =
                            List.map (\( name, captureExpr, _ ) -> ( name, Mono.typeOf captureExpr )) closureInfo.captures
                    in
                    { name = lambdaSymbolOf ctx closureInfo.lambdaId
                    , captures = capturesOrdered
                    , params = closureInfo.params
                    , body = member.lambdaBody
                    , returnType = Mono.typeOf member.lambdaBody
                    , siblingMappings = letBoundSiblings
                    , tailRecSelf = Nothing
                    }
                )
                members

        ctxAfterLambdas =
            { ctxWithGroupOp
                | pendingLambdas = pendingLambdas ++ ctxWithGroupOp.pendingLambdas
            }

        -- Each member's value is its closure, under its placeholder.
        ctxReady =
            List.foldl
                (\member c ->
                    let
                        ( ssaVar, _ ) =
                            Ctx.lookupVar c member.name
                    in
                    Ctx.addVarMapping member.name ssaVar Types.ecoValue c
                )
                ctxAfterLambdas
                members

        bodyResult =
            generateExpr { ctxReady | sretTailLayout = ctx.sretTailLayout } body

        bodyCtx =
            bodyResult.ctx

        ctxOut =
            { bodyCtx | currentLetSiblings = outerSiblings }
    in
    { ops = captureOpsAll ++ [ groupOp ] ++ bodyResult.ops
    , resultVar = bodyResult.resultVar
    , resultType = bodyResult.resultType
    , ctx = ctxOut
    }


{-| Returns the member's closure information when its captures of `memberNames`
come last, as `Compiler.MonoOpt.LetGroup.orderGroupCaptures` put them, and
crashes otherwise, since a later pass must then have changed the group.
-}
checkSiblingCapturesLast : Set.Set Name.Name -> ClosureBinding -> Mono.ClosureInfo
checkSiblingCapturesLast memberNames member =
    if LetGroup.siblingCapturesLast memberNames member.closureInfo.captures then
        member.closureInfo

    else
        crash
            ("Expr.generateLetGroup: MONO_036 let group member "
                ++ member.name
                ++ " captures a sibling before another value: "
                ++ String.join ", " (List.map (\( n, _, _ ) -> n) member.closureInfo.captures)
            )


{-| Returns a chain of lets binding the closure `members` in order around
`tail`, every let given the type of `tail`.
-}
wrapDefsIntoLet : List ClosureBinding -> Mono.MonoExpr -> Mono.MonoExpr
wrapDefsIntoLet members tail =
    case members of
        [] ->
            tail

        m :: rest ->
            Mono.MonoLet
                (Mono.MonoDef m.name
                    (Mono.MonoClosure m.closureInfo m.lambdaBody m.monoType)
                )
                (wrapDefsIntoLet rest tail)
                (Mono.typeOf tail)



-- ====== DESTRUCT GENERATION ======


{-| Generates a destructuring, `name` bound to the value at the end of `path`,
and then `body`.

The value is read at the ABI type of the path's result type
(`Patterns.resolvePathResultType`), which is the type computed from the
containers along the path. The destructor's own type is used instead only
when the path's type still contains a type variable and the destructor's does
not. The binding of `name` lasts for `body` only: afterwards any earlier
mapping of the name is restored.

-}
generateDestruct : Ctx.Context -> Mono.MonoDestructor -> Mono.MonoExpr -> ExprResult
generateDestruct ctx (Mono.MonoDestructor name path destructorMonoType) body =
    let
        pathResultRaw =
            Patterns.resolvePathResultType ctx path

        pathResultType =
            if Mono.containsAnyMVar pathResultRaw && not (Mono.containsAnyMVar destructorMonoType) then
                destructorMonoType

            else
                pathResultRaw

        destructorMlirType =
            Types.monoTypeToAbi pathResultType

        targetType =
            destructorMlirType

        ( pathOps, pathVar, ctx1 ) =
            Patterns.generateMonoPath ctx path targetType

        previousMapping =
            Dict.get name ctx1.varMappings

        ctx2 : Ctx.Context
        ctx2 =
            Ctx.addVarMapping name pathVar targetType ctx1

        bodyResult : ExprResult
        bodyResult =
            generateExpr ctx2 body

        bodyCtx =
            bodyResult.ctx

        restoredCtx =
            case previousMapping of
                Just oldInfo ->
                    { bodyCtx | varMappings = Dict.insert name oldInfo bodyCtx.varMappings }

                Nothing ->
                    { bodyCtx | varMappings = Dict.remove name bodyCtx.varMappings }
    in
    { ops = pathOps ++ bodyResult.ops
    , resultVar = bodyResult.resultVar
    , resultType = bodyResult.resultType
    , ctx = restoredCtx
    }



-- ====== CASE GENERATION ======


{-| The MLIR for a node of a case's decision tree.

A leaf is `Yielded`: the branch body's ops, `body`, and the `yieldOp` that ends
the case alternative with the value `resultVar`, kept apart so that the yield
is always the alternative's terminator. Any other node is `Valued`: an
`eco.case` whose value the enclosing alternative still has to yield (see
`mkCaseRegionFromDecider`).

-}
type DeciderResult
    = Yielded { body : List MlirOp, yieldOp : MlirOp, resultVar : String, ctx : Ctx.Context }
    | Valued ExprResult


{-| Generates a case's decision tree, whose leaves each yield their value,
coerced to `resultTy` (`emitSpineYield`). A leaf that jumps to a shared branch gets its own copy
of that branch's body, looked up in `jumpLookup`, so no `eco.joinpoint` is
emitted and every alternative is a single block. A `Leaf` emits no test; a
`Chain` and a `FanOut` emit `eco.case` ops.
-}
generateDeciderWithJumps : Ctx.Context -> Mono.Decider Mono.MonoChoice -> Array (Maybe Mono.MonoExpr) -> MlirType -> DeciderResult
generateDeciderWithJumps ctx decider jumpLookup resultTy =
    case decider of
        Mono.Leaf choice ->
            generateLeafWithJumps ctx choice jumpLookup resultTy

        Mono.Chain testChain success failure ->
            generateChainWithJumps ctx testChain success failure jumpLookup resultTy

        Mono.FanOut path edges fallback ->
            generateFanOutWithJumps ctx path edges fallback jumpLookup resultTy


{-| Generates a leaf of a decision tree: the branch body, inline or copied
from `jumpLookup`, coerced to `resultTy` and yielded (`emitSpineYield`). A jump
index missing from `jumpLookup` crashes the compiler.
-}
generateLeafWithJumps : Ctx.Context -> Mono.MonoChoice -> Array (Maybe Mono.MonoExpr) -> MlirType -> DeciderResult
generateLeafWithJumps ctx choice jumpLookup resultTy =
    case choice of
        Mono.Inline branchExpr ->
            yieldLeaf (generateExpr ctx branchExpr) resultTy

        Mono.Jump index ->
            case Array.get index jumpLookup |> Maybe.andThen identity of
                Just branchExpr ->
                    yieldLeaf (generateExpr ctx branchExpr) resultTy

                Nothing ->
                    crash ("generateLeafWithJumps: Jump index " ++ String.fromInt index ++ " not found in jumpLookup")


{-| Returns the leaf whose branch body generated as `branchRes`: its value
coerced to `resultTy`, then yielded (`emitSpineYield`).
-}
yieldLeaf : ExprResult -> MlirType -> DeciderResult
yieldLeaf branchRes resultTy =
    let
        ( coerceOps, finalVar, ctx1 ) =
            coerceResultToType branchRes.ctx branchRes.resultVar branchRes.resultType resultTy

        ( yieldPreOps, yieldOp, ctx2 ) =
            emitSpineYield ctx1 finalVar resultTy
    in
    Yielded
        { body = branchRes.ops ++ coerceOps ++ yieldPreOps
        , yieldOp = yieldOp
        , resultVar = finalVar
        , ctx = ctx2
        }


{-| Generates a `Chain` node: the tests, then `success` if all pass and
`failure` otherwise. A chain of the single test that a Bool is `True` goes to
`generateChainForBoolADTWithJumps`, any other to
`generateChainGeneralWithJumps`.
-}
generateChainWithJumps : Ctx.Context -> NE.Nonempty ( Mono.MonoDtPath, DT.Test ) -> Mono.Decider Mono.MonoChoice -> Mono.Decider Mono.MonoChoice -> Array (Maybe Mono.MonoExpr) -> MlirType -> DeciderResult
generateChainWithJumps ctx testChain success failure jumpLookup resultTy =
    case testChain of
        NE.Nonempty ( path, Test.IsBool True ) [] ->
            generateChainForBoolADTWithJumps ctx path success failure jumpLookup resultTy

        _ ->
            generateChainGeneralWithJumps ctx testChain success failure jumpLookup resultTy


{-| Generates a chain that tests one Bool for `True`: the Bool is read at
`path` as an `i1`, and one `eco.case` of `case_kind` `bool` has `success` under
tag 1 and `failure` under tag 0. The failure branch does not see names bound in
the success branch.
-}
generateChainForBoolADTWithJumps : Ctx.Context -> Mono.MonoDtPath -> Mono.Decider Mono.MonoChoice -> Mono.Decider Mono.MonoChoice -> Array (Maybe Mono.MonoExpr) -> MlirType -> DeciderResult
generateChainForBoolADTWithJumps ctx path success failure jumpLookup resultTy =
    let
        ( pathOps, boolVar, ctx1 ) =
            Patterns.generateMonoDtPath ctx path I1

        thenRes =
            generateDeciderWithJumps ctx1 success jumpLookup resultTy

        ( thenRegion, ctx1a ) =
            mkCaseRegionFromDecider thenRes resultTy

        ctxForElse =
            Ctx.ctxForSiblingRegion ctx1 ctx1a

        elseRes =
            generateDeciderWithJumps ctxForElse failure jumpLookup resultTy

        ( elseRegion, ctx1b ) =
            mkCaseRegionFromDecider elseRes resultTy

        spineCase =
            finishSpineCase ctx1b
                resultTy
                (\cS vS tS -> Ops.ecoCase cS vS boolVar I1 "bool" [ 1, 0 ] [ thenRegion, elseRegion ] tS)
                (\cM pairsM -> Ops.ecoCaseMany cM boolVar I1 "bool" [ 1, 0 ] [ thenRegion, elseRegion ] pairsM)
    in
    Valued
        { ops = pathOps ++ spineCase.ops
        , resultVar = spineCase.resultVar
        , resultType = spineCase.resultType
        , ctx = Ctx.ctxAfterBranchOp ctx1 spineCase.ctx
        }


{-| Generates a chain of tests as nested `eco.case` ops, so that each test
runs only after every earlier one has passed. This matters because a later
test may read a value that exists only when an earlier one holds, such as the
head of a list that must first be tested to be non-empty.
-}
generateChainGeneralWithJumps : Ctx.Context -> NE.Nonempty ( Mono.MonoDtPath, DT.Test ) -> Mono.Decider Mono.MonoChoice -> Mono.Decider Mono.MonoChoice -> Array (Maybe Mono.MonoExpr) -> MlirType -> DeciderResult
generateChainGeneralWithJumps ctx (NE.Nonempty firstTest restTests) success failure jumpLookup resultTy =
    case restTests of
        [] ->
            let
                ( condOps, condVar, ctx1 ) =
                    Patterns.generateMonoTest ctx firstTest

                thenRes =
                    generateDeciderWithJumps ctx1 success jumpLookup resultTy

                ( thenRegion, ctx1a ) =
                    mkCaseRegionFromDecider thenRes resultTy

                ctxForElse =
                    Ctx.ctxForSiblingRegion ctx1 ctx1a

                elseRes =
                    generateDeciderWithJumps ctxForElse failure jumpLookup resultTy

                ( elseRegion, ctx1b ) =
                    mkCaseRegionFromDecider elseRes resultTy

                spineCase =
                    finishSpineCase ctx1b
                        resultTy
                        (\cS vS tS -> Ops.ecoCase cS vS condVar I1 "bool" [ 1, 0 ] [ thenRegion, elseRegion ] tS)
                        (\cM pairsM -> Ops.ecoCaseMany cM condVar I1 "bool" [ 1, 0 ] [ thenRegion, elseRegion ] pairsM)
            in
            Valued
                { ops = condOps ++ spineCase.ops
                , resultVar = spineCase.resultVar
                , resultType = spineCase.resultType
                , ctx = Ctx.ctxAfterBranchOp ctx1 spineCase.ctx
                }

        secondTest :: otherTests ->
            let
                ( firstOps, firstVar, ctx1 ) =
                    Patterns.generateMonoTest ctx firstTest

                thenRes =
                    generateChainGeneralWithJumps ctx1 (NE.Nonempty secondTest otherTests) success failure jumpLookup resultTy

                ( thenRegion, ctx1a ) =
                    mkCaseRegionFromDecider thenRes resultTy

                ctxForElse =
                    Ctx.ctxForSiblingRegion ctx1 ctx1a

                elseRes =
                    generateDeciderWithJumps ctxForElse failure jumpLookup resultTy

                ( elseRegion, ctx1b ) =
                    mkCaseRegionFromDecider elseRes resultTy

                spineCase =
                    finishSpineCase ctx1b
                        resultTy
                        (\cS vS tS -> Ops.ecoCase cS vS firstVar I1 "bool" [ 1, 0 ] [ thenRegion, elseRegion ] tS)
                        (\cM pairsM -> Ops.ecoCaseMany cM firstVar I1 "bool" [ 1, 0 ] [ thenRegion, elseRegion ] pairsM)
            in
            Valued
                { ops = firstOps ++ spineCase.ops
                , resultVar = spineCase.resultVar
                , resultType = spineCase.resultType
                , ctx = Ctx.ctxAfterBranchOp ctx1 spineCase.ctx
                }


{-| Returns the string a string-equality test compares with, and crashes the
compiler on any other test, so that a string fan-out never loses an edge.
-}
extractStringPatternStrict : Test.FanTest -> String
extractStringPatternStrict test =
    case test of
        Test.FStr s ->
            s

        _ ->
            crash "CGEN: expected Test.FStr in string fanout, but got non-string test"


{-| Generates a fan-out as one `eco.case` with an alternative per edge and a
last one for `fallback`.

A fan-out on a tagged union is an `int` case on the constructor index its word
carries. For any other, the case kind and the scrutinee's type come from the
first edge's test (`Patterns.caseKindFromTest`). A string
fan-out is an `eco.case` carrying the edges' strings, with alternatives
numbered from 0; any other carries each edge's tag and a fallback tag that no
edge uses. Each alternative starts from the context after
the scrutinee, so no alternative sees names bound in another.

-}
generateFanOutWithJumps : Ctx.Context -> Mono.MonoDtPath -> NE.Nonempty ( Test.FanTest, Mono.Decider Mono.MonoChoice ) -> Mono.Decider Mono.MonoChoice -> Array (Maybe Mono.MonoExpr) -> MlirType -> DeciderResult
generateFanOutWithJumps ctx path ((NE.Nonempty ( firstTest, _ ) _) as nonemptyEdges) fallback jumpLookup resultTy =
    let
        edges =
            NE.toList nonemptyEdges

        edgeTests =
            List.map Tuple.first edges

        -- A tagged union is dispatched on the index its word carries, as an Int case.
        tagged =
            Patterns.caseKindFromTest firstTest == "ctor" && Ctx.isTagged "Expr.generateFanOutWithJumps" ctx (Mono.dtPathType path)

        caseKind =
            if tagged then
                "int"

            else
                Patterns.caseKindFromTest firstTest

        scrutineeType =
            Patterns.scrutineeTypeFromCaseKind caseKind

        ( pathOps, scrutineeVar, ctx1 ) =
            if tagged then
                Patterns.generateWordTagScrutinee ctx path

            else
                Patterns.generateMonoDtPath ctx path scrutineeType

        ( tags, stringPatterns ) =
            if tagged then
                let
                    edgeTags =
                        List.map (\( test, _ ) -> Patterns.tagIndexOfTest test) edges
                in
                ( edgeTags ++ [ Patterns.firstUnusedIndex edgeTags ], Nothing )

            else if caseKind == "str" then
                let
                    edgeCount =
                        List.length edges

                    altCount =
                        edgeCount + 1

                    patterns =
                        edges
                            |> List.map Tuple.first
                            |> List.map extractStringPatternStrict

                    sequentialTags =
                        List.range 0 (altCount - 1)
                in
                ( sequentialTags, Just patterns )

            else
                let
                    edgeTags =
                        List.map (\( test, _ ) -> Patterns.testToTagInt test) edges

                    fallbackTag =
                        Patterns.computeFallbackTag edgeTests
                in
                ( edgeTags ++ [ fallbackTag ], Nothing )

        ( edgeRegionsReversed, ctx2 ) =
            List.foldl
                (\( _, subTree ) ( accRegions, accCtx ) ->
                    let
                        branchCtx =
                            Ctx.ctxForSiblingRegion ctx1 accCtx

                        subRes =
                            generateDeciderWithJumps branchCtx subTree jumpLookup resultTy

                        ( region, ctxAfterRegion ) =
                            mkCaseRegionFromDecider subRes resultTy
                    in
                    ( region :: accRegions, ctxAfterRegion )
                )
                ( [], ctx1 )
                edges

        edgeRegions =
            List.reverse edgeRegionsReversed

        fallbackCtx =
            Ctx.ctxForSiblingRegion ctx1 ctx2

        fallbackRes =
            generateDeciderWithJumps fallbackCtx fallback jumpLookup resultTy

        ( fallbackRegion, ctx2a ) =
            mkCaseRegionFromDecider fallbackRes resultTy

        allRegions =
            edgeRegions ++ [ fallbackRegion ]

        spineCase =
            finishSpineCase ctx2a
                resultTy
                (\cS vS tS ->
                    case stringPatterns of
                        Just patterns ->
                            Ops.ecoCaseString cS vS scrutineeVar scrutineeType tags patterns allRegions tS

                        Nothing ->
                            Ops.ecoCase cS vS scrutineeVar scrutineeType caseKind tags allRegions tS
                )
                (\cM pairsM ->
                    case stringPatterns of
                        Just patterns ->
                            Ops.ecoCaseStringMany cM scrutineeVar scrutineeType tags patterns allRegions pairsM

                        Nothing ->
                            Ops.ecoCaseMany cM scrutineeVar scrutineeType caseKind tags allRegions pairsM
                )
    in
    Valued
        { ops = pathOps ++ spineCase.ops
        , resultVar = spineCase.resultVar
        , resultType = spineCase.resultType
        , ctx = Ctx.ctxAfterBranchOp ctx1 spineCase.ctx
        }


{-| Returns the region for one `eco.case` alternative from the result of
generating it. A leaf's body is ended by its own `eco.yield`. The value of
any other node, a nested `eco.case`, is coerced to `resultTy` and yielded
(`emitSpineYield`).
-}
mkCaseRegionFromDecider : DeciderResult -> MlirType -> ( MlirRegion, Ctx.Context )
mkCaseRegionFromDecider deciderRes resultTy =
    case deciderRes of
        Yielded leaf ->
            ( Ops.mkRegion [] leaf.body leaf.yieldOp, leaf.ctx )

        Valued caseRes ->
            let
                ( coerceOps, finalVar, ctx1 ) =
                    coerceResultToType caseRes.ctx caseRes.resultVar caseRes.resultType resultTy

                ( yieldPreOps, yieldOp, ctx2 ) =
                    emitSpineYield ctx1 finalVar resultTy
            in
            ( Ops.mkRegion [] (caseRes.ops ++ coerceOps ++ yieldPreOps) yieldOp, ctx2 )


{-| Returns the result type that a `case`, or an `if` on the result spine, declares for a
value of `resultMonoType`. On the result spine, for a tuple whose slot types match the
spine's layout exactly, it is the value-aggregate tuple type, so every branch
is coerced to that aggregate. Otherwise it is the ABI type, also on the spine of a
worker that returns a constructor's fields. `generateCase` and
`generateIf` both use it, so that a spine mixing the two declares one type.
-}
spineResultMlirType : Ctx.Context -> Mono.MonoType -> MlirType
spineResultMlirType ctx resultMonoType =
    case ctx.sretTailLayout of
        Just tailLayout ->
            case resultMonoType of
                Mono.MTuple ts ->
                    if
                        Types.tupleSlotTypes (Types.computeTupleLayout (Mono.tupleMap Hash.value ts))
                            == Types.tupleSlotTypes tailLayout
                    then
                        Ops.aggTupleType (Mono.tupleToList (Types.tupleSlotTypes tailLayout))

                    else
                        Types.monoTypeToAbi resultMonoType

                _ ->
                    Types.monoTypeToAbi resultMonoType

        Nothing ->
            Types.monoTypeToAbi resultMonoType


{-| Generates a `case` (`generateDeciderWithJumps`). A decision tree with at
least one test becomes value-producing `eco.case` ops whose alternatives end in
`eco.yield`; a bare leaf is its branch body and that body's `eco.yield`, with
no `eco.case`. Shared branches, which `jumps` holds by index, are copied into
every leaf that jumps to them rather than emitted once. The result type is
`spineResultMlirType` of `resultMonoType`.
-}
generateCase : Ctx.Context -> Mono.Decider Mono.MonoChoice -> List ( Int, Mono.MonoExpr ) -> Mono.MonoType -> ExprResult
generateCase ctx decider jumps resultMonoType =
    let
        resultMlirType =
            spineResultMlirType ctx resultMonoType

        jumpLookup =
            pairsToSparseArray jumps
    in
    case generateDeciderWithJumps ctx decider jumpLookup resultMlirType of
        Yielded leaf ->
            { ops = leaf.body ++ [ leaf.yieldOp ]
            , resultVar = leaf.resultVar
            , resultType = resultMlirType
            , ctx = leaf.ctx
            }

        Valued caseRes ->
            { caseRes | resultType = resultMlirType }



-- ====== RECORD GENERATION ======


{-| Generates a record from `fields`, which are already in layout order. A
record with no fields is the embedded empty-record constant; any other is an
`eco.construct.record`, and a field the layout stores boxed is boxed for it.
A field the layout stores unboxed is coerced to its slot's ABI type, which
unboxes a field expression that yields `!eco.value`.
The record type is registered in the type table either way.
-}
generateRecordCreate : Ctx.Context -> List Mono.MonoExpr -> Types.RecordLayout -> Mono.MonoType -> ExprResult
generateRecordCreate ctx fields layout recordType =
    let
        ( _, ctxWithType ) =
            Ctx.getOrCreateTypeIdForMonoType recordType ctx
    in
    if layout.fieldCount == 0 then
        let
            ( resultVar, ctx1 ) =
                Ctx.freshVar ctxWithType

            ( ctx2, emptyRecOp ) =
                Ops.ecoConstantEmptyRec ctx1 resultVar
        in
        { ops = [ emptyRecOp ]
        , resultVar = resultVar
        , resultType = Types.ecoValue
        , ctx = ctx2
        }

    else
        let
            ( fieldsOps, fieldVarsWithTypes, ctx1 ) =
                generateExprListTyped ctxWithType fields

            ( boxOpsReversed, boxedFieldVarsReversed, ctx2 ) =
                List.foldl
                    (\( ( var, ssaType ), fieldInfo ) ( opsAcc, varsAcc, ctxAcc ) ->
                        if fieldInfo.isUnboxed then
                            let
                                ( moreOps, slotVar, newCtx ) =
                                    coerceResultToType ctxAcc var ssaType (Types.monoTypeToAbi fieldInfo.monoType)
                            in
                            ( List.reverse moreOps ++ opsAcc, slotVar :: varsAcc, newCtx )

                        else
                            let
                                ( moreOps, boxedVar, newCtx ) =
                                    boxToEcoValue ctxAcc var ssaType
                            in
                            ( List.reverse moreOps ++ opsAcc, boxedVar :: varsAcc, newCtx )
                    )
                    ( [], [], ctx1 )
                    (List.map2 Tuple.pair fieldVarsWithTypes layout.fields)

            boxOps =
                List.reverse boxOpsReversed

            boxedFieldVars =
                List.reverse boxedFieldVarsReversed

            ( resultVar, ctx3 ) =
                Ctx.freshVar ctx2

            fieldVars : List ( String, MlirType, Int )
            fieldVars =
                List.map3
                    (\v field kind ->
                        ( v
                        , if field.isUnboxed then
                            Types.monoTypeToAbi field.monoType

                          else
                            Types.ecoValue
                        , kind
                        )
                    )
                    boxedFieldVars
                    layout.fields
                    (Types.recordSlotKinds layout)

            ( ctx4, constructOp ) =
                Ops.ecoConstructRecord ctx3 resultVar fieldVars
        in
        { ops = fieldsOps ++ boxOps ++ [ constructOp ]
        , resultVar = resultVar
        , resultType = Types.ecoValue
        , ctx = ctx4
        }


{-| Generates a read of the field at layout position `index` of `record`,
whose value is of the ABI type of `fieldType`; `kinds` is the record's slot
kinds, for the projection's `layout` attribute. The layout stores a field
unboxed exactly when its type is Int, Float or Char. A field stored boxed is
read as `!eco.value`; one whose `fieldType` has a primitive ABI crashes the
compiler.
-}
generateRecordAccess : Ctx.Context -> Mono.MonoExpr -> Int -> List Int -> Bool -> Mono.MonoType -> ExprResult
generateRecordAccess ctx record index kinds isUnboxed fieldType =
    let
        recordResult : ExprResult
        recordResult =
            generateExpr ctx record

        ( projectVar, ctx1 ) =
            Ctx.freshVar recordResult.ctx

        fieldMlirType =
            Types.monoTypeToAbi fieldType
    in
    if isUnboxed then
        let
            ( ctx2, projectOp ) =
                Ops.ecoProjectRecord ctx1 projectVar index kinds fieldMlirType recordResult.resultVar
        in
        { ops = recordResult.ops ++ [ projectOp ]
        , resultVar = projectVar
        , resultType = fieldMlirType
        , ctx = ctx2
        }

    else if Types.isEcoValueType fieldMlirType then
        let
            ( ctx2, projectOp ) =
                Ops.ecoProjectRecord ctx1 projectVar index kinds Types.ecoValue recordResult.resultVar
        in
        { ops = recordResult.ops ++ [ projectOp ]
        , resultVar = projectVar
        , resultType = Types.ecoValue
        , ctx = ctx2
        }

    else
        crash "Expr.generateRecordAccess: MONO_029 boxed record field read at a primitive type"


{-| Generates a record update as a new `eco.construct.record`: the record is
evaluated once, each updated field (by layout index in `updates`) is generated
and coerced to its storage type, and every other field is projected from the
old record.
-}
generateRecordUpdate : Ctx.Context -> Mono.MonoExpr -> List ( Int, Mono.MonoExpr ) -> Types.RecordLayout -> ExprResult
generateRecordUpdate ctx record updates layout =
    let
        recordResult : ExprResult
        recordResult =
            generateExpr ctx record

        updateArr : Array (Maybe Mono.MonoExpr)
        updateArr =
            pairsToSparseArray updates

        -- The slot kinds of the old record, for the projection of each field kept.
        kinds =
            Ops.projectionLayout ctx (\_ -> Types.recordSlotKinds layout)

        ( fieldVarsAndTypesReversed, allOpsReversed, finalCtx ) =
            List.foldl
                (\fieldInfo ( accVarsTypes, accOps, accCtx ) ->
                    let
                        storageType =
                            if fieldInfo.isUnboxed then
                                Types.monoTypeToAbi fieldInfo.monoType

                            else
                                Types.ecoValue
                    in
                    case Array.get fieldInfo.index updateArr |> Maybe.andThen identity of
                        Just updateExpr ->
                            let
                                exprResult =
                                    generateExpr accCtx updateExpr

                                ( coerceOps, coercedVar, ctxAfterCoerce ) =
                                    coerceResultToType exprResult.ctx exprResult.resultVar exprResult.resultType storageType
                            in
                            ( ( coercedVar, storageType ) :: accVarsTypes
                            , List.reverse coerceOps ++ List.reverse exprResult.ops ++ accOps
                            , ctxAfterCoerce
                            )

                        Nothing ->
                            let
                                ( projectVar, ctxProj1 ) =
                                    Ctx.freshVar accCtx

                                ( ctxProj2, projectOp ) =
                                    Ops.ecoProjectRecord ctxProj1 projectVar fieldInfo.index kinds storageType recordResult.resultVar
                            in
                            ( ( projectVar, storageType ) :: accVarsTypes
                            , projectOp :: accOps
                            , ctxProj2
                            )
                )
                ( [], List.reverse recordResult.ops, recordResult.ctx )
                layout.fields

        fieldVarsAndTypes =
            List.reverse fieldVarsAndTypesReversed

        allOps =
            List.reverse allOpsReversed

        ( resultVar, ctx1 ) =
            Ctx.freshVar finalCtx

        ( ctx2, constructOp ) =
            Ops.ecoConstructRecord ctx1 resultVar (List.map2 (\( v, t ) k -> ( v, t, k )) fieldVarsAndTypes (Types.recordSlotKinds layout))
    in
    { ops = allOps ++ [ constructOp ]
    , resultVar = resultVar
    , resultType = Types.ecoValue
    , ctx = ctx2
    }



-- ====== TUPLE GENERATION ======


{-| Generates a heap tuple of type `tupleType`, an `eco.construct.tuple2` or
`eco.construct.tuple3`, with its elements prepared by `prepareTupleSlots`. The
tuple type is registered in the type table.
-}
generateTupleCreate : Ctx.Context -> Mono.TupleShape Mono.MonoExpr -> Mono.MonoType -> ExprResult
generateTupleCreate ctx elements tupleType =
    let
        ( _, ctxWithType ) =
            Ctx.getOrCreateTypeIdForMonoType tupleType ctx

        ( layout, ( ops, slots, ctx2 ) ) =
            prepareTupleSlots ctxWithType elements tupleType

        ( resultVar, ctx3 ) =
            Ctx.freshVar ctx2

        ( ctx4, constructOp ) =
            case slots of
                Mono.T2 a b ->
                    Ops.ecoConstructTuple2 ctx3 resultVar a b layout.unboxedBitmap

                Mono.T3 a b c ->
                    Ops.ecoConstructTuple3 ctx3 resultVar a b c layout.unboxedBitmap
    in
    { ops = ops ++ [ constructOp ]
    , resultVar = resultVar
    , resultType = Types.ecoValue
    , ctx = ctx4
    }


{-| Returns the layout of a tuple literal of type `tupleType`, with each element
expression paired with its slot's element type and whether the slot is
unboxed. A tuple literal's type is the `MTuple` of its elements, so any other
type crashes the compile.
-}
tupleLiteralLayout : Mono.TupleShape Mono.MonoExpr -> Mono.MonoType -> ( Types.TupleLayout, Mono.TupleShape ( Mono.MonoExpr, ( Mono.MonoType, Bool ) ) )
tupleLiteralLayout elements tupleType =
    case tupleType of
        Mono.MTuple elementTypes ->
            let
                layout =
                    Types.computeTupleLayout (Mono.tupleMap Hash.value elementTypes)
            in
            case Mono.tupleMap2 Tuple.pair elements layout.elements of
                Just paired ->
                    ( layout, paired )

                Nothing ->
                    crash "Expr.tupleLiteralLayout: MONO_001 tuple literal whose type has another arity"

        _ ->
            crash "Expr.tupleLiteralLayout: MONO_001 tuple literal whose type is not an MTuple"


{-| Generates the elements of a tuple literal of type `tupleType` in order,
then prepares each for its slot: an element the layout stores unboxed is
coerced to its slot's ABI type, which unboxes an element expression that
yields `!eco.value`, and any other element is
boxed. Returns the layout, and the ops with each slot's value and MLIR type.
-}
prepareTupleSlots : Ctx.Context -> Mono.TupleShape Mono.MonoExpr -> Mono.MonoType -> ( Types.TupleLayout, ( List MlirOp, Mono.TupleShape ( String, MlirType ), Ctx.Context ) )
prepareTupleSlots ctx elements tupleType =
    let
        ( layout, paired ) =
            tupleLiteralLayout elements tupleType

        ( generated, ( elemOpsReversed, ctx1 ) ) =
            Mono.tupleMapAccum
                (\( expr, slot ) ( accOps, accCtx ) ->
                    let
                        result : ExprResult
                        result =
                            generateExpr accCtx expr
                    in
                    ( ( ( result.resultVar, result.resultType ), slot )
                    , ( List.reverse result.ops ++ accOps, result.ctx )
                    )
                )
                ( [], ctx )
                paired

        ( slots, ( boxOpsReversed, ctx2 ) ) =
            Mono.tupleMapAccum
                (\( ( var, ssaType ), ( elemType, isUnboxed ) ) ( opsAcc, ctxAcc ) ->
                    if isUnboxed then
                        let
                            slotType =
                                Types.monoTypeToAbi elemType

                            ( moreOps, slotVar, newCtx ) =
                                coerceResultToType ctxAcc var ssaType slotType
                        in
                        ( ( slotVar, slotType ), ( List.reverse moreOps ++ opsAcc, newCtx ) )

                    else
                        let
                            ( moreOps, boxedVar, newCtx ) =
                                boxToEcoValue ctxAcc var ssaType
                        in
                        ( ( boxedVar, Types.ecoValue ), ( List.reverse moreOps ++ opsAcc, newCtx ) )
                )
                ( [], ctx1 )
                generated
    in
    ( layout, ( List.reverse elemOpsReversed ++ List.reverse boxOpsReversed, slots, ctx2 ) )



-- ====== VALUE-AGGREGATE PROMOTION ======


{-| Decides whether the value bound to `name`, a container of `kind`, can be
held as fields and not on the heap while `body` runs: whether an escape walk
over `body` admits every use of `name`.

Only these uses can be admitted: a
destructuring that projects a field of the value; a case whose decision
tree only reaches the value through such projections; an alias `let a = name`,
whose uses are then checked too, unless the alias is in `fwdRefd`;
the value passed whole at a tail call position whose
loop parameter is held as slots of the same shape (`splitParams`); or the
value passed whole to a `$psplit` worker at a position split the same way
(`psplitTable`). Any other use, such as passing it to another function, capturing it in a
closure expression, returning it or binding the name again, makes the answer `False`.

-}
tupleBinderPromotable : Dict.Dict Name.Name Ctx.SplitParamInfo -> Dict.Dict Int Ctx.PsplitInfo -> Set.Set Name.Name -> Name.Name -> Mono.ContainerKind -> Mono.MonoExpr -> Bool
tupleBinderPromotable splitParams psplitTable fwdRefd name kind body =
    walkPromo { kind = kind, fwdRefd = fwdRefd, tailSplitOk = tailSplitAllowSet kind splitParams, callSplits = True }
        (Set.singleton name)
        body
        Set.empty
        |> splitNeedsMet kind psplitTable


{-| Returns the constructor's shape when the call bound to `name` is to be built
as a value aggregate (`eco.make.custom`), and `Nothing` otherwise.

It is when the `aggPromote` flag is on, the call is a saturated direct call to
a constructor's global with at least one field and one argument per field, and
the escape walk of `tupleBinderPromotable` admits every use of `name` in `body`,
where reading the single field of a one-field
constructor also counts. A constructor of a nullable type or of a tagged union is
refused, since its value is not an object with fields. A use that tests the
constructor's tag reads the value whole and is refused too.

-}
promotableCtorCall : Ctx.Context -> Name.Name -> Int -> List Mono.MonoExpr -> Mono.MonoType -> Mono.CallInfo -> Mono.MonoExpr -> Maybe Mono.CtorShape
promotableCtorCall ctx name specId cargs resultType callInfo body =
    let
        -- The test generateCall uses to send a call to the saturated path.
        saturatedDirect =
            case callInfo.callKind of
                Mono.CallDirectFlat ->
                    not (isFunctionMonoType resultType)

                Mono.CallDirectKnownSegmentation ->
                    callInfo.isSingleStageSaturated

                _ ->
                    False
    in
    if not ctx.ecoConfig.aggPromote then
        Nothing

    else if not saturatedDirect then
        Nothing

    else if Ctx.nullableInfo "Expr.promotableCtorCall" ctx resultType /= Nothing then
        -- A nullable value is its field, never an aggregate.
        Nothing

    else if Ctx.isTagged "Expr.promotableCtorCall" ctx resultType then
        -- A tagged union's value is a tagged word, never an aggregate.
        Nothing

    else
        case Kv.get specId ctx.ctorBySpec of
            Just shape ->
                if
                    (List.length cargs == List.length shape.fieldTypes)
                        && not (List.isEmpty cargs)
                        && tupleBinderPromotable ctx.splitAggParams ctx.psplitPromoted ctx.fwdRefdLetNames name (Mono.CustomContainer shape.name) body
                then
                    Just shape

                else
                    Nothing

            Nothing ->
                Nothing


{-| Returns the yield that ends a case alternative whose value is `finalVar`
of type `resultTy`, with any ops needed before it.

Off the result spine, or when `resultTy` is not a value aggregate, this is one
`eco.yield` of the value. On the spine an aggregate is instead projected into
its slots, which are yielded together, a _decomposed yield_, so that the case
returns one result per slot and never an aggregate; `finishSpineCase` rebuilds
the aggregate after the case. An aggregate must not cross out of the block
that made it, because the lowering's GC root tracking cannot follow a pointer
held inside one.

-}
emitSpineYield : Ctx.Context -> String -> MlirType -> ( List MlirOp, MlirOp, Ctx.Context )
emitSpineYield ctx finalVar resultTy =
    case ctx.sretTailLayout of
        Just layout ->
            if Types.isAggValueType resultTy then
                let
                    slotTys =
                        Mono.tupleToList (Types.tupleSlotTypes layout)

                    kinds =
                        Ops.projectionLayout ctx (\_ -> List.map Types.mlirTypeToKind slotTys)

                    ( projOpsRev, pairsRev, ctxA ) =
                        List.foldl
                            (\( idx, slotTy ) ( opsAcc, pairsAcc, ctxAcc ) ->
                                let
                                    ( pv, ctxF ) =
                                        Ctx.freshVar ctxAcc

                                    ( ctxP, projOp ) =
                                        if Mono.tupleArity layout.elements == 2 then
                                            Ops.ecoProjectTuple2Agg ctxF pv idx kinds slotTy ( finalVar, resultTy )

                                        else
                                            Ops.ecoProjectTuple3Agg ctxF pv idx kinds slotTy ( finalVar, resultTy )
                                in
                                ( projOp :: opsAcc, ( pv, slotTy ) :: pairsAcc, ctxP )
                            )
                            ( [], [], ctx )
                            (List.indexedMap Tuple.pair slotTys)

                    ( ctxB, yieldOp ) =
                        Ops.ecoYieldMany ctxA (List.reverse pairsRev)
                in
                ( List.reverse projOpsRev, yieldOp, ctxB )

            else
                let
                    ( ctxA, yieldOp ) =
                        Ops.ecoYield ctx finalVar resultTy
                in
                ( [], yieldOp, ctxA )

        Nothing ->
            let
                ( ctxA, yieldOp ) =
                    Ops.ecoYield ctx finalVar resultTy
            in
            ( [], yieldOp, ctxA )


{-| The ops and value of a case built by `finishSpineCase`, with `newVars`, the
SSA values the ops define outside the case's regions.
-}
type alias SpineCaseResult =
    { ops : List MlirOp
    , resultVar : String
    , resultType : MlirType
    , newVars : List String
    , ctx : Ctx.Context
    }


{-| Builds the `eco.case` whose alternatives are already made, from the two
builders the caller supplies.

Off the result spine, or when `resultTy` is not a value aggregate,
`buildSingle` builds a case with one result of `resultTy`. On the spine an
aggregate result is built with `buildMany`, one result per slot of the spine
layout, matching the decomposed yields of `emitSpineYield`, and an
`eco.make.tuple2` or `eco.make.tuple3` right after the case rebuilds the
aggregate from them.

-}
finishSpineCase :
    Ctx.Context
    -> MlirType
    -> (Ctx.Context -> String -> MlirType -> ( Ctx.Context, MlirOp ))
    -> (Ctx.Context -> List ( String, MlirType ) -> ( Ctx.Context, MlirOp ))
    -> SpineCaseResult
finishSpineCase ctx resultTy buildSingle buildMany =
    let
        singlePath () =
            let
                ( v, ctxA ) =
                    Ctx.freshVar ctx

                ( ctxB, caseOp ) =
                    buildSingle ctxA v resultTy
            in
            { ops = [ caseOp ], resultVar = v, resultType = resultTy, newVars = [ v ], ctx = ctxB }
    in
    case ctx.sretTailLayout of
        Just layout ->
            if Types.isAggValueType resultTy then
                let
                    ( slots, ctxA ) =
                        Ctx.freshSlotVars ctx (Types.tupleSlotTypes layout)

                    pairs =
                        Mono.tupleToList slots

                    ( ctxB, caseOp ) =
                        buildMany ctxA pairs

                    ( aggVar, ctxC ) =
                        Ctx.freshVar ctxB

                    ( ctxD, makeOp ) =
                        case slots of
                            Mono.T2 a b ->
                                Ops.ecoMakeTuple2 ctxC aggVar a b

                            Mono.T3 a b c ->
                                Ops.ecoMakeTuple3 ctxC aggVar a b c
                in
                { ops = [ caseOp, makeOp ]
                , resultVar = aggVar
                , resultType = resultTy
                , newVars = aggVar :: List.map Tuple.first pairs
                , ctx = ctxD
                }

            else
                singlePath ()

        Nothing ->
            singlePath ()


{-| Generates a call on the result spine to a global that has a `$sret` worker
returning exactly the spine's slot types, and the same constructor if the spine's
result is one, as a multi-result call to the worker and an `eco.make.tuple2` or
`eco.make.tuple3` that rebuilds the result as a value aggregate. Returns
`Nothing` for any other call, or off the spine.
-}
trySretFreshLeaf : Ctx.Context -> Mono.MonoExpr -> List Mono.MonoExpr -> Maybe ExprResult
trySretFreshLeaf ctx0 func args =
    case ( ctx0.sretTailLayout, func ) of
        ( Just layout, Mono.MonoVarGlobal _ sid _ ) ->
            case Kv.get sid ctx0.sretPromoted of
                Just info ->
                    if info.slotTypes == Types.tupleSlotTypes layout && Maybe.map .name info.ctor == ctx0.sretTailCtor then
                        let
                            ( callOps, resultPairs, ctxA ) =
                                emitSretCallMulti { ctx0 | sretTailLayout = Nothing } sid args info

                            ( aggVar, ctxB ) =
                                Ctx.freshVar ctxA

                            ( ctxC, makeOp ) =
                                case resultPairs of
                                    Mono.T2 p1 p2 ->
                                        Ops.ecoMakeTuple2 ctxB aggVar p1 p2

                                    Mono.T3 p1 p2 p3 ->
                                        Ops.ecoMakeTuple3 ctxB aggVar p1 p2 p3
                        in
                        Just
                            { ops = callOps ++ [ makeOp ]
                            , resultVar = aggVar
                            , resultType = Ops.aggTupleType (Mono.tupleToList info.slotTypes)
                            , ctx = { ctxC | sretTailLayout = ctx0.sretTailLayout }
                            }

                    else
                        Nothing

                Nothing ->
                    Nothing

        _ ->
            Nothing


{-| Generates a call of a constructor on the result spine of a `$sret` worker that
returns that constructor's fields (`sretTailCtor`), as a value tuple of the
fields. Returns `Nothing` for any other call.
-}
trySretCtorLeaf : Ctx.Context -> Mono.MonoExpr -> List Mono.MonoExpr -> Maybe ExprResult
trySretCtorLeaf ctx0 func args =
    case ( ctx0.sretTailLayout, ctx0.sretTailCtor, func ) of
        ( Just layout, Just ctorName, Mono.MonoVarGlobal _ sid _ ) ->
            case Kv.get sid ctx0.ctorBySpec of
                Just shape ->
                    let
                        asTuple =
                            case ( args, shape.fieldTypes ) of
                                ( [ a, b ], [ ta, tb ] ) ->
                                    Just ( Mono.T2 a b, Mono.mTuple (Mono.T2 ta tb) )

                                ( [ a, b, c ], [ ta, tb, tc ] ) ->
                                    Just ( Mono.T3 a b c, Mono.mTuple (Mono.T3 ta tb tc) )

                                _ ->
                                    Nothing
                    in
                    case asTuple of
                        Just ( elements, tupleType ) ->
                            if
                                shape.name
                                    == ctorName
                                    && Types.tupleSlotTypes (Tuple.first (tupleLiteralLayout elements tupleType))
                                    == Types.tupleSlotTypes layout
                            then
                                let
                                    res =
                                        generateTupleCreateValue { ctx0 | sretTailLayout = Nothing } elements tupleType

                                    resCtx =
                                        res.ctx
                                in
                                Just { res | ctx = { resCtx | sretTailLayout = ctx0.sretTailLayout } }

                            else
                                Nothing

                        Nothing ->
                            Nothing

                Nothing ->
                    Nothing

        _ ->
            Nothing


{-| Generates a call to the `$sret` worker of `specId`: the arguments converted
to the global's signature (`boxToMatchSignatureTyped`), and one result per slot
type of `info`. Returns the ops and the result values with their types.
-}
emitSretCallMulti : Ctx.Context -> Int -> List Mono.MonoExpr -> Ctx.SretInfo -> ( List MlirOp, Mono.TupleShape ( String, MlirType ), Ctx.Context )
emitSretCallMulti ctx specId cargs info =
    let
        ( argOps, argsWithTypes, ctxA ) =
            generateExprListTyped ctx cargs

        funcName =
            specIdToFuncName ctx.registry specId

        ( boxOps, argVarPairs, ctxB ) =
            boxToMatchSignatureTyped ctxA argsWithTypes (Ctx.signatureOf specId ctx).paramTypes

        ( resultPairs, ctxC ) =
            Ctx.freshSlotVars ctxB info.slotTypes

        ( ctxD, callOp ) =
            Ops.ecoCallNamedMulti ctxC (Mono.tupleToList resultPairs) (funcName ++ "$sret") argVarPairs
    in
    ( argOps ++ boxOps ++ [ callOp ], resultPairs, ctxD )


{-| Generates the let binding of `name` to `expr`, and its body, through a
`$sret` worker when that is possible, and returns `Nothing` otherwise.

A `$sret` worker returns each field of its function's result, a tuple or a
constructor, as a separate result (see `Context.SretInfo`). The binding uses it
when `expr` is a saturated direct call to a global that has one, `name` is not
in `fwdRefdLetNames`, and `tupleBinderPromotable` admits the uses of `name`.
A Unit body stands for a loop body held in
`tailRecLetBody`, and without one the binding is refused.

-}
trySretLetBinding : Ctx.Context -> Ctx.Context -> Name.Name -> Mono.MonoExpr -> Mono.MonoExpr -> Maybe ExprResult
trySretLetBinding ctx ctxWithPlaceholders name expr body =
    if Kv.isEmpty ctx.sretPromoted then
        Nothing

    else
        case expr of
            Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) cargs callResultType callInfo ->
                case Kv.get specId ctx.sretPromoted of
                    Just info ->
                        let
                            saturatedDirect =
                                case callInfo.callKind of
                                    Mono.CallDirectFlat ->
                                        not (isFunctionMonoType callResultType)

                                    Mono.CallDirectKnownSegmentation ->
                                        callInfo.isSingleStageSaturated

                                    _ ->
                                        False

                            ( analysisBody, promotionBodyOk ) =
                                case body of
                                    Mono.MonoUnit ->
                                        case ctx.tailRecLetBody of
                                            Just realBody ->
                                                ( realBody, True )

                                            Nothing ->
                                                ( body, False )

                                    _ ->
                                        ( body, True )

                            chainHeadSafe =
                                promotionBodyOk && not (Set.member name ctx.fwdRefdLetNames)
                        in
                        if
                            saturatedDirect
                                && chainHeadSafe
                                && tupleBinderPromotable ctx.splitAggParams ctx.psplitPromoted ctx.fwdRefdLetNames name (sretContainerKind info) analysisBody
                        then
                            Just (emitSretLetBinding ctx ctxWithPlaceholders name specId cargs info body)

                        else
                            Nothing

                    Nothing ->
                        Nothing

            _ ->
                Nothing


{-| Returns the container kind through which the uses of a `$sret` call's
let-bound result read its fields: the tuple's, or the constructor's when the
result is one.
-}
sretContainerKind : Ctx.SretInfo -> Mono.ContainerKind
sretContainerKind info =
    case info.ctor of
        Just shape ->
            Mono.CustomContainer shape.name

        Nothing ->
            Mono.tupleContainerKind info.layout.elements


{-| Generates the let binding of `name` as a call to the `$sret` worker of
`specId`, then `body`. The name is held as the call's results, in
`splitAggParams`, and has no var mapping. After the body the holding is
removed again, except when the body is Unit, the stand-in for a loop body
generated later from the returned context, in which case it is kept.
-}
emitSretLetBinding : Ctx.Context -> Ctx.Context -> Name.Name -> Int -> List Mono.MonoExpr -> Ctx.SretInfo -> Mono.MonoExpr -> ExprResult
emitSretLetBinding ctx ctxWithPlaceholders name specId cargs info body =
    let
        outerSiblings =
            ctx.currentLetSiblings

        ( callOps, resultPairs, ctxD ) =
            emitSretCallMulti ctxWithPlaceholders specId cargs info

        savedSplit =
            ctxD.splitAggParams

        ctxBody =
            { ctxD
                | varMappings = Dict.remove name ctxD.varMappings
                , splitAggParams =
                    Dict.insert name
                        { slots = Mono.tupleToList resultPairs
                        , split =
                            case info.ctor of
                                Just shape ->
                                    Ctx.SplitCtor (Types.computeCtorLayout shape)

                                Nothing ->
                                    Ctx.SplitTuple info.layout
                        }
                        ctxD.splitAggParams
                , sretTailLayout = ctx.sretTailLayout
            }

        bodyResult =
            generateExpr ctxBody body

        bodyCtx =
            bodyResult.ctx

        ctxOut =
            case body of
                Mono.MonoUnit ->
                    { bodyCtx | currentLetSiblings = outerSiblings }

                _ ->
                    { bodyCtx
                        | currentLetSiblings = outerSiblings
                        , splitAggParams = savedSplit
                        , varMappings = Dict.remove name bodyCtx.varMappings
                    }
    in
    { ops = callOps ++ bodyResult.ops
    , resultVar = bodyResult.resultVar
    , resultType = bodyResult.resultType
    , ctx = ctxOut
    }


{-| Tells whether the loop parameter `name` of a tail-recursive function, a
container of `kind`, can be held as scalar slots: whether the escape walk of
`tupleBinderPromotable` admits every use of it in `body`, where it may be passed whole
to the same parameter in a tail call, or to a `$psplit` worker at a position split the
same way. A use of the whole value would have to rebuild it, allocating inside the
loop.
-}
paramSplitAdmissible : Dict.Dict Int Ctx.PsplitInfo -> Mono.ContainerKind -> Name.Name -> Mono.MonoExpr -> Bool
paramSplitAdmissible psplitTable kind name body =
    splitNeedsMet kind psplitTable (paramSplitNeeds kind name body)


{-| What the uses of a value ask of other functions if the value is to be held as
slots: each callee it is passed to whole, with the position. The callee must have a
`$psplit` worker that splits that position the same way.
-}
type alias SplitNeeds =
    Set.Set ( Int, Int )


{-| Returns what must hold of other functions for the parameter `name`, a container of
`kind`, to be held as scalar slots in `body`, or `Nothing` when a use rules it out
whatever they do. It is `paramSplitAdmissible` without the table, and depends on
`body` alone.
-}
paramSplitNeeds : Mono.ContainerKind -> Name.Name -> Mono.MonoExpr -> Maybe SplitNeeds
paramSplitNeeds kind name body =
    walkPromo { kind = kind, fwdRefd = Set.empty, tailSplitOk = Set.singleton name, callSplits = True }
        (Set.singleton name)
        body
        Set.empty


{-| Tells whether there are needs, and `psplitTable` meets them all: every position is
one that a worker splits as a container of `kind`.
-}
splitNeedsMet : Mono.ContainerKind -> Dict.Dict Int Ctx.PsplitInfo -> Maybe SplitNeeds -> Bool
splitNeedsMet kind psplitTable maybeNeeds =
    let
        met : ( Int, Int ) -> Bool
        met ( specId, position ) =
            case Dict.get specId psplitTable |> Maybe.andThen (\info -> List.head (List.drop position info.paramPlans)) of
                Just (Just plan) ->
                    specMatchesKind kind plan.spec

                _ ->
                    False
    in
    case maybeNeeds of
        Just needs ->
            Set.foldl (\need ok -> ok && met need) True needs

        Nothing ->
            False


{-| Returns the names, among the values held as scalar slots, whose split is of
the shape `kind`. A tail call may pass a tracked value whole to a loop parameter
of such a name without the value escaping.
-}
tailSplitAllowSet : Mono.ContainerKind -> Dict.Dict Name.Name Ctx.SplitParamInfo -> Set.Set Name.Name
tailSplitAllowSet kind splitParams =
    Dict.foldl
        (\pName info acc ->
            if splitMatchesKind kind info then
                Set.insert pName acc

            else
                acc
        )
        Set.empty
        splitParams


{-| Tells whether a value held as slots is split as a container of `kind`.
-}
splitMatchesKind : Mono.ContainerKind -> Ctx.SplitParamInfo -> Bool
splitMatchesKind kind info =
    specMatchesKind kind info.split


{-| Tells whether a split is of a container of `kind`: a tuple of the same
arity, or the constructor of the same name.
-}
specMatchesKind : Mono.ContainerKind -> Ctx.SplitSpec -> Bool
specMatchesKind kind spec =
    case ( kind, spec ) of
        ( Mono.Tuple2Container, Ctx.SplitTuple layout ) ->
            Mono.tupleArity layout.elements == 2

        ( Mono.Tuple3Container, Ctx.SplitTuple layout ) ->
            Mono.tupleArity layout.elements == 3

        ( Mono.CustomContainer cname, Ctx.SplitCtor clayout ) ->
            clayout.name == cname

        _ ->
            False


{-| Tells whether the type is a function type.
-}
isFunctionMonoType : Mono.MonoType -> Bool
isFunctionMonoType ty =
    case ty of
        Mono.MFunction _ _ _ ->
            True

        _ ->
            False


{-| Which whole uses of a value the escape walk (`walkPromo`) lets pass, besides an alias.

`kind` is the container the value is. An alias in `fwdRefd` is refused. `tailSplitOk`
are the loop parameters, and with `callSplits` any argument position of a global may be,
where the value is passed on whole. A position is not judged by the walk but returned,
as one of the `SplitNeeds`.

-}
type alias EscapeRules =
    { kind : Mono.ContainerKind
    , fwdRefd : Set.Set Name.Name
    , tailSplitOk : Set.Set Name.Name
    , callSplits : Bool
    }


{-| Walks `expr` for the uses of the tracked names `s`, for the
escape walk of `tupleBinderPromotable`: `Nothing` when it meets a use that is not
admitted, and otherwise `needs` with what the uses ask of other functions added.

An alias `let a = x` of a tracked `x` is tracked too, in the body of its let.
Inside a closure or a nested tail-recursive definition a tracked name may not be
passed whole at all, because tail calls there belong to another loop; and a tracked
name among a closure's parameters or capture names refuses the value.

-}
walkPromo : EscapeRules -> Set.Set Name.Name -> Mono.MonoExpr -> SplitNeeds -> Maybe SplitNeeds
walkPromo rules s expr needs =
    case expr of
        Mono.MonoLiteral _ _ ->
            Just needs

        Mono.MonoUnit ->
            Just needs

        Mono.MonoVarLocal x _ ->
            if Set.member x s then
                Nothing

            else
                Just needs

        Mono.MonoVarGlobal _ _ _ ->
            Just needs

        Mono.MonoVarKernel _ _ _ _ _ ->
            Just needs

        Mono.MonoAccessorValue _ _ _ ->
            Just needs

        Mono.MonoList _ es _ ->
            walkPromoAll rules s es needs

        Mono.MonoTupleCreate _ es _ ->
            walkPromoAll rules s (Mono.tupleToList es) needs

        Mono.MonoRecordCreate fes _ ->
            walkPromoAll rules s (List.map Tuple.second fes) needs

        Mono.MonoRecordAccess e _ _ ->
            walkPromo rules s e needs

        Mono.MonoRecordUpdate base fes _ ->
            walkPromo rules s base needs
                |> Maybe.andThen (walkPromoAll rules s (List.map Tuple.second fes))

        Mono.MonoDestruct (Mono.MonoDestructor bound path _) inner _ ->
            if not (Set.member bound s) && promoPathOk rules.kind s path then
                walkPromo rules s inner needs

            else
                Nothing

        Mono.MonoCase s1 s2 decider jumps _ ->
            if Set.member s1 s || (Set.member s2 s && not (deciderScrutineeOk rules.kind s decider)) then
                Nothing

            else
                walkPromoDecider rules s decider needs
                    |> Maybe.andThen (walkPromoAll rules s (List.map Tuple.second jumps))

        Mono.MonoIf branches final _ ->
            walkPromoAll rules s (final :: List.concatMap (\( c, b ) -> [ c, b ]) branches) needs

        Mono.MonoLet (Mono.MonoDef x rhs) inner _ ->
            if Set.member x s then
                Nothing

            else
                case rhs of
                    Mono.MonoVarLocal y _ ->
                        if Set.member y s then
                            if Set.member x rules.fwdRefd then
                                Nothing

                            else
                                walkPromo rules (Set.insert x s) inner needs

                        else
                            walkPromo rules s inner needs

                    _ ->
                        walkPromo rules s rhs needs
                            |> Maybe.andThen (walkPromo rules s inner)

        Mono.MonoLet (Mono.MonoTailDef x params rhs) inner _ ->
            if Set.member x s || List.any (\( p, _ ) -> Set.member p s) params then
                Nothing

            else
                walkPromo { rules | tailSplitOk = Set.empty, callSplits = False } s rhs needs
                    |> Maybe.andThen (walkPromo rules s inner)

        Mono.MonoCall _ f args _ _ ->
            -- If the call is not redirected to the worker after all, the
            -- aggregate is put on the heap at the call (eco.to_heap).
            case ( f, rules.callSplits ) of
                ( Mono.MonoVarGlobal _ calleeSid _, True ) ->
                    walkPromoArgs rules s calleeSid 0 args needs

                _ ->
                    walkPromo rules s f needs
                        |> Maybe.andThen (walkPromoAll rules s args)

        Mono.MonoTailCall _ args _ ->
            let
                step : ( Name.Name, Mono.MonoExpr ) -> Maybe SplitNeeds -> Maybe SplitNeeds
                step ( pName, argE ) acc =
                    if Set.member pName rules.tailSplitOk && isTracked s argE then
                        acc

                    else
                        Maybe.andThen (walkPromo rules s argE) acc
            in
            List.foldl step (Just needs) args

        Mono.MonoClosure info inner _ ->
            if
                List.any (\( p, _ ) -> Set.member p s) info.params
                    || List.any (\( c, _, _ ) -> Set.member c s) info.captures
            then
                Nothing

            else
                walkPromoAll rules s (List.map (\( _, e, _ ) -> e) info.captures) needs
                    |> Maybe.andThen (walkPromo { rules | tailSplitOk = Set.empty, callSplits = False } s inner)


{-| Tells whether an expression is one of the tracked names `s`.
-}
isTracked : Set.Set Name.Name -> Mono.MonoExpr -> Bool
isTracked s expr =
    case expr of
        Mono.MonoVarLocal v _ ->
            Set.member v s

        _ ->
            False


{-| Runs `walkPromo` on each of `es` with the same tracked set, stopping at the
first that refuses.
-}
walkPromoAll : EscapeRules -> Set.Set Name.Name -> List Mono.MonoExpr -> SplitNeeds -> Maybe SplitNeeds
walkPromoAll rules s es needs =
    case es of
        [] ->
            Just needs

        e :: rest ->
            case walkPromo rules s e needs of
                Just needs1 ->
                    walkPromoAll rules s rest needs1

                Nothing ->
                    Nothing


{-| Runs `walkPromo` on the arguments of a call of the global `callee`, `position` being
that of the first of them. A tracked name passed whole is a need, not a refusal.
-}
walkPromoArgs : EscapeRules -> Set.Set Name.Name -> Int -> Int -> List Mono.MonoExpr -> SplitNeeds -> Maybe SplitNeeds
walkPromoArgs rules s callee position args needs =
    case args of
        [] ->
            Just needs

        arg :: rest ->
            if isTracked s arg then
                walkPromoArgs rules s callee (position + 1) rest (Set.insert ( callee, position ) needs)

            else
                case walkPromo rules s arg needs of
                    Just needs1 ->
                        walkPromoArgs rules s callee (position + 1) rest needs1

                    Nothing ->
                        Nothing


{-| Tells whether a decision tree reaches the tracked names `s` only through
element projections of a container of `kind`. Every chain test, and the value
a fan-out dispatches on, must project first. A `DtUnbox`
step directly on a tracked name is accepted only for a constructor `kind`.
-}
deciderScrutineeOk : Mono.ContainerKind -> Set.Set Name.Name -> Mono.Decider Mono.MonoChoice -> Bool
deciderScrutineeOk kind s decider =
    case decider of
        Mono.Leaf _ ->
            True

        Mono.Chain tests success failure ->
            List.all (\( p, _ ) -> dtProjectingPathOk kind s p) (NE.toList tests)
                && deciderScrutineeOk kind s success
                && deciderScrutineeOk kind s failure

        Mono.FanOut path edges fallback ->
            dtProjectingPathOk kind s path
                && List.all (\( _, d ) -> deciderScrutineeOk kind s d) (NE.toList edges)
                && deciderScrutineeOk kind s fallback


{-| Tells whether a decision-tree path whose value is read reaches a tracked
root only through a projection: the step directly above the root must be a
`DtIndex` of `kind`, or a `DtUnbox` when `kind` is a constructor.
-}
dtProjectingPathOk : Mono.ContainerKind -> Set.Set Name.Name -> Mono.MonoDtPath -> Bool
dtProjectingPathOk kind s path =
    case path of
        Mono.DtRoot r _ ->
            not (Set.member r s)

        Mono.DtIndex _ stepKind _ sub ->
            case sub of
                Mono.DtRoot r _ ->
                    not (Set.member r s) || stepKind == kind

                _ ->
                    dtProjectingPathOk kind s sub

        Mono.DtUnbox _ sub ->
            case sub of
                Mono.DtRoot r _ ->
                    not (Set.member r s) || isCustomKind kind

                _ ->
                    dtProjectingPathOk kind s sub


{-| Runs `walkPromo` on every inline leaf of a decision tree. A leaf that jumps
to a shared branch is checked with the case's branches instead.
-}
walkPromoDecider : EscapeRules -> Set.Set Name.Name -> Mono.Decider Mono.MonoChoice -> SplitNeeds -> Maybe SplitNeeds
walkPromoDecider rules s decider needs =
    case decider of
        Mono.Leaf (Mono.Inline e) ->
            walkPromo rules s e needs

        Mono.Leaf (Mono.Jump _) ->
            Just needs

        Mono.Chain _ success failure ->
            walkPromoDecider rules s success needs
                |> Maybe.andThen (walkPromoDecider rules s failure)

        Mono.FanOut _ edges fallback ->
            List.foldl
                (\( _, d ) acc -> Maybe.andThen (walkPromoDecider rules s d) acc)
                (Just needs)
                (NE.toList edges)
                |> Maybe.andThen (walkPromoDecider rules s fallback)


{-| Tells whether a destructuring path reaches a tracked root only through a
projection: the step directly above the root must be a `MonoIndex` of `kind`,
or, when `kind` is a constructor, a `MonoUnbox`, which reads the single field
of a one-field constructor. A path that is just a tracked root, or that steps
from one by a record field or another container kind, is refused.
-}
promoPathOk : Mono.ContainerKind -> Set.Set Name.Name -> Mono.MonoPath -> Bool
promoPathOk kind s path =
    case path of
        Mono.MonoRoot r _ ->
            not (Set.member r s)

        Mono.MonoIndex _ stepKind _ sub ->
            case sub of
                Mono.MonoRoot r _ ->
                    not (Set.member r s) || stepKind == kind

                _ ->
                    promoPathOk kind s sub

        Mono.MonoField _ _ sub ->
            case sub of
                Mono.MonoRoot r _ ->
                    not (Set.member r s)

                _ ->
                    promoPathOk kind s sub

        Mono.MonoUnbox _ sub ->
            case sub of
                Mono.MonoRoot r _ ->
                    not (Set.member r s) || isCustomKind kind

                _ ->
                    promoPathOk kind s sub


{-| Tells whether the container kind is a constructor.
-}
isCustomKind : Mono.ContainerKind -> Bool
isCustomKind kind =
    case kind of
        Mono.CustomContainer _ ->
            True

        _ ->
            False


{-| Generates a tuple literal as a value aggregate, an `eco.make.tuple2` or
`eco.make.tuple3` of type `!eco.tuple2<..>` or `!eco.tuple3<..>`, which
allocates nothing. Elements are prepared by `prepareTupleSlots`, as for
`generateTupleCreate`, so the slots have the types the heap tuple's would.
-}
generateTupleCreateValue : Ctx.Context -> Mono.TupleShape Mono.MonoExpr -> Mono.MonoType -> ExprResult
generateTupleCreateValue ctx elements monoType =
    let
        ( _, ctxWithType ) =
            Ctx.getOrCreateTypeIdForMonoType monoType ctx

        ( _, ( ops, slots, ctx2 ) ) =
            prepareTupleSlots ctxWithType elements monoType

        ( resultVar, ctx3 ) =
            Ctx.freshVar ctx2

        ( ctx4, makeOp ) =
            case slots of
                Mono.T2 a b ->
                    Ops.ecoMakeTuple2 ctx3 resultVar a b

                Mono.T3 a b c ->
                    Ops.ecoMakeTuple3 ctx3 resultVar a b c
    in
    { ops = ops ++ [ makeOp ]
    , resultVar = resultVar
    , resultType = Ops.aggTupleType (List.map Tuple.second (Mono.tupleToList slots))
    , ctx = ctx4
    }


{-| Generates a constructor call as a value aggregate, an `eco.make.custom` of
type `!eco.custom<..>`, which neither calls the constructor's function nor
allocates. The fields are prepared by `prepareCtorSlots`.
-}
generateCustomCreateValue : Ctx.Context -> Mono.CtorShape -> List Mono.MonoExpr -> ExprResult
generateCustomCreateValue ctx shape args =
    let
        layout =
            Types.computeCtorLayout shape

        ( prepOps, slotPairs, ctx2 ) =
            prepareCtorSlots ctx layout args

        ( resultVar, ctx3 ) =
            Ctx.freshVar ctx2

        ( ctx4, makeOp ) =
            Ops.ecoMakeCustom ctx3 resultVar layout.tag shape.name slotPairs
                |> Tuple.mapSecond (Ops.withCensusId (CtorCensus.idForShape ctx3.ctorCensus shape.name shape.fieldTypes))
    in
    { ops = prepOps ++ [ makeOp ]
    , resultVar = resultVar
    , resultType = Ops.aggCustomType (List.map Tuple.second slotPairs)
    , ctx = ctx4
    }


{-| Generates a constructor call as an `eco.construct.custom` in place, an
`!eco.value` on the heap, with the fields prepared by `prepareCtorSlots` as
for `generateCustomCreateValue`.
-}
generateCustomCreateHeap : Ctx.Context -> Mono.CtorShape -> List Mono.MonoExpr -> ExprResult
generateCustomCreateHeap ctx shape args =
    let
        layout =
            Types.computeCtorLayout shape

        ( prepOps, slotPairs, ctx2 ) =
            prepareCtorSlots ctx layout args

        ( resultVar, ctx3 ) =
            Ctx.freshVar ctx2

        ( ctx4, constructOp ) =
            Ops.ecoConstructCustom ctx3
                resultVar
                layout.tag
                (Name.toElmString layout.name)
                (List.map2 (\( v, t ) k -> ( v, t, k )) slotPairs (Types.ctorSlotKinds layout))
                |> Tuple.mapSecond (Ops.withCensusId (CtorCensus.idForShape ctx3.ctorCensus shape.name shape.fieldTypes))
    in
    { ops = prepOps ++ [ constructOp ]
    , resultVar = resultVar
    , resultType = Types.ecoValue
    , ctx = ctx4
    }


{-| Generates a call of the constructor `shape`, of declaration index `index`,
of a tagged union. A `Bare` constructor's value is its one field, and allocates no
object of its own. A `Boxed` one's is an `eco.construct.custom`. Either is tagged with
`eco.tag_word` when `index` is not 0.
-}
generateTaggedCreate : Ctx.Context -> Mono.CtorShape -> List Mono.MonoExpr -> Int -> Mono.TagForm -> ExprResult
generateTaggedCreate ctx shape args index form =
    let
        ( baseOps, baseVar, ctx1 ) =
            case form of
                Mono.TagBare ->
                    let
                        ( prepOps, slotPairs, ctxP ) =
                            prepareCtorSlots ctx (Types.computeCtorLayout shape) args
                    in
                    case slotPairs of
                        [ ( fieldVar, _ ) ] ->
                            ( prepOps, fieldVar, ctxP )

                        _ ->
                            System.Crash.crash "generateTaggedCreate: a bare constructor without exactly one field"

                _ ->
                    let
                        r =
                            generateCustomCreateHeap ctx shape args
                    in
                    ( r.ops, r.resultVar, r.ctx )
    in
    if index == 0 then
        { ops = baseOps, resultVar = baseVar, resultType = Types.ecoValue, ctx = ctx1 }

    else
        let
            ( taggedVar, ctx2 ) =
                Ctx.freshVar ctx1

            ( ctx3, tagOp ) =
                Ops.ecoTagWord ctx2 taggedVar baseVar index
        in
        { ops = baseOps ++ [ tagOp ], resultVar = taggedVar, resultType = Types.ecoValue, ctx = ctx3 }


{-| Generates the constructor's arguments and converts each to its slot type in
`layout`: the ABI primitive for a field stored unboxed, `!eco.value` for one
stored boxed. An argument is boxed or unboxed as needed; one whose primitive
type differs from its slot's is passed unchanged, labelled with the slot type.
-}
prepareCtorSlots : Ctx.Context -> Types.CtorLayout -> List Mono.MonoExpr -> ( List MlirOp, List ( String, MlirType ), Ctx.Context )
prepareCtorSlots ctx layout args =
    let
        ( argOps, argVarsWithTypes, ctx1 ) =
            generateExprListTyped ctx args

        ( coerceOpsRev, slotPairsRev, ctx2 ) =
            List.foldl
                (\( ( var, ssaType ), field ) ( opsAcc, pairsAcc, ctxAcc ) ->
                    let
                        target =
                            if field.isUnboxed then
                                Types.monoTypeToAbi field.monoType

                            else
                                Types.ecoValue
                    in
                    if ssaType == target then
                        ( opsAcc, ( var, target ) :: pairsAcc, ctxAcc )

                    else if Types.isEcoValueType target then
                        let
                            ( moreOps, boxedVar, newCtx ) =
                                boxToEcoValue ctxAcc var ssaType
                        in
                        ( List.reverse moreOps ++ opsAcc, ( boxedVar, target ) :: pairsAcc, newCtx )

                    else if Types.isEcoValueType ssaType then
                        let
                            ( unboxOps, unboxedVar, newCtx ) =
                                Intrinsics.unboxToType ctxAcc var target
                        in
                        ( List.reverse unboxOps ++ opsAcc, ( unboxedVar, target ) :: pairsAcc, newCtx )

                    else
                        ( opsAcc, ( var, target ) :: pairsAcc, ctxAcc )
                )
                ( [], [], ctx1 )
                (List.map2 Tuple.pair argVarsWithTypes layout.fields)
    in
    ( argOps ++ List.reverse coerceOpsRev, List.reverse slotPairsRev, ctx2 )



-- ====== UNIT GENERATION ======


{-| Generates Unit as the embedded Unit constant.
-}
generateUnit : Ctx.Context -> ExprResult
generateUnit ctx =
    let
        ( var, ctx1 ) =
            Ctx.freshVar ctx

        ( ctx2, unitOp ) =
            Ops.ecoConstantUnit ctx1 var
    in
    { ops = [ unitOp ]
    , resultVar = var
    , resultType = Types.ecoValue
    , ctx = ctx2
    }



-- ====== CHARACTER LITERAL DECODING ======


{-| Returns the code point a Char literal's text stands for. The text is
written by the parser (`Compiler.IR.Source.StringLiteral`): one character, or
an escape `\n`, `\r`, `\t`, `\"`, `\'`, `\\` or `\uXXXX`, where a code
point above `0xFFFF` is a surrogate pair of two `\uXXXX` escapes. So it
always denotes exactly one code point; any other text crashes the compiler.
-}
decodeCharLiteral : String -> Int
decodeCharLiteral value =
    case StringLiteral.codePoints value of
        [ code ] ->
            code

        _ ->
            crash ("Expr.decodeCharLiteral: Char literal text is not one code point: " ++ value)



-- ====== SHAPE HELPERS ======


{-| Returns a record type's fields by name. Record creation, access and
update should be typed by an `MRecord`, so any other type crashes the compiler.
-}
getRecordFields : Mono.MonoType -> Dict.Dict Name.Name (Hashed Mono.MonoType)
getRecordFields monoType =
    case monoType of
        Mono.MRecord fields ->
            fields

        _ ->
            crash "Expr.getRecordFields: MONO_001 record expression whose type is not an MRecord"


{-| Returns an array indexed by the integers of `pairs`, holding each value at
its index and `Nothing` at the indices no pair names. A negative index is
ignored.
-}
pairsToSparseArray : List ( Int, a ) -> Array (Maybe a)
pairsToSparseArray pairs =
    let
        maxIdx =
            List.foldl (\( i, _ ) acc -> max i acc) -1 pairs
    in
    List.foldl (\( i, v ) arr -> Array.set i (Just v) arr) (Array.repeat (maxIdx + 1) Nothing) pairs


{-| Generates a call of a Dynamic kernel that takes the id of a type (`from`,
`witnessFor`), calling `symbol` with the one Elm argument `valueVar` and then the
id of `printType`, which `Compiler.Monomorphize.DynamicTypes` records on the
call. For `from`, an Int, Float or Char is passed unboxed to the variant of `symbol` with
the suffix `_Int`, `_Float` or `_Char`; any other value is boxed if it isn't already.
The type is registered in the type table of the returned context.
-}
generateDynamicTypedCall : Ctx.Context -> List MlirOp -> String -> Maybe Mono.MonoType -> String -> MlirType -> ExprResult
generateDynamicTypedCall ctx1 argOps symbol printType valueVar valueType =
    let
        useType : Mono.MonoType
        useType =
            case printType of
                Just t ->
                    t

                Nothing ->
                    crash ("GenerateMlir.Expr: " ++ symbol ++ " without a use type (Monomorphize.DynamicTypes sets printType on every Dynamic kernel call)")

        ( typeId, ctx1b ) =
            Ctx.getOrCreateTypeIdForMonoType useType ctx1

        rawSuffix : Maybe String
        rawSuffix =
            if symbol == "Eco_Kernel_Dynamic_from_typed" then
                rawPrimitiveSuffix valueType

            else
                Nothing

        ( boxOps, ( calleeValueVar, calleeValueType ), ctx1c ) =
            case rawSuffix of
                Just _ ->
                    ( [], ( valueVar, valueType ), ctx1b )

                Nothing ->
                    let
                        ( ops_, v_, c_ ) =
                            boxIfUnboxed ctx1b valueVar valueType
                    in
                    ( ops_, ( v_, Types.ecoValue ), c_ )

        ( typeIdVar, ctx2a ) =
            Ctx.freshVar ctx1c

        ( ctx2b, typeIdOp ) =
            Ops.arithConstantTypeId ctx2a typeIdVar typeId

        ( resultVar, ctx2c ) =
            Ctx.freshVar ctx2b

        ( ctx2d, callOp ) =
            Ops.ecoCallNamed ctx2c
                resultVar
                (symbol ++ Maybe.withDefault "" rawSuffix)
                [ ( calleeValueVar, calleeValueType )
                , ( typeIdVar, Types.ecoInt )
                ]
                Types.ecoValue
    in
    { ops = argOps ++ boxOps ++ [ typeIdOp, callOp ]
    , resultVar = resultVar
    , resultType = Types.ecoValue
    , ctx = ctx2d
    }


{-| Returns the variant suffix for a value of MLIR type `t` passed unboxed:
`"_Int"` for `i64`, `"_Float"` for `f64`, `"_Char"` for `i32`, and `Nothing` for
any other type, `i1` included.
-}
rawPrimitiveSuffix : MlirType -> Maybe String
rawPrimitiveSuffix t =
    case t of
        I64 ->
            Just "_Int"

        F64 ->
            Just "_Float"

        I32 ->
            Just "_Char"

        _ ->
            Nothing


{-| Boxes `valueVar` of MLIR type `valueType` with `eco.box` unless it is already
an `!eco.value`. Returns the ops, the boxed variable and the context.
-}
boxIfUnboxed : Ctx.Context -> String -> MlirType -> ( List MlirOp, String, Ctx.Context )
boxIfUnboxed ctx valueVar valueType =
    if Types.isEcoValueType valueType then
        ( [], valueVar, ctx )

    else
        let
            ( boxVar, ctx_ ) =
                Ctx.freshVar ctx

            boxAttrs =
                Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr valueType ])

            ( ctx__, boxOp ) =
                Ops.mlirOp ctx_ "eco.box"
                    |> Ops.opBuilder.withOperands [ valueVar ]
                    |> Ops.opBuilder.withResults [ ( boxVar, Types.ecoValue ) ]
                    |> Ops.opBuilder.withAttrs boxAttrs
                    |> Ops.opBuilder.build
        in
        ( [ boxOp ], boxVar, ctx__ )


{-| Generates the value hash of `valueVar` (SSA type `valueType`, Elm value
`valueExpr`), after `argOps`. A tuple, or a record with fields, is hashed field by
field (`generateTypedHash`) when its `HashPlan` has at most 64 nodes. Any other
value, or a bigger one, is hashed by one `eco.hash` op (`generateHashOpWhole`).
-}
generateHashOp : Ctx.Context -> List MlirOp -> Mono.MonoExpr -> String -> MlirType -> ExprResult
generateHashOp ctx argOps valueExpr valueVar valueType =
    let
        plan =
            hashPlanFor (Mono.typeOf valueExpr)

        unrolled =
            case plan of
                HashTuple _ ->
                    True

                HashRecord _ ->
                    True

                _ ->
                    False
    in
    -- An unboxed primitive, or a plan too big to unroll, is hashed whole.
    if unrolled && not (List.member valueType [ I64, F64, I32, I1 ]) && hashPlanSize plan <= 64 then
        generateTypedHash ctx argOps valueExpr valueVar valueType plan

    else
        generateHashOpWhole ctx argOps valueExpr valueVar valueType


{-| Generates `Hash.hashed (Ctor ...)` when `argOps` end in the
`eco.construct.custom` that builds `valueVar`, possibly tagged by an
`eco.tag_word`, and returns `Nothing` when they end otherwise.

The construct is given a slot for its own hash (`hash_slot`), and an
`eco.hashed.view` of the constructed word follows it. The view is the `Hashed`,
so no wrapper is allocated. It stores 0 in the slot, which is filled the first
time the hash is read. Nothing allocates between the construct and the view.

-}
generateHashedConstruct : Ctx.Context -> List MlirOp -> String -> Maybe ExprResult
generateHashedConstruct ctx argOps valueVar =
    let
        produces v op =
            List.map Tuple.first op.results == [ v ]

        -- the ops before the construct, the construct, the tag_word after it
        split =
            case List.reverse argOps of
                last :: beforeLast :: restRev ->
                    if produces valueVar last && last.name == "eco.tag_word" then
                        case last.operands of
                            [ base ] ->
                                if produces base beforeLast && beforeLast.name == "eco.construct.custom" then
                                    Just ( List.reverse restRev, beforeLast, [ last ] )

                                else
                                    Nothing

                            _ ->
                                Nothing

                    else if produces valueVar last && last.name == "eco.construct.custom" then
                        Just ( List.reverse (beforeLast :: restRev), last, [] )

                    else
                        Nothing

                [ last ] ->
                    if produces valueVar last && last.name == "eco.construct.custom" then
                        Just ( [], last, [] )

                    else
                        Nothing

                [] ->
                    Nothing
    in
    case split of
        Just ( before, constructOp, tagOps ) ->
            let
                ( hashVar, ctx1 ) =
                    Ctx.freshVar ctx

                ( ctx2, zeroOp ) =
                    Ops.arithConstantInt ctx1 hashVar 0

                ( viewVar, ctx3 ) =
                    Ctx.freshVar ctx2

                ( ctx4, viewOp ) =
                    Ops.mlirOp ctx3 "eco.hashed.view"
                        |> Ops.opBuilder.withOperands [ valueVar, hashVar ]
                        |> Ops.opBuilder.withResults [ ( viewVar, Types.ecoValue ) ]
                        |> Ops.opBuilder.withAttrs
                            (Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr Types.ecoValue, TypeAttr I64 ]))
                        |> Ops.opBuilder.build

                slotted =
                    { constructOp | attrs = Dict.insert "hash_slot" UnitAttr constructOp.attrs }
            in
            Just
                { ops = before ++ [ zeroOp, slotted ] ++ tagOps ++ [ viewOp ]
                , resultVar = viewVar
                , resultType = Types.ecoValue
                , ctx = ctx4
                }

        Nothing ->
            Nothing


{-| How a typed chain hashes a value of a given type. A chain does what the
runtime's walker (ValueHash.cpp) does for the value, in the same order.

`HashPrim kind mlirType` is an Int, Float or Char, a Bool (kind `boolword`, its
True or False constant word) or a String, mixed in by one `eco.hash.mix` of that
kind.

`HashTuple` is a tuple, with a way to get from the path of the tuple to that of
each element, and the element's plan. Its elements are hashed inline.

`HashRecord` is a record with fields, as `HashTuple`, in heap slot order.

`HashHashed` is a `Hash.Hashed` of eco/system. Its stored hash is mixed in, and
the value it holds is not walked.

`HashWalk` is a value of any other type, such as a list or a custom type. It is
read as a boxed word and handed to the walker, which goes on from the chain's
state (`eco.hash.walk`).

-}
type HashPlan
    = HashPrim String MlirType
    | HashTuple (List ( Mono.MonoPath -> Mono.MonoPath, HashPlan ))
    | HashRecord (List ( Mono.MonoPath -> Mono.MonoPath, HashPlan ))
    | HashHashed
    | HashWalk


{-| Returns the `HashPlan` of a value of type `monoType`.
-}
hashPlanFor : Mono.MonoType -> HashPlan
hashPlanFor monoType =
    case Types.monoTypeToAbi monoType of
        I64 ->
            HashPrim "int" I64

        F64 ->
            HashPrim "float" F64

        I32 ->
            HashPrim "char" I32

        _ ->
            case monoType of
                Mono.MBool ->
                    HashPrim "boolword" Types.ecoValue

                Mono.MString ->
                    HashPrim "string" Types.ecoValue

                Mono.MTuple shape ->
                    let
                        elems =
                            List.map Hash.value (Mono.tupleToList shape)

                        container =
                            if List.length elems == 2 then
                                Mono.Tuple2Container

                            else
                                Mono.Tuple3Container
                    in
                    HashTuple (List.indexedMap (\i elemType -> ( \root -> Mono.MonoIndex i container elemType root, hashPlanFor elemType )) elems)

                Mono.MRecord fields ->
                    let
                        layout =
                            Types.computeRecordLayout fields
                    in
                    if layout.fieldCount < 1 then
                        HashWalk

                    else
                        layout.fields
                            |> List.sortBy .index
                            |> List.map (\f -> ( \root -> Mono.MonoField f.name f.monoType root, hashPlanFor f.monoType ))
                            |> HashRecord

                Mono.MCustom home "Hashed" _ ->
                    if home == hashModule then
                        HashHashed

                    else
                        HashWalk

                _ ->
                    HashWalk


{-| The module `Hash` of eco/system, the home of `Hashed`.
-}
hashModule : ModuleName.Canonical
hashModule =
    ModuleName.Canonical Pkg.ecoSystem "Hash"


{-| Returns the number of nodes of a plan, which bounds the code a typed chain
emits.
-}
hashPlanSize : HashPlan -> Int
hashPlanSize plan =
    case plan of
        HashTuple fields ->
            1 + List.sum (List.map (Tuple.second >> hashPlanSize) fields)

        HashRecord fields ->
            1 + List.sum (List.map (Tuple.second >> hashPlanSize) fields)

        _ ->
            1


{-| The nesting depth at which the value hash stops looking into tuples and
records. It must equal `kMaxDepth` in ValueHash.cpp, so that a typed chain gives
the number the runtime's walker gives.
-}
hashMaxDepth : Int
hashMaxDepth =
    16


{-| The item budget a value hash starts with: how many record fields, list
elements and the like it looks at before it stops. It must equal `kMaxItems` in
ValueHash.cpp, for the same reason as `hashMaxDepth`.
-}
hashMaxItems : Int
hashMaxItems =
    256


{-| Generates the hash of a tuple or record by its `HashPlan`: from the walker's
start state and item budget, the chain of `hashNodeOps`, then `eco.hash.finish`.
It is meant to give the number the runtime's walker gives for the value, bounds
included.
-}
generateTypedHash : Ctx.Context -> List MlirOp -> Mono.MonoExpr -> String -> MlirType -> HashPlan -> ExprResult
generateTypedHash ctx argOps valueExpr valueVar valueType plan =
    let
        monoType =
            Mono.typeOf valueExpr

        rootName =
            "__hash_root" ++ String.dropLeft 1 valueVar

        ctx0 =
            Ctx.addVarMapping rootName valueVar valueType ctx

        ( offsetVar, ctx1 ) =
            Ctx.freshVar ctx0

        ( ctx2, offsetOp ) =
            Ops.arithConstantInt ctx1 offsetVar 2166136261

        ( itemsVar, ctx3 ) =
            Ctx.freshVar ctx2

        ( ctx4, itemsOp ) =
            Ops.arithConstantInt ctx3 itemsVar hashMaxItems

        ( chainOps, ( stateVar, _ ), ctx5 ) =
            hashNodeOps ctx4 (Mono.MonoRoot rootName monoType) plan 0 ( offsetVar, itemsVar )

        ( resultVar, ctx6 ) =
            Ctx.freshVar ctx5

        ( ctx7, finishOp ) =
            Ops.mlirOp ctx6 "eco.hash.finish"
                |> Ops.opBuilder.withOperands [ stateVar ]
                |> Ops.opBuilder.withResults [ ( resultVar, I64 ) ]
                |> Ops.opBuilder.withAttrs (Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr I64 ]))
                |> Ops.opBuilder.build
    in
    { ops = argOps ++ [ offsetOp, itemsOp ] ++ chainOps ++ [ finishOp ]
    , resultVar = resultVar
    , resultType = I64
    , ctx = ctx7
    }


{-| Generates the walker's step for the value at `path` (read with the
pattern-matching path code) at nesting `depth`, from the state `( h, items )`
(both `i64`), and returns the ops and the new state.

As in the walker, an Int, Float, Char, Bool, String or `Hashed` is mixed in
whatever the bounds. A tuple or record is skipped at `hashMaxDepth` or deeper,
which is known here, and when no items are left, for which an `arith.select`
keeps the old state. Its marker comes first. A record's fields each need an item
left and use one up, a tuple's use none, and the fields are one level deeper.
Anything else is an `eco.hash.walk`.

-}
hashNodeOps : Ctx.Context -> Mono.MonoPath -> HashPlan -> Int -> ( String, String ) -> ( List MlirOp, ( String, String ), Ctx.Context )
hashNodeOps ctx path plan depth ( h, items ) =
    case plan of
        HashPrim kind mlirType ->
            let
                ( projOps, fieldVar, ctx1 ) =
                    Patterns.generateMonoPath ctx path mlirType

                ( mixOp, h1, ctx2 ) =
                    hashMixOp ctx1 h fieldVar mlirType kind []
            in
            ( projOps ++ [ mixOp ], ( h1, items ), ctx2 )

        HashWalk ->
            let
                ( projOps, fieldVar, ctx1 ) =
                    Patterns.generateMonoPath ctx path Types.ecoValue

                ( h1, ctx2 ) =
                    Ctx.freshVar ctx1

                ( items1, ctx3 ) =
                    Ctx.freshVar ctx2

                ( ctx4, walkOp ) =
                    Ops.mlirOp ctx3 "eco.hash.walk"
                        |> Ops.opBuilder.withOperands [ h, items, fieldVar ]
                        |> Ops.opBuilder.withResults [ ( h1, I64 ), ( items1, I64 ) ]
                        |> Ops.opBuilder.withAttrs
                            (Dict.fromList
                                [ ( "_operand_types", ArrayAttr Nothing [ TypeAttr I64, TypeAttr I64, TypeAttr Types.ecoValue ] )
                                , ( "depth", IntAttr (Just I64) depth )
                                ]
                            )
                        |> Ops.opBuilder.build
            in
            ( projOps ++ [ walkOp ], ( h1, items1 ), ctx4 )

        HashHashed ->
            let
                ( projOps, fieldVar, ctx1 ) =
                    Patterns.generateMonoPath ctx path Types.ecoValue

                ( mixOp, h1, ctx2 ) =
                    hashMixOp ctx1 h fieldVar Types.ecoValue "hashed" []
            in
            ( projOps ++ [ mixOp ], ( h1, items ), ctx2 )

        HashTuple fields ->
            hashAggregateOps ctx path 7 False fields depth ( h, items )

        HashRecord fields ->
            hashAggregateOps ctx path 11 True fields depth ( h, items )


{-| Generates the step for a tuple (`marker` 7, `counted` False) or a record
(`marker` 11, `counted` True), as `hashNodeOps` describes.
-}
hashAggregateOps : Ctx.Context -> Mono.MonoPath -> Int -> Bool -> List ( Mono.MonoPath -> Mono.MonoPath, HashPlan ) -> Int -> ( String, String ) -> ( List MlirOp, ( String, String ), Ctx.Context )
hashAggregateOps ctx path marker counted fields depth ( h, items ) =
    if depth >= hashMaxDepth then
        ( [], ( h, items ), ctx )

    else
        let
            ( markOp, hm, ctx1 ) =
                hashMixOp ctx h h I64 "marker" [ ( "marker", IntAttr (Just I64) marker ) ]

            ( fieldOps, ( hEnd, itemsEnd ), ctx2 ) =
                List.foldl
                    (\( fieldPath, sub ) ( opsAcc, ( hf, itf ), ctxF ) ->
                        let
                            ( subOps, ( hs, its ), ctxS ) =
                                hashNodeOps ctxF (fieldPath path) sub (depth + 1) ( hf, itf )
                        in
                        if counted then
                            let
                                ( gateOps, ( hg, itg ), ctxG ) =
                                    hashGateOps ctxS itf ( hs, its, True ) ( hf, itf )
                            in
                            ( opsAcc ++ subOps ++ gateOps, ( hg, itg ), ctxG )

                        else
                            ( opsAcc ++ subOps, ( hs, its ), ctxS )
                    )
                    ( [ markOp ], ( hm, items ), ctx1 )
                    fields

            ( outerOps, out, ctx3 ) =
                hashGateOps ctx2 items ( hEnd, itemsEnd, False ) ( h, items )
        in
        ( fieldOps ++ outerOps, out, ctx3 )


{-| Selects, by `itemsBefore > 0`, the state `( hNew, itemsNew )` (with one item
used up when `consume`) or the state `( hOld, itemsOld )`.
-}
hashGateOps : Ctx.Context -> String -> ( String, String, Bool ) -> ( String, String ) -> ( List MlirOp, ( String, String ), Ctx.Context )
hashGateOps ctx itemsBefore ( hNew, itemsNew, consume ) ( hOld, itemsOld ) =
    let
        ( zeroVar, ctx1 ) =
            Ctx.freshVar ctx

        ( ctx2, zeroOp ) =
            Ops.arithConstantInt ctx1 zeroVar 0

        ( condVar, ctx3 ) =
            Ctx.freshVar ctx2

        ( ctx4, condOp ) =
            Ops.arithCmpI ctx3 Ops.CmpSgt condVar ( itemsBefore, I64 ) ( zeroVar, I64 )

        ( usedOps, itemsUsed, ctx5 ) =
            if consume then
                let
                    ( oneVar, c1 ) =
                        Ctx.freshVar ctx4

                    ( c2, oneOp ) =
                        Ops.arithConstantInt c1 oneVar 1

                    ( subVar, c3 ) =
                        Ctx.freshVar c2

                    ( c4, subOp ) =
                        Ops.mlirOp c3 "arith.subi"
                            |> Ops.opBuilder.withOperands [ itemsNew, oneVar ]
                            |> Ops.opBuilder.withResults [ ( subVar, I64 ) ]
                            |> Ops.opBuilder.withAttrs (Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr I64, TypeAttr I64 ]))
                            |> Ops.opBuilder.build
                in
                ( [ oneOp, subOp ], subVar, c4 )

            else
                ( [], itemsNew, ctx4 )

        select c a b ctxS =
            let
                ( var, ctxT ) =
                    Ctx.freshVar ctxS

                ( ctxU, op ) =
                    Ops.mlirOp ctxT "arith.select"
                        |> Ops.opBuilder.withOperands [ c, a, b ]
                        |> Ops.opBuilder.withResults [ ( var, I64 ) ]
                        |> Ops.opBuilder.withAttrs (Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr I1, TypeAttr I64, TypeAttr I64 ]))
                        |> Ops.opBuilder.build
            in
            ( op, var, ctxU )

        ( hSel, hVar, ctx6 ) =
            select condVar hNew hOld ctx5

        ( itSel, itVar, ctx7 ) =
            select condVar itemsUsed itemsOld ctx6
    in
    ( [ zeroOp, condOp ] ++ usedOps ++ [ hSel, itSel ], ( hVar, itVar ), ctx7 )


{-| Builds an `eco.hash.mix` of `operand` (of type `operandType`) of kind `kind`
into the state `state`. Returns the op, the variable of the new state and the
context.
-}
hashMixOp : Ctx.Context -> String -> String -> MlirType -> String -> List ( String, MlirAttr ) -> ( MlirOp, String, Ctx.Context )
hashMixOp ctx state operand operandType kind extraAttrs =
    let
        ( resVar, ctxA ) =
            Ctx.freshVar ctx

        ( ctxB, op ) =
            Ops.mlirOp ctxA "eco.hash.mix"
                |> Ops.opBuilder.withOperands [ state, operand ]
                |> Ops.opBuilder.withResults [ ( resVar, I64 ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.fromList
                        ([ ( "_operand_types", ArrayAttr Nothing [ TypeAttr I64, TypeAttr operandType ] )
                         , ( "kind", StringAttr kind )
                         ]
                            ++ extraAttrs
                        )
                    )
                |> Ops.opBuilder.build
    in
    ( op, resVar, ctxB )


{-| Generates one `eco.hash` of the whole value, after `argOps`. Its `kind` says
how the operand is held: `int`, `float`, `char` or `bool` for an unboxed
primitive, `string` for a String, `hashed` for a `Hash.Hashed`, and `value` for
anything else.
-}
generateHashOpWhole : Ctx.Context -> List MlirOp -> Mono.MonoExpr -> String -> MlirType -> ExprResult
generateHashOpWhole ctx argOps valueExpr valueVar valueType =
    let
        primitiveKind =
            case valueType of
                I64 ->
                    Just "int"

                F64 ->
                    Just "float"

                I32 ->
                    Just "char"

                I1 ->
                    Just "bool"

                _ ->
                    Nothing

        ( boxOps, ( operandVar, operandType ), ctx1 ) =
            case primitiveKind of
                Just _ ->
                    ( [], ( valueVar, valueType ), ctx )

                Nothing ->
                    if Types.isEcoValueType valueType then
                        ( [], ( valueVar, Types.ecoValue ), ctx )

                    else
                        let
                            ( boxVar, ctxB ) =
                                Ctx.freshVar ctx

                            ( ctxC, boxOp ) =
                                Ops.mlirOp ctxB "eco.box"
                                    |> Ops.opBuilder.withOperands [ valueVar ]
                                    |> Ops.opBuilder.withResults [ ( boxVar, Types.ecoValue ) ]
                                    |> Ops.opBuilder.withAttrs
                                        (Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr valueType ]))
                                    |> Ops.opBuilder.build
                        in
                        ( [ boxOp ], ( boxVar, Types.ecoValue ), ctxC )

        kind =
            case primitiveKind of
                Just k ->
                    k

                Nothing ->
                    case hashPlanFor (Mono.typeOf valueExpr) of
                        HashPrim "string" _ ->
                            "string"

                        HashHashed ->
                            "hashed"

                        _ ->
                            "value"

        ( resultVar, ctx2 ) =
            Ctx.freshVar ctx1

        ( ctx3, hashOp ) =
            Ops.mlirOp ctx2 "eco.hash"
                |> Ops.opBuilder.withOperands [ operandVar ]
                |> Ops.opBuilder.withResults [ ( resultVar, I64 ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.fromList
                        [ ( "_operand_types", ArrayAttr Nothing [ TypeAttr operandType ] )
                        , ( "kind", StringAttr kind )
                        ]
                    )
                |> Ops.opBuilder.build
    in
    { ops = argOps ++ boxOps ++ [ hashOp ]
    , resultVar = resultVar
    , resultType = I64
    , ctx = ctx3
    }



-- ====== JSARRAY SPAN TEMPLATES ======


{-| Generates a saturated call of the function `home.name` as one op that stands for the
whole call, the callback's calls included. Returns `Nothing` when the call is to be
generated in another way. `args` are the call's arguments
in the kernel's order, already generated as `argsWithTypes` after `argOps`.

These kernels have such an op, while the setting named is on:

  - `map`, `indexedMap`, `initialize`, `foldl` and `foldr` of JsArray, under
    `arrayTemplates`.
  - `foldl`, `foldr`, `any`, `all`, `map` and `filter` of String, and `isSubChar`
    of elm/parser's Parser, under `Config.stringTemplatesOn`.
  - `map2` to `map5` and `sortWith` of List, under `list.chunks`.

The op takes the closure, then the kernel's other operands, then what the closure
holds: its captures, or the arguments of a partial application. Those are
projected out of the closure here, once, when the call has a `callbackStamp`,
which also names the function in the attribute `callee`. Without a stamp the
closure is applied.

The result is also `Nothing` when a container operand's type has a type variable in
it, or when the callback's type does not take the number of arguments the kernel
passes in whole stages.

-}
generateArrayTemplate : Ctx.Context -> List MlirOp -> String -> String -> List Mono.MonoExpr -> List ( String, MlirType ) -> Mono.MonoType -> Mono.CallInfo -> Maybe ExprResult
generateArrayTemplate ctx argOps home name args argsWithTypes resultType callInfo =
    let
        array opName cb others appArity elemParam folds =
            Just
                { opName = opName
                , callback = cb
                , others = others
                , appArity = appArity
                , elemParam = elemParam
                , withElemKind = True
                , withInKinds = False
                , result =
                    if folds then
                        FromCallback

                    else
                        Boxed
                }

        string opName cb others appArity result =
            Just
                { opName = opName
                , callback = cb
                , others = others
                , appArity = appArity
                , elemParam = Nothing
                , withElemKind = False
                , withInKinds = False
                , result = result
                }

        -- List.map2-map5: the lists, each element's kind in `in_kinds`.
        list opName cb lists =
            Just
                { opName = opName
                , callback = cb
                , others = List.map (\l -> ( l, Nothing )) lists
                , appArity = List.length lists
                , elemParam = Nothing
                , withElemKind = False
                , withInKinds = True
                , result = Boxed
                }

        accOf acc =
            ( acc, Just (Mono.typeOf (Tuple.first acc)) )

        pairs =
            List.map2 Tuple.pair args argsWithTypes

        shape =
            if home == "JsArray" && ctx.ecoConfig.arrayTemplates then
                case ( name, pairs ) of
                    ( "map", [ cb, arr ] ) ->
                        array "eco.array.map" cb [ ( arr, Nothing ) ] 1 (Just 0) False

                    ( "indexedMap", [ cb, offset, arr ] ) ->
                        array "eco.array.indexed_map" cb [ ( offset, Just Mono.MInt ), ( arr, Nothing ) ] 2 (Just 1) False

                    ( "initialize", [ size, offset, cb ] ) ->
                        array "eco.array.initialize" cb [ ( size, Just Mono.MInt ), ( offset, Just Mono.MInt ) ] 1 Nothing False

                    ( "foldl", [ cb, acc, arr ] ) ->
                        array "eco.array.foldl" cb [ accOf acc, ( arr, Nothing ) ] 2 (Just 0) True

                    ( "foldr", [ cb, acc, arr ] ) ->
                        array "eco.array.foldr" cb [ accOf acc, ( arr, Nothing ) ] 2 (Just 0) True

                    _ ->
                        Nothing

            else if home == "String" && Config.stringTemplatesOn ctx.ecoConfig then
                case ( name, pairs ) of
                    ( "foldl", [ cb, acc, str ] ) ->
                        string "eco.string.foldl" cb [ accOf acc, ( str, Nothing ) ] 2 FromCallback

                    ( "foldr", [ cb, acc, str ] ) ->
                        string "eco.string.foldr" cb [ accOf acc, ( str, Nothing ) ] 2 FromCallback

                    ( "any", [ cb, str ] ) ->
                        string "eco.string.any" cb [ ( str, Nothing ) ] 1 Boxed

                    ( "all", [ cb, str ] ) ->
                        string "eco.string.all" cb [ ( str, Nothing ) ] 1 Boxed

                    ( "map", [ cb, str ] ) ->
                        string "eco.string.map" cb [ ( str, Nothing ) ] 1 Boxed

                    ( "filter", [ cb, str ] ) ->
                        string "eco.string.filter" cb [ ( str, Nothing ) ] 1 Boxed

                    _ ->
                        Nothing

            else if home == "List" && ctx.ecoConfig.list.chunks then
                case ( name, pairs ) of
                    ( "map2", cb :: ((_ :: _ :: []) as lists) ) ->
                        list "eco.list.map2" cb lists

                    ( "map3", cb :: ((_ :: _ :: _ :: []) as lists) ) ->
                        list "eco.list.map3" cb lists

                    ( "map4", cb :: ((_ :: _ :: _ :: _ :: []) as lists) ) ->
                        list "eco.list.map4" cb lists

                    ( "map5", cb :: ((_ :: _ :: _ :: _ :: _ :: []) as lists) ) ->
                        list "eco.list.map5" cb lists

                    -- The comparator takes two elements of the one list, so
                    -- in_kinds (from its parameters) holds the element kind twice.
                    ( "sortWith", [ cb, xs ] ) ->
                        Just
                            { opName = "eco.list.sort_with"
                            , callback = cb
                            , others = [ ( xs, Nothing ) ]
                            , appArity = 2
                            , elemParam = Nothing
                            , withElemKind = False
                            , withInKinds = True
                            , result = Boxed
                            }

                    _ ->
                        Nothing

            else if home == "Parser" && Config.stringTemplatesOn ctx.ecoConfig then
                case ( name, pairs ) of
                    ( "isSubChar", [ cb, offset, str ] ) ->
                        string "eco.parser.is_sub_char" cb [ ( offset, Just Mono.MInt ), ( str, Nothing ) ] 1 RawInt

                    _ ->
                        Nothing

            else
                Nothing
    in
    shape
        |> Maybe.andThen
            (\sh ->
                if List.any (\( ( e, _ ), given ) -> given == Nothing && Mono.containsAnyMVar (Mono.typeOf e)) sh.others then
                    -- A container whose element type is a type variable (the call in a
                    -- polymorphic kernel's own forwarder, `List.sortWith` used as a value) may
                    -- hold unboxed elements: a List Int's cells keep their Int heads when passed as
                    -- `List a`. A template reads elements at a static kind, so the kernel, which
                    -- reads each element's kind at run time, keeps the call.
                    Nothing

                else
                    peelCallbackParams sh.appArity (Mono.typeOf (Tuple.first sh.callback))
                        |> Maybe.map (\( params, ret ) -> generateArrayTemplateOp ctx argOps sh params ret callInfo)
            )


{-| Returns the parameter types and the result of a callback of type `t` applied
to `n` arguments across its stages, or `Nothing` when no stage ends at exactly
`n` arguments.
-}
peelCallbackParams : Int -> Mono.MonoType -> Maybe ( List Mono.MonoType, Mono.MonoType )
peelCallbackParams n t =
    if n == 0 then
        Just ( [], t )

    else
        case t of
            Mono.MFunction _ fargs fret ->
                let
                    params =
                        List.map Hash.value fargs
                in
                if List.length params > n then
                    Nothing

                else
                    peelCallbackParams (n - List.length params) (Hash.value fret)
                        |> Maybe.map (\( rest, ret ) -> ( params ++ rest, ret ))

            _ ->
                Nothing


{-| What a callback op returns.

`FromCallback` is a value of the callback's own result type, for a fold, whose
result is its accumulator.

`Boxed` is an `!eco.value`: an array, a list, a String or a boxed Bool.

`RawInt` is an `i64`, for `eco.parser.is_sub_char`.

-}
type TemplateResult
    = FromCallback
    | Boxed
    | RawInt


{-| Generates the callback op `sh` describes, for `generateArrayTemplate`, given
the callback's parameter types `params` and result `ret`.
-}
generateArrayTemplateOp :
    Ctx.Context
    -> List MlirOp
    ->
        { opName : String
        , callback : ( Mono.MonoExpr, ( String, MlirType ) )
        , others : List ( ( Mono.MonoExpr, ( String, MlirType ) ), Maybe Mono.MonoType )
        , appArity : Int
        , elemParam : Maybe Int
        , withElemKind : Bool
        , withInKinds : Bool
        , result : TemplateResult
        }
    -> List Mono.MonoType
    -> Mono.MonoType
    -> Mono.CallInfo
    -> ExprResult
generateArrayTemplateOp ctx argOps sh params ret callInfo =
    let
        ( callbackVar, _ ) =
            Tuple.second sh.callback

        -- An Int operand or an accumulator is passed in its ABI type, and a
        -- container as an !eco.value.
        ( coerceOpsRev, operandsRev, ctx1 ) =
            List.foldl
                (\( ( _, ( var, ty ) ), wanted ) ( accOps, accVars, c ) ->
                    let
                        target =
                            case wanted of
                                Just mt ->
                                    Types.monoTypeToAbi mt

                                Nothing ->
                                    Types.ecoValue

                        ( ops, v, c1 ) =
                            coerceResultToType c var ty target
                    in
                    ( List.reverse ops ++ accOps, ( v, target ) :: accVars, c1 )
                )
                ( [], [], ctx )
                sh.others

        ( calleeAttrs, captureTypes ) =
            case callInfo.callbackStamp of
                Just (Mono.CallbackLambda lambdaId maybeSpec caps) ->
                    ( [ ( "callee"
                        , SymbolRefAttr
                            (if List.isEmpty caps then
                                fastRefBaseName ctx ( lambdaId, maybeSpec )

                             else
                                fastRefBaseName ctx ( lambdaId, maybeSpec ) ++ "$cap"
                            )
                        )
                      ]
                    , List.map Types.monoTypeToAbi caps
                    )

                Just (Mono.CallbackSpec specId) ->
                    ( [ ( "callee", SymbolRefAttr (specIdToFuncName ctx.registry specId) ) ], [] )

                Just (Mono.CallbackPap specId bound) ->
                    ( [ ( "callee", SymbolRefAttr (specIdToFuncName ctx.registry specId) ) ], List.map Types.monoTypeToAbi bound )

                Nothing ->
                    ( [], [] )

        ( projectOpsRev, captureVarsRev, ctx2 ) =
            List.foldl
                (\( idx, capTy ) ( accOps, accVars, c ) ->
                    let
                        ( capVar, cA ) =
                            Ctx.freshVar c

                        ( cB, projectOp ) =
                            Ops.mlirOp cA "eco.project.closure"
                                |> Ops.opBuilder.withOperands [ callbackVar ]
                                |> Ops.opBuilder.withResults [ ( capVar, capTy ) ]
                                |> Ops.opBuilder.withAttrs
                                    (Dict.fromList
                                        [ ( "index", IntAttr Nothing idx )
                                        , ( "is_unboxed", BoolAttr (not (Types.isEcoValueType capTy)) )
                                        ]
                                    )
                                |> Ops.opBuilder.build
                    in
                    ( projectOp :: accOps, ( capVar, capTy ) :: accVars, cB )
                )
                ( [], [], ctx1 )
                (List.indexedMap Tuple.pair captureTypes)

        operands =
            List.reverse operandsRev ++ List.reverse captureVarsRev

        elemKind =
            case sh.elemParam of
                Just i ->
                    List.drop i params |> List.head |> Maybe.map (Types.mlirTypeToKind << Types.monoTypeToAbi) |> Maybe.withDefault 0

                Nothing ->
                    0

        resultMlirType =
            case sh.result of
                FromCallback ->
                    Types.monoTypeToAbi ret

                Boxed ->
                    Types.ecoValue

                RawInt ->
                    I64

        ( resultVar, ctx3 ) =
            Ctx.freshVar ctx2

        ( ctx4, templateOp ) =
            Ops.mlirOp ctx3 sh.opName
                |> Ops.opBuilder.withOperands (callbackVar :: List.map Tuple.first operands)
                |> Ops.opBuilder.withResults [ ( resultVar, resultMlirType ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.fromList
                        (calleeAttrs
                            ++ (if sh.withElemKind then
                                    [ ( "elem_kind", IntAttr Nothing elemKind ) ]

                                else
                                    []
                               )
                            ++ (if sh.withInKinds then
                                    [ ( "in_kinds"
                                      , ArrayAttr (Just I64)
                                            (List.map (\p -> IntAttr Nothing (Types.mlirTypeToKind (Types.monoTypeToAbi p))) params)
                                      )
                                    ]

                                else
                                    []
                               )
                            ++ [ ( "result_kind", IntAttr Nothing (Types.mlirTypeToKind (Types.monoTypeToAbi ret)) )
                               , ( "_operand_types"
                                 , ArrayAttr Nothing (List.map TypeAttr (Types.ecoValue :: List.map Tuple.second operands))
                                 )
                               ]
                        )
                    )
                |> Ops.opBuilder.build
    in
    { ops = argOps ++ List.reverse coerceOpsRev ++ List.reverse projectOpsRev ++ [ templateOp ]
    , resultVar = resultVar
    , resultType = resultMlirType
    , ctx = ctx4
    }
