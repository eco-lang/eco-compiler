module Compiler.GenerateMlir.BytesFusion.Emit exposing (ExprCompiler, emitFusedDecoder, emitFusedEncoder, CompileExprResult)

{-| Turns a fused `elm/bytes` encoder or decoder, described in the operations
of `Compiler.GenerateMlir.BytesFusion.LoopIR`, into MLIR, so that an encoder
writes straight into one buffer and a decoder reads straight from its input.
The fused decoder is not walked at run time, and the fused encoder is walked only
in the parts that were not recognised.

Much of the output is span operations (`eco.span.*`), whose central value is the
_cursor_ (`!eco.span.cursor<bytes, u8>`): a position in a buffer. A read or a write
takes a cursor and returns a new one, moved on by the bytes it covered, so the
module threads the current cursor's SSA name through the operations it emits.
Values that the operations carry as `Mono.MonoExpr` are compiled by an
`ExprCompiler` supplied by the caller, which lets this module compile expressions
without importing the expression generator.

`emitFusedEncoder` emits the encoder: the buffer's total width in bytes as an
`i32`, an `eco.span.alloc` of that size, which also gives a cursor on it, then the
writes, a list loop as an `scf.while` over the list's cells, and last an
`eco.span.finish` of the buffer and the final cursor, after which nothing writes
into the buffer. Integer and float writes take `i64` and `f64`, so a boxed
`!eco.value` is unboxed first. A subtree that was not recognised is written whole
by `eco.bytes.encoder_write`. The values of the top-level writes are _hoisted_:
compiled before `eco.span.alloc`, so that no allocation they make happens while
the cursor is live. The values a list loop writes for each item are compiled
inside the loop.

`emitFusedDecoder` emits the decoder, whose result is a `Maybe`. A single read is
guarded: an `eco.span.require` checks that its bytes are there, and an `scf.if` runs
the read and all the remaining operations in its then-branch and gives
`Nothing` in its else-branch, so the operations nest one level per read. A
UTF-8 read nests once more on its own validity result. A loop reads many items:
the counted loop checks all their bytes before it starts, the sentinel loop checks
before each item, and the operations after a loop nest in an `scf.if` too. A
decoder that passes its checks gives `Just` its result value, unless it meets a
`ReturnNothing`, which gives `Nothing`.

@docs ExprCompiler, emitFusedDecoder, emitFusedEncoder, CompileExprResult

-}

import Compiler.Core.Annotation as A
import Compiler.GenerateMlir.BytesFusion.LoopIR as IR exposing (DecoderOp(..), Endianness(..), Op(..), WidthExpr(..))
import Compiler.GenerateMlir.Context as Context exposing (Context)
import Compiler.GenerateMlir.CtorCensus as CtorCensus
import Compiler.GenerateMlir.Ops as Ops
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Mono as Mono
import Compiler.IR.Runtime.CtorTag as CtorTag
import Dict
import Hash
import Mlir.Mlir exposing (MlirAttr(..), MlirBlock, MlirOp, MlirRegion(..), MlirType(..))
import OrderedDict
import System.Crash as Crash


{-| What an `ExprCompiler` gives back for one expression: the ops that compute
it, in order, the SSA name and type of its value, and the context after those
ops.
-}
type alias CompileExprResult =
    { ops : List MlirOp
    , resultVar : String
    , resultType : MlirType
    , ctx : Context
    }


{-| A function that compiles one expression in a context, supplied by the
caller of `emitFusedEncoder` or `emitFusedDecoder`.
-}
type alias ExprCompiler =
    Mono.MonoExpr -> Context -> CompileExprResult


{-| The state threaded through the emission of an encoder.

`ops` holds the ops emitted so far, most recent first. `hoisted` holds the
values compiled ahead of `eco.span.alloc` that writes have not yet taken, in op order.

-}
type alias EmitState =
    { ctx : Context
    , cursor : String -- SSA name of the current cursor
    , bufferVar : String -- SSA name of the buffer eco.span.alloc made
    , ops : List MlirOp
    , compileExpr : ExprCompiler
    , hoisted : List ( String, MlirType )
    }


{-| The MLIR type of a cursor over a byte span.
-}
spanCursorType : MlirType
spanCursorType =
    NamedStruct "eco.span.cursor<bytes, u8>"


{-| The `family` attribute of `eco.span.length`, which takes no cursor that would
name its family: the `i32` 0, `bytes`.
-}
bytesFamilyAttr : MlirAttr
bytesFamilyAttr =
    IntAttr (Just I32) 0


{-| Emits the encoder `program`, compiling its values with `compileExpr`.
Returns the ops in order, the SSA name of the buffer it fills, and the context
after them. The returned context's `currentFuncName` has `/bf-enc` appended.
-}
emitFusedEncoder : ExprCompiler -> Context -> IR.EncoderProgram -> ( List MlirOp, String, Context )
emitFusedEncoder compileExpr ctxIn program =
    emitFusedEncoderTagged compileExpr { ctxIn | currentFuncName = ctxIn.currentFuncName ++ "/bf-enc" } program


{-| Emits the encoder `program`, as `emitFusedEncoder` does, without changing
the function name in the context.
-}
emitFusedEncoderTagged : ExprCompiler -> Context -> IR.EncoderProgram -> ( List MlirOp, String, Context )
emitFusedEncoderTagged compileExpr ctx program =
    let
        initialState =
            { ctx = ctx
            , cursor = ""
            , bufferVar = ""
            , ops = []
            , compileExpr = compileExpr
            , hoisted = []
            }

        writtenState =
            hoistValues program.writes initialState
                |> emitInitCursor program.width
                |> (\state -> List.foldl emitOp state program.writes)

        -- Marks where the buffer is complete: nothing may write into it after this op.
        ( finalCtx, finishOp ) =
            Ops.mlirOp writtenState.ctx "eco.span.finish"
                |> Ops.opBuilder.withOperands [ writtenState.bufferVar, writtenState.cursor ]
                |> Ops.opBuilder.withAttrs
                    (Dict.singleton "_operand_types"
                        (ArrayAttr Nothing [ TypeAttr Types.ecoValue, TypeAttr spanCursorType ])
                    )
                |> Ops.opBuilder.build
    in
    ( List.reverse (finishOp :: writtenState.ops), writtenState.bufferVar, finalCtx )


{-| Compiles the value of every top-level write in `writes`, and the list each
loop walks, ahead of the rest of the encoder, in op order, and queues the
results in `hoisted` for `compileValue` to hand out.

A value expression may call a function that allocates. An allocation can move the
buffer, so a cursor that is live across one may have to be rebuilt after it, which
the native lowering does. Compiling these values first avoids that for them.
Elm values are immutable, so compiling them earlier gives the same values. The
values written inside a loop's body are still compiled inside the loop.

-}
hoistValues : List Op -> EmitState -> EmitState
hoistValues writes state =
    let
        hoistOne op st =
            let
                r =
                    st.compileExpr (writtenValue op) st.ctx
            in
            { st
                | ctx = r.ctx
                , ops = List.reverse r.ops ++ st.ops
                , hoisted = ( r.resultVar, r.resultType ) :: st.hoisted
            }

        done =
            List.foldl hoistOne state writes
    in
    { done | hoisted = List.reverse done.hoisted }


{-| Returns the expression an encoder operation compiles for its value: what a
write writes, or the list a loop walks.
-}
writtenValue : Op -> Mono.MonoExpr
writtenValue op =
    case op of
        WriteU8 _ e ->
            e

        WriteU16 _ _ e ->
            e

        WriteU32 _ _ e ->
            e

        WriteF32 _ _ e ->
            e

        WriteF64 _ _ e ->
            e

        WriteBytesCopy _ e ->
            e

        WriteUtf8 _ e ->
            e

        WriteOpaque _ e ->
            e

        WriteEachItem r ->
            r.iterExpr


{-| Returns the value of a write, with the hoisted values left after it: the
next hoisted value when there is one, with no ops, and otherwise `valueExpr`
compiled here.

The hoisted value is taken by position, not matched against `valueExpr`, so the
writes must ask in the order `hoistValues` compiled them.

-}
compileValue : Mono.MonoExpr -> EmitState -> ( CompileExprResult, List ( String, MlirType ) )
compileValue valueExpr state =
    case state.hoisted of
        ( var, ty ) :: rest ->
            ( { ops = [], resultVar = var, resultType = ty, ctx = state.ctx }, rest )

        [] ->
            ( state.compileExpr valueExpr state.ctx, [] )


{-| Emits one encoder operation onto `state`.
-}
emitOp : Op -> EmitState -> EmitState
emitOp op state =
    case op of
        WriteU8 _ valueExpr ->
            emitWriteU8 valueExpr state

        WriteU16 _ endian valueExpr ->
            emitWriteScalar 1 I64 endian valueExpr state

        WriteU32 _ endian valueExpr ->
            emitWriteScalar 3 I64 endian valueExpr state

        WriteF32 _ endian valueExpr ->
            emitWriteScalar 5 F64 endian valueExpr state

        WriteF64 _ endian valueExpr ->
            emitWriteScalar 6 F64 endian valueExpr state

        WriteBytesCopy _ bytesExpr ->
            emitWriteBytes bytesExpr state

        WriteUtf8 _ stringExpr ->
            emitWriteUtf8 stringExpr state

        WriteEachItem r ->
            emitWriteEachItem r state

        WriteOpaque _ encoderExpr ->
            emitWriteOpaque encoderExpr state


{-| Emits the computation of `widthExpr` and an `eco.span.alloc` of a buffer that
many bytes long, which also gives a cursor at its start. The two become the
state's buffer and cursor.
-}
emitInitCursor : WidthExpr -> EmitState -> EmitState
emitInitCursor widthExpr state =
    let
        ( widthOps, widthVar, ctx1 ) =
            emitWidthExpr state.compileExpr widthExpr state.ctx

        ( bufferVar, ctx2 ) =
            Context.freshVar ctx1

        ( cursorVar, ctx3 ) =
            Context.freshVar ctx2

        allocAttrs =
            Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr I32 ])

        ( ctx4, allocOp ) =
            Ops.mlirOp ctx3 "eco.span.alloc"
                |> Ops.opBuilder.withOperands [ widthVar ]
                |> Ops.opBuilder.withResults [ ( bufferVar, Types.ecoValue ), ( cursorVar, spanCursorType ) ]
                |> Ops.opBuilder.withAttrs allocAttrs
                |> Ops.opBuilder.build
    in
    { state
        | ctx = ctx4
        , cursor = cursorVar
        , bufferVar = bufferVar
        , ops = allocOp :: (List.reverse widthOps ++ state.ops)
    }


{-| Emits the computation of a buffer width as an `i32`. Returns the ops, the
SSA name of the width, and the context after them.

The expressions inside the width are compiled here, independently of any
compilation of the same expressions for the writes.

-}
emitWidthExpr : ExprCompiler -> WidthExpr -> Context -> ( List MlirOp, String, Context )
emitWidthExpr compileExpr expr ctx =
    case expr of
        WConst n ->
            let
                ( varName, ctx1 ) =
                    Context.freshVar ctx

                ( ctx2, op ) =
                    Ops.mlirOp ctx1 "arith.constant"
                        |> Ops.opBuilder.withResults [ ( varName, I32 ) ]
                        |> Ops.opBuilder.withAttrs (Dict.singleton "value" (IntAttr (Just I32) n))
                        |> Ops.opBuilder.build
            in
            ( [ op ], varName, ctx2 )

        WAdd a b ->
            let
                ( aOps, aVar, ctx1 ) =
                    emitWidthExpr compileExpr a ctx

                ( bOps, bVar, ctx2 ) =
                    emitWidthExpr compileExpr b ctx1

                ( resultVar, ctx3 ) =
                    Context.freshVar ctx2

                ( ctx4, addOp ) =
                    Ops.mlirOp ctx3 "arith.addi"
                        |> Ops.opBuilder.withOperands [ aVar, bVar ]
                        |> Ops.opBuilder.withResults [ ( resultVar, I32 ) ]
                        |> Ops.opBuilder.build
            in
            ( aOps ++ bOps ++ [ addOp ], resultVar, ctx4 )

        WStringUtf8Width strExpr ->
            let
                strResult =
                    compileExpr strExpr ctx

                ( resultVar, ctx2 ) =
                    Context.freshVar strResult.ctx

                widthAttrs =
                    Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr strResult.resultType ])

                ( ctx3, widthOp ) =
                    Ops.mlirOp ctx2 "eco.string.utf8_width"
                        |> Ops.opBuilder.withOperands [ strResult.resultVar ]
                        |> Ops.opBuilder.withResults [ ( resultVar, I32 ) ]
                        |> Ops.opBuilder.withAttrs widthAttrs
                        |> Ops.opBuilder.build
            in
            ( strResult.ops ++ [ widthOp ], resultVar, ctx3 )

        WBytesWidth bytesExpr ->
            let
                bytesResult =
                    compileExpr bytesExpr ctx

                ( resultVar, ctx2 ) =
                    Context.freshVar bytesResult.ctx

                widthAttrs =
                    Dict.fromList
                        [ ( "family", bytesFamilyAttr )
                        , ( "_operand_types", ArrayAttr Nothing [ TypeAttr bytesResult.resultType ] )
                        ]

                ( ctx3, widthOp ) =
                    Ops.mlirOp ctx2 "eco.span.length"
                        |> Ops.opBuilder.withOperands [ bytesResult.resultVar ]
                        |> Ops.opBuilder.withResults [ ( resultVar, I32 ) ]
                        |> Ops.opBuilder.withAttrs widthAttrs
                        |> Ops.opBuilder.build
            in
            ( bytesResult.ops ++ [ widthOp ], resultVar, ctx3 )

        WOpaqueWidth encoderExpr ->
            let
                exprResult =
                    compileExpr encoderExpr ctx

                ( resultVar, ctx2 ) =
                    Context.freshVar exprResult.ctx

                widthAttrs =
                    Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr exprResult.resultType ])

                ( ctx3, widthOp ) =
                    Ops.mlirOp ctx2 "eco.bytes.encoder_width"
                        |> Ops.opBuilder.withOperands [ exprResult.resultVar ]
                        |> Ops.opBuilder.withResults [ ( resultVar, I32 ) ]
                        |> Ops.opBuilder.withAttrs widthAttrs
                        |> Ops.opBuilder.build
            in
            ( exprResult.ops ++ [ widthOp ], resultVar, ctx3 )

        WListWalkMul listExpr constWidth ->
            let
                listResult =
                    compileExpr listExpr ctx

                ( countOps, countVar, ctx1 ) =
                    emitListCount listResult.resultVar listResult.ctx

                ( constVar, ctx2 ) =
                    Context.freshVar ctx1

                ( ctx3, constOp ) =
                    Ops.mlirOp ctx2 "arith.constant"
                        |> Ops.opBuilder.withResults [ ( constVar, I32 ) ]
                        |> Ops.opBuilder.withAttrs (Dict.singleton "value" (IntAttr (Just I32) constWidth))
                        |> Ops.opBuilder.build

                ( mulVar, ctx4 ) =
                    Context.freshVar ctx3

                ( ctx5, mulOp ) =
                    Ops.mlirOp ctx4 "arith.muli"
                        |> Ops.opBuilder.withOperands [ countVar, constVar ]
                        |> Ops.opBuilder.withResults [ ( mulVar, I32 ) ]
                        |> Ops.opBuilder.withAttrs
                            (Dict.singleton "_operand_types"
                                (ArrayAttr Nothing [ TypeAttr I32, TypeAttr I32 ])
                            )
                        |> Ops.opBuilder.build
            in
            ( listResult.ops ++ countOps ++ [ constOp, mulOp ], mulVar, ctx5 )

        WListLengthMul countExpr constWidth ->
            -- The count is truncated to i32 as it stands, so it must compile to
            -- an unboxed integer, not an !eco.value.
            let
                countResult =
                    compileExpr countExpr ctx

                ( count32Var, ctx2 ) =
                    Context.freshVar countResult.ctx

                ( ctx3, trunciOp ) =
                    Ops.mlirOp ctx2 "arith.trunci"
                        |> Ops.opBuilder.withOperands [ countResult.resultVar ]
                        |> Ops.opBuilder.withResults [ ( count32Var, I32 ) ]
                        |> Ops.opBuilder.withAttrs
                            (Dict.singleton "_operand_types"
                                (ArrayAttr Nothing [ TypeAttr countResult.resultType ])
                            )
                        |> Ops.opBuilder.build

                ( constVar, ctx4 ) =
                    Context.freshVar ctx3

                ( ctx5, constOp ) =
                    Ops.mlirOp ctx4 "arith.constant"
                        |> Ops.opBuilder.withResults [ ( constVar, I32 ) ]
                        |> Ops.opBuilder.withAttrs (Dict.singleton "value" (IntAttr (Just I32) constWidth))
                        |> Ops.opBuilder.build

                ( mulVar, ctx6 ) =
                    Context.freshVar ctx5

                ( ctx7, mulOp ) =
                    Ops.mlirOp ctx6 "arith.muli"
                        |> Ops.opBuilder.withOperands [ count32Var, constVar ]
                        |> Ops.opBuilder.withResults [ ( mulVar, I32 ) ]
                        |> Ops.opBuilder.withAttrs
                            (Dict.singleton "_operand_types"
                                (ArrayAttr Nothing [ TypeAttr I32, TypeAttr I32 ])
                            )
                        |> Ops.opBuilder.build
            in
            ( countResult.ops ++ [ trunciOp, constOp, mulOp ], mulVar, ctx7 )


{-| Emits a loop that counts the elements of the list `listVar`, as an `i32`.
Returns the ops, the SSA name of the count, and the context after them.

    %n, %rest = scf.while (%k = 0, %lst = %list) {
      %is_cons = <tag of %lst is not the constant tag>
      scf.condition (%is_cons) %k, %lst
    } do {
    ^bb0(%k, %lst):
      %tail = eco.project.list_tail %lst
      %k1 = arith.addi %k, 1
      scf.yield %k1, %tail
    }

It only follows the tails of the list and does not read its elements.

-}
emitListCount : String -> Context -> ( List MlirOp, String, Context )
emitListCount listVar ctx0 =
    let
        ( zeroVar, ctx1 ) =
            Context.freshVar ctx0

        ( ctx2, zeroOp ) =
            Ops.mlirOp ctx1 "arith.constant"
                |> Ops.opBuilder.withResults [ ( zeroVar, I32 ) ]
                |> Ops.opBuilder.withAttrs (Dict.singleton "value" (IntAttr (Just I32) 0))
                |> Ops.opBuilder.build

        ( countResult, ctx3 ) =
            Context.freshVar ctx2

        ( listResult, ctx4 ) =
            Context.freshVar ctx3

        ( beforeCount, ctx5 ) =
            Context.freshVar ctx4

        ( beforeList, ctx6 ) =
            Context.freshVar ctx5

        ( tagVar, ctx7 ) =
            Context.freshVar ctx6

        ( ctx8, tagOp ) =
            Ops.mlirOp ctx7 "eco.get_tag"
                |> Ops.opBuilder.withOperands [ beforeList ]
                |> Ops.opBuilder.withResults [ ( tagVar, I32 ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.singleton "_operand_types"
                        (ArrayAttr Nothing [ TypeAttr Types.ecoValue ])
                    )
                |> Ops.opBuilder.build

        -- The empty list is an embedded constant, whose tag reads as
        -- CtorTag.constantTag, not 0.
        ( nilTagVar, ctx9 ) =
            Context.freshVar ctx8

        ( ctx10, nilTagOp ) =
            Ops.mlirOp ctx9 "arith.constant"
                |> Ops.opBuilder.withResults [ ( nilTagVar, I32 ) ]
                |> Ops.opBuilder.withAttrs (Dict.singleton "value" (IntAttr (Just I32) CtorTag.constantTag))
                |> Ops.opBuilder.build

        ( isConsVar, ctx11 ) =
            Context.freshVar ctx10

        -- Predicate 1 is ne.
        ( ctx12, cmpNeOp ) =
            Ops.mlirOp ctx11 "arith.cmpi"
                |> Ops.opBuilder.withOperands [ tagVar, nilTagVar ]
                |> Ops.opBuilder.withResults [ ( isConsVar, I1 ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.fromList
                        [ ( "predicate", IntAttr Nothing 1 )
                        , ( "_operand_types", ArrayAttr Nothing [ TypeAttr I32, TypeAttr I32 ] )
                        ]
                    )
                |> Ops.opBuilder.build

        ( ctx13, conditionOp ) =
            Ops.scfCondition ctx12
                isConsVar
                [ ( beforeCount, I32 )
                , ( beforeList, Types.ecoValue )
                ]

        beforeRegion =
            Ops.mkRegion
                [ ( beforeCount, I32 )
                , ( beforeList, Types.ecoValue )
                ]
                [ tagOp, nilTagOp, cmpNeOp ]
                conditionOp

        ( afterCount, ctx14 ) =
            Context.freshVar ctx13

        ( afterList, ctx15 ) =
            Context.freshVar ctx14

        ( tailVar, ctx16 ) =
            Context.freshVar ctx15

        ( ctx17, tailOp ) =
            Ops.mlirOp ctx16 "eco.project.list_tail"
                |> Ops.opBuilder.withOperands [ afterList ]
                |> Ops.opBuilder.withResults [ ( tailVar, Types.ecoValue ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.singleton "_operand_types"
                        (ArrayAttr Nothing [ TypeAttr Types.ecoValue ])
                    )
                |> Ops.opBuilder.build

        ( oneVar, ctx18 ) =
            Context.freshVar ctx17

        ( ctx19, oneOp ) =
            Ops.mlirOp ctx18 "arith.constant"
                |> Ops.opBuilder.withResults [ ( oneVar, I32 ) ]
                |> Ops.opBuilder.withAttrs (Dict.singleton "value" (IntAttr (Just I32) 1))
                |> Ops.opBuilder.build

        ( nextCount, ctx20 ) =
            Context.freshVar ctx19

        ( ctx21, addOp ) =
            Ops.mlirOp ctx20 "arith.addi"
                |> Ops.opBuilder.withOperands [ afterCount, oneVar ]
                |> Ops.opBuilder.withResults [ ( nextCount, I32 ) ]
                |> Ops.opBuilder.build

        ( ctx22, yieldOp ) =
            Ops.mlirOp ctx21 "scf.yield"
                |> Ops.opBuilder.withOperands [ nextCount, tailVar ]
                |> Ops.opBuilder.withAttrs
                    (Dict.singleton "_operand_types"
                        (ArrayAttr Nothing [ TypeAttr I32, TypeAttr Types.ecoValue ])
                    )
                |> Ops.opBuilder.build

        afterRegion =
            Ops.mkRegion
                [ ( afterCount, I32 )
                , ( afterList, Types.ecoValue )
                ]
                [ tailOp, oneOp, addOp ]
                yieldOp

        ( ctx23, whileOp ) =
            Ops.scfWhile ctx22
                [ ( countResult, zeroVar, I32 )
                , ( listResult, listVar, Types.ecoValue )
                ]
                beforeRegion
                afterRegion
    in
    ( [ zeroOp, whileOp ], countResult, ctx23 )


{-| Returns the `endian` attribute of a multi-byte scalar read or write: the
`i32` 0 for little-endian and 1 for big-endian.
-}
endianToAttr : Endianness -> MlirAttr
endianToAttr endian =
    case endian of
        LE ->
            IntAttr (Just I32) 0

        BE ->
            IntAttr (Just I32) 1


{-| Returns `valueVar` as a value of `targetType`, with the ops that make it so:
an `eco.unbox` when `valueType` is `!eco.value` and `targetType` is not, and
otherwise `valueVar` itself with no ops.

The integer writes use it to get an `i64` and the float writes an `f64`. Bytes,
UTF-8 and opaque writes take their value as it is.

-}
ensureUnboxed : MlirType -> String -> MlirType -> Context -> ( String, List MlirOp, Context )
ensureUnboxed targetType valueVar valueType ctx =
    if Types.isEcoValueType valueType && not (Types.isEcoValueType targetType) then
        let
            ( unboxedVar, ctx1 ) =
                Context.freshVar ctx

            attrs =
                Dict.singleton "_operand_types"
                    (ArrayAttr Nothing [ TypeAttr Types.ecoValue ])

            ( ctx2, unboxOp ) =
                Ops.mlirOp ctx1 "eco.unbox"
                    |> Ops.opBuilder.withOperands [ valueVar ]
                    |> Ops.opBuilder.withResults [ ( unboxedVar, targetType ) ]
                    |> Ops.opBuilder.withAttrs attrs
                    |> Ops.opBuilder.build
        in
        ( unboxedVar, [ unboxOp ], ctx2 )

    else
        ( valueVar, [], ctx )


{-| Emits an `eco.span.write` of the value of `valueExpr`, unboxed to `i64`
where it is boxed, and moves the cursor past it.
-}
emitWriteU8 : Mono.MonoExpr -> EmitState -> EmitState
emitWriteU8 valueExpr state =
    let
        ( exprResult, hoisted ) =
            compileValue valueExpr state

        ( valueVar, unboxOps, ctxU ) =
            ensureUnboxed I64 exprResult.resultVar exprResult.resultType exprResult.ctx

        ( newCursor, ctx2 ) =
            Context.freshVar ctxU

        writeAttrs =
            Dict.singleton "_operand_types"
                (ArrayAttr Nothing [ TypeAttr Types.ecoValue, TypeAttr spanCursorType, TypeAttr I64 ])

        ( ctx3, writeOp ) =
            Ops.mlirOp ctx2 "eco.span.write"
                |> Ops.opBuilder.withOperands [ state.bufferVar, state.cursor, valueVar ]
                |> Ops.opBuilder.withResults [ ( newCursor, spanCursorType ) ]
                |> Ops.opBuilder.withAttrs writeAttrs
                |> Ops.opBuilder.build
    in
    { state
        | ctx = ctx3
        , cursor = newCursor
        , hoisted = hoisted
        , ops = writeOp :: List.reverse unboxOps ++ List.reverse exprResult.ops ++ state.ops
    }


{-| Emits an `eco.span.write_scalar` of the value of `valueExpr` as the scalar
with code `scalar` (the `SpanScalar` codes: u16 1, u32 3, f32 5, f64 6), in the
byte order `endian`, unboxed to `valueType` (`i64` for an integer, `f64` for a
float) where it is boxed, and moves the cursor past it.
-}
emitWriteScalar : Int -> MlirType -> Endianness -> Mono.MonoExpr -> EmitState -> EmitState
emitWriteScalar scalar valueType endian valueExpr state =
    let
        ( exprResult, hoisted ) =
            compileValue valueExpr state

        ( valueVar, unboxOps, ctxU ) =
            ensureUnboxed valueType exprResult.resultVar exprResult.resultType exprResult.ctx

        ( newCursor, ctx2 ) =
            Context.freshVar ctxU

        writeAttrs =
            Dict.fromList
                [ ( "scalar", IntAttr (Just I32) scalar )
                , ( "endian", endianToAttr endian )
                , ( "_operand_types", ArrayAttr Nothing [ TypeAttr Types.ecoValue, TypeAttr spanCursorType, TypeAttr valueType ] )
                ]

        ( ctx3, writeOp ) =
            Ops.mlirOp ctx2 "eco.span.write_scalar"
                |> Ops.opBuilder.withOperands [ state.bufferVar, state.cursor, valueVar ]
                |> Ops.opBuilder.withResults [ ( newCursor, spanCursorType ) ]
                |> Ops.opBuilder.withAttrs writeAttrs
                |> Ops.opBuilder.build
    in
    { state
        | ctx = ctx3
        , cursor = newCursor
        , hoisted = hoisted
        , ops = writeOp :: List.reverse unboxOps ++ List.reverse exprResult.ops ++ state.ops
    }


{-| Emits a copy of the whole bytes value of `bytesExpr` into the buffer: an
`eco.span.cursor` over it, its `eco.span.length`, and an `eco.span.copy` of that
many bytes from that cursor to the buffer's, and moves the cursor past them.
-}
emitWriteBytes : Mono.MonoExpr -> EmitState -> EmitState
emitWriteBytes bytesExpr state =
    let
        ( exprResult, hoisted ) =
            compileValue bytesExpr state

        srcVar =
            exprResult.resultVar

        srcType =
            exprResult.resultType

        ( srcCursor, ctx1 ) =
            Context.freshVar exprResult.ctx

        ( lenVar, ctx2 ) =
            Context.freshVar ctx1

        ( newCursor, ctx3 ) =
            Context.freshVar ctx2

        ( srcAfter, ctx4 ) =
            Context.freshVar ctx3

        ( ctx5, cursorOp ) =
            Ops.mlirOp ctx4 "eco.span.cursor"
                |> Ops.opBuilder.withOperands [ srcVar ]
                |> Ops.opBuilder.withResults [ ( srcCursor, spanCursorType ) ]
                |> Ops.opBuilder.withAttrs (Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr srcType ]))
                |> Ops.opBuilder.build

        ( ctx6, lengthOp ) =
            Ops.mlirOp ctx5 "eco.span.length"
                |> Ops.opBuilder.withOperands [ srcVar ]
                |> Ops.opBuilder.withResults [ ( lenVar, I32 ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.fromList
                        [ ( "family", bytesFamilyAttr )
                        , ( "_operand_types", ArrayAttr Nothing [ TypeAttr srcType ] )
                        ]
                    )
                |> Ops.opBuilder.build

        ( ctx7, copyOp ) =
            Ops.mlirOp ctx6 "eco.span.copy"
                |> Ops.opBuilder.withOperands [ state.bufferVar, state.cursor, srcVar, srcCursor, lenVar ]
                |> Ops.opBuilder.withResults [ ( newCursor, spanCursorType ), ( srcAfter, spanCursorType ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.singleton "_operand_types"
                        (ArrayAttr Nothing
                            [ TypeAttr Types.ecoValue, TypeAttr spanCursorType, TypeAttr srcType, TypeAttr spanCursorType, TypeAttr I32 ]
                        )
                    )
                |> Ops.opBuilder.build
    in
    { state
        | ctx = ctx7
        , cursor = newCursor
        , hoisted = hoisted
        , ops = copyOp :: lengthOp :: cursorOp :: (List.reverse exprResult.ops ++ state.ops)
    }


{-| Emits an `eco.bytes.encoder_write` that writes the encoder value of `encoderExpr`
into the buffer whole, for a part of an encoder that was not recognised, and
moves the cursor past what it wrote.
-}
emitWriteOpaque : Mono.MonoExpr -> EmitState -> EmitState
emitWriteOpaque encoderExpr state =
    let
        ( exprResult, hoisted ) =
            compileValue encoderExpr state

        ( newCursor, ctx2 ) =
            Context.freshVar exprResult.ctx

        writeAttrs =
            Dict.singleton "_operand_types"
                (ArrayAttr Nothing [ TypeAttr spanCursorType, TypeAttr exprResult.resultType ])

        ( ctx3, writeOp ) =
            Ops.mlirOp ctx2 "eco.bytes.encoder_write"
                |> Ops.opBuilder.withOperands [ state.cursor, exprResult.resultVar ]
                |> Ops.opBuilder.withResults [ ( newCursor, spanCursorType ) ]
                |> Ops.opBuilder.withAttrs writeAttrs
                |> Ops.opBuilder.build
    in
    { state
        | ctx = ctx3
        , cursor = newCursor
        , hoisted = hoisted
        , ops = writeOp :: (List.reverse exprResult.ops ++ state.ops)
    }


{-| Emits an `eco.string.utf8_encode` of the string value of `strExpr`, and moves the
cursor past it.
-}
emitWriteUtf8 : Mono.MonoExpr -> EmitState -> EmitState
emitWriteUtf8 strExpr state =
    let
        ( exprResult, hoisted ) =
            compileValue strExpr state

        ( newCursor, ctx2 ) =
            Context.freshVar exprResult.ctx

        writeAttrs =
            Dict.singleton "_operand_types"
                (ArrayAttr Nothing [ TypeAttr spanCursorType, TypeAttr exprResult.resultType ])

        ( ctx3, writeOp ) =
            Ops.mlirOp ctx2 "eco.string.utf8_encode"
                |> Ops.opBuilder.withOperands [ state.cursor, exprResult.resultVar ]
                |> Ops.opBuilder.withResults [ ( newCursor, spanCursorType ) ]
                |> Ops.opBuilder.withAttrs writeAttrs
                |> Ops.opBuilder.build
    in
    { state
        | ctx = ctx3
        , cursor = newCursor
        , hoisted = hoisted
        , ops = writeOp :: (List.reverse exprResult.ops ++ state.ops)
    }


{-| Emits a loop that runs the body operations once for each item of the list
`iterExpr` produces, in list order, and leaves the cursor after the last item.

The loop is an `scf.while` carrying the cursor and the rest of the list. Its
condition is that the list is not empty, tested by comparing the list's tag with
`CtorTag.constantTag`, since the empty list is an embedded constant. Its body
projects the head and the tail, binds `itemVar` to the head so that the body's
expressions can refer to the item, emits the body operations with their own
cursor, and passes on the new cursor and the tail.

The head is projected at the item type's ABI type: `i64` for an `Int`, `f64`
for a `Float`, `i32` for a `Char`, and `!eco.value` for anything else.

    %list = <iterExpr>
    %cur_end, %rest = scf.while (%cur = <cursor>, %lst = %list) {
      %is_cons = <tag of %lst is not the constant tag>
      scf.condition (%is_cons) %cur, %lst
    } do {
    ^bb0(%cur, %lst):
      %head = eco.project.list_head %lst
      %tail = eco.project.list_tail %lst
      <body writes from %cur to %new_cur, with itemVar bound to %head>
      scf.yield %new_cur, %tail
    }

-}
emitWriteEachItem :
    { cursorName : String
    , itemVar : String
    , itemType : Mono.MonoType
    , bodyOps : List Op
    , iterExpr : Mono.MonoExpr
    , itemByteWidth : Int
    }
    -> EmitState
    -> EmitState
emitWriteEachItem r state =
    let
        ( iterResult, hoisted ) =
            compileValue r.iterExpr state

        ctx0 =
            iterResult.ctx

        ( whileCursorResult, ctx1 ) =
            Context.freshVar ctx0

        ( whileListResult, ctx2 ) =
            Context.freshVar ctx1

        ( beforeCursorArg, ctx3 ) =
            Context.freshVar ctx2

        ( beforeListArg, ctx4 ) =
            Context.freshVar ctx3

        ( tagVar, ctx5 ) =
            Context.freshVar ctx4

        ( ctx6, tagOp ) =
            Ops.mlirOp ctx5 "eco.get_tag"
                |> Ops.opBuilder.withOperands [ beforeListArg ]
                |> Ops.opBuilder.withResults [ ( tagVar, I32 ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.singleton "_operand_types"
                        (ArrayAttr Nothing [ TypeAttr Types.ecoValue ])
                    )
                |> Ops.opBuilder.build

        -- The empty list is an embedded constant, whose tag reads as
        -- CtorTag.constantTag, not 0.
        ( nilTagVar, ctx7 ) =
            Context.freshVar ctx6

        ( ctx8, nilTagOp ) =
            Ops.mlirOp ctx7 "arith.constant"
                |> Ops.opBuilder.withResults [ ( nilTagVar, I32 ) ]
                |> Ops.opBuilder.withAttrs (Dict.singleton "value" (IntAttr (Just I32) CtorTag.constantTag))
                |> Ops.opBuilder.build

        ( isNilVar, ctx9 ) =
            Context.freshVar ctx8

        -- Predicate 0 is eq.
        ( ctx10, cmpEqOp ) =
            Ops.mlirOp ctx9 "arith.cmpi"
                |> Ops.opBuilder.withOperands [ tagVar, nilTagVar ]
                |> Ops.opBuilder.withResults [ ( isNilVar, I1 ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.fromList
                        [ ( "predicate", IntAttr Nothing 0 )
                        , ( "_operand_types", ArrayAttr Nothing [ TypeAttr I32, TypeAttr I32 ] )
                        ]
                    )
                |> Ops.opBuilder.build

        ( trueVar, ctx11 ) =
            Context.freshVar ctx10

        ( ctx12, trueOp ) =
            Ops.mlirOp ctx11 "arith.constant"
                |> Ops.opBuilder.withResults [ ( trueVar, I1 ) ]
                |> Ops.opBuilder.withAttrs (Dict.singleton "value" (IntAttr (Just I1) 1))
                |> Ops.opBuilder.build

        ( isConsVar, ctx13 ) =
            Context.freshVar ctx12

        ( ctx14, xoriOp ) =
            Ops.mlirOp ctx13 "arith.xori"
                |> Ops.opBuilder.withOperands [ isNilVar, trueVar ]
                |> Ops.opBuilder.withResults [ ( isConsVar, I1 ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.singleton "_operand_types"
                        (ArrayAttr Nothing [ TypeAttr I1, TypeAttr I1 ])
                    )
                |> Ops.opBuilder.build

        ( ctx15, conditionOp ) =
            Ops.scfCondition ctx14
                isConsVar
                [ ( beforeCursorArg, spanCursorType )
                , ( beforeListArg, Types.ecoValue )
                ]

        beforeRegion =
            Ops.mkRegion
                [ ( beforeCursorArg, spanCursorType )
                , ( beforeListArg, Types.ecoValue )
                ]
                [ tagOp, nilTagOp, cmpEqOp, trueOp, xoriOp ]
                conditionOp

        ( afterCursorArg, ctx16 ) =
            Context.freshVar ctx15

        ( afterListArg, ctx17 ) =
            Context.freshVar ctx16

        -- An Int, Float or Char head is projected at its raw type, not as
        -- !eco.value and then unboxed: the head may be stored unboxed, and
        -- unboxing would read that raw word as a heap pointer.
        headType =
            Types.monoTypeToAbi r.itemType

        ( headVar, ctx18 ) =
            Context.freshVar ctx17

        ( ctx19, headOp ) =
            Ops.mlirOp ctx18 "eco.project.list_head"
                |> Ops.opBuilder.withOperands [ afterListArg ]
                |> Ops.opBuilder.withResults [ ( headVar, headType ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.singleton "_operand_types"
                        (ArrayAttr Nothing [ TypeAttr Types.ecoValue ])
                    )
                |> Ops.opBuilder.build

        ( tailVar, ctx20 ) =
            Context.freshVar ctx19

        ( ctx21, tailOp ) =
            Ops.mlirOp ctx20 "eco.project.list_tail"
                |> Ops.opBuilder.withOperands [ afterListArg ]
                |> Ops.opBuilder.withResults [ ( tailVar, Types.ecoValue ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.singleton "_operand_types"
                        (ArrayAttr Nothing [ TypeAttr Types.ecoValue ])
                    )
                |> Ops.opBuilder.build

        -- The body comes from the mapped function, whose local names can
        -- equal names of the enclosing let chain, so the chain's placeholders
        -- must not be visible inside it: a `let` there of a name the chain
        -- also binds would otherwise be given, and define, the chain's
        -- placeholder for that name.
        ctxBody =
            Context.addVarMapping r.itemVar headVar headType { ctx21 | currentLetSiblings = Dict.empty, letChain = [] }

        -- The body's ops go inside the region, and its values are compiled
        -- there, not taken from the hoisted ones.
        bodyInitState =
            { state | ctx = ctxBody, cursor = afterCursorArg, ops = [], hoisted = [] }

        finalBodyState =
            List.foldl emitOp bodyInitState r.bodyOps

        newCursorVar =
            finalBodyState.cursor

        ( ctx23, yieldOp ) =
            Ops.mlirOp finalBodyState.ctx "scf.yield"
                |> Ops.opBuilder.withOperands [ newCursorVar, tailVar ]
                |> Ops.opBuilder.withAttrs
                    (Dict.singleton "_operand_types"
                        (ArrayAttr Nothing [ TypeAttr spanCursorType, TypeAttr Types.ecoValue ])
                    )
                |> Ops.opBuilder.build

        afterRegion =
            Ops.mkRegion
                [ ( afterCursorArg, spanCursorType )
                , ( afterListArg, Types.ecoValue )
                ]
                ([ headOp, tailOp ] ++ List.reverse finalBodyState.ops)
                yieldOp

        ( ctx24, whileOp ) =
            Ops.scfWhile ctx23
                [ ( whileCursorResult, state.cursor, spanCursorType )
                , ( whileListResult, iterResult.resultVar, Types.ecoValue )
                ]
                beforeRegion
                afterRegion
    in
    { state
        | -- The item and whatever the body bound are in scope only inside the
          -- loop. Left mapped, the item's name would stand for an SSA value of
          -- the loop region in the code after it, where a later binding of the
          -- same name (a callee's parameter name such as `_v0` is common)
          -- would find it already defined. Four more tables keyed by local
          -- name are restored for the same reason.
          ctx =
            { ctx24
                | varMappings = ctx0.varMappings
                , currentLetSiblings = ctx0.currentLetSiblings
                , leftLets = ctx0.leftLets
                , letChain = ctx0.letChain
                , fusionScope = ctx0.fusionScope
                , localEvaluatorParams = ctx0.localEvaluatorParams
                , splitAggParams = ctx0.splitAggParams
            }
        , cursor = whileCursorResult
        , hoisted = hoisted
        , ops = whileOp :: (List.reverse iterResult.ops ++ state.ops)
    }



-- ============================================================================
-- Decoder Emission
-- ============================================================================


{-| The state threaded through the emission of a decoder, down through its
nested `scf.if` operations.

`result` is the placeholder of the value the decoder gives when it reaches its
end. `varMapping` maps a placeholder to the SSA name of the value produced for it,
once that value has been emitted, and `varTypes` gives the MLIR type of those SSA
names. `nullWord` is the word of `Nothing` where the type of the decoder's result
is nullable, and `Nothing` where it is not.

-}
type alias DecoderEmitState =
    { ctx : Context
    , cursor : String
    , bytesVar : String
    , result : String
    , compileExpr : ExprCompiler
    , varMapping : Dict.Dict String String
    , varTypes : Dict.Dict String MlirType
    , nullWord : Maybe Mono.NullWord
    }


{-| Emits the decoder `program`, reading the bytes value whose SSA name
is `bytesVar` and compiling its expressions with `compileExpr`. Returns the ops
in order, the SSA name of the decoder's `Maybe` result, and the context after
them.

The result is `Nothing` when a read finds too few bytes left or is given a
negative length, when a UTF-8 read finds invalid UTF-8, when a decoding loop runs
out of input, when a counted loop needs more than 2147483647 bytes, or when a
`ReturnNothing` is reached. Otherwise it is `Just` the value of the program's
`result` placeholder. A value held as a raw `i64`, `f64` or `i32` is stored
unboxed in the `Just`.

`nullWord` tells how the type of the result is held. If it is a word, the type is
nullable: `Just` a value is that value, and `Nothing` is the word.

-}
emitFusedDecoder : Maybe Mono.NullWord -> ExprCompiler -> Context -> String -> IR.DecoderProgram -> ( List MlirOp, String, Context )
emitFusedDecoder nullWord compileExpr ctx bytesVar program =
    let
        ( cursorVar, ctx1 ) =
            Context.freshVar ctx

        initAttrs =
            Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr Types.ecoValue ])

        ( ctx2, initOp ) =
            Ops.mlirOp ctx1 "eco.span.cursor"
                |> Ops.opBuilder.withOperands [ bytesVar ]
                |> Ops.opBuilder.withResults [ ( cursorVar, spanCursorType ) ]
                |> Ops.opBuilder.withAttrs initAttrs
                |> Ops.opBuilder.build

        initialState =
            { ctx = ctx2
            , cursor = cursorVar
            , bytesVar = bytesVar
            , result = program.result
            , compileExpr = compileExpr
            , varMapping = Dict.empty
            , varTypes = Dict.empty
            , nullWord = nullWord
            }

        ( resultOps, resultVar, finalCtx ) =
            emitDecoderOpsNested program.body initialState
    in
    ( initOp :: resultOps, resultVar, finalCtx )


{-| Emits the decoder operations `ops` from `state`. Returns the ops, the SSA
name of the `Maybe` result, and the context after them.

A single read emits an `eco.span.require` of its bytes and an `scf.if` on the
result. The then-branch holds the read and everything emitted for the operations
after it; the else-branch gives `Nothing`. The two loops have checks of their own.

    %ok = eco.span.require %cur, <width>
    %result = scf.if %ok -> !eco.value {
      %value, %next = eco.span.read %cur   (or eco.span.read_scalar %cur <scalar> (<endian>))
      <the remaining operations, from %next>
      scf.yield %rest
    } else {
      %nothing = <Nothing>
      scf.yield %nothing
    }

`Apply*` and `PushValue` operations emit their ops in line, with no check. The
value an operation produces is recorded against its placeholder in `varMapping`,
which is how a later operation, such as a read whose length is an earlier value,
finds it.

The end of the operations ends the decoder with `Just` the value of the
state's `result` placeholder. Operations after a `ReturnNothing` are ignored.

It crashes the compiler when the end is reached and the `result` placeholder has
no value. A decoder that ends in `ReturnNothing` may name a placeholder without
one, since its `result` is then not looked up.

-}
emitDecoderOpsNested : List DecoderOp -> DecoderEmitState -> ( List MlirOp, String, Context )
emitDecoderOpsNested ops state =
    case ops of
        [] ->
            case Dict.get state.result state.varMapping of
                Just actualVar ->
                    emitJustResultWithVar actualVar state

                Nothing ->
                    Crash.crash "BytesFusion.Emit.emitDecoderOpsNested: result placeholder unbound"

        (ReadU8 _ placeholderVar) :: rest ->
            emitReadWithNestedScfIf (fixedReadOf IR.RU8) placeholderVar rest state

        (ReadI8 _ placeholderVar) :: rest ->
            emitReadWithNestedScfIf (fixedReadOf IR.RI8) placeholderVar rest state

        (ReadU16 _ endian placeholderVar) :: rest ->
            emitReadWithNestedScfIf (fixedReadOf (IR.RU16 endian)) placeholderVar rest state

        (ReadI16 _ endian placeholderVar) :: rest ->
            emitReadWithNestedScfIf (fixedReadOf (IR.RI16 endian)) placeholderVar rest state

        (ReadU32 _ endian placeholderVar) :: rest ->
            emitReadWithNestedScfIf (fixedReadOf (IR.RU32 endian)) placeholderVar rest state

        (ReadI32 _ endian placeholderVar) :: rest ->
            emitReadWithNestedScfIf (fixedReadOf (IR.RI32 endian)) placeholderVar rest state

        (ReadF32 _ endian placeholderVar) :: rest ->
            emitReadWithNestedScfIf (fixedReadOf (IR.RF32 endian)) placeholderVar rest state

        (ReadF64 _ endian placeholderVar) :: rest ->
            emitReadWithNestedScfIf (fixedReadOf (IR.RF64 endian)) placeholderVar rest state

        (ReadBytes _ lenExpr placeholderVar) :: rest ->
            emitReadBytesNested lenExpr placeholderVar rest state

        (ReadUtf8 _ lenExpr placeholderVar) :: rest ->
            emitReadUtf8Nested lenExpr placeholderVar rest state

        (ReadBytesVar _ lenPlaceholderVar resultPlaceholderVar) :: rest ->
            emitReadBytesVarNested lenPlaceholderVar resultPlaceholderVar rest state

        (ReadUtf8Var _ lenPlaceholderVar resultPlaceholderVar) :: rest ->
            emitReadUtf8VarNested lenPlaceholderVar resultPlaceholderVar rest state

        (Apply1 fnExpr argPlaceholder resultPlaceholder) :: rest ->
            emitApplyNested fnExpr [ argPlaceholder ] resultPlaceholder rest state

        (Apply2 fnExpr arg1 arg2 resultPlaceholder) :: rest ->
            emitApplyNested fnExpr [ arg1, arg2 ] resultPlaceholder rest state

        (Apply3 fnExpr arg1 arg2 arg3 resultPlaceholder) :: rest ->
            emitApplyNested fnExpr [ arg1, arg2, arg3 ] resultPlaceholder rest state

        (Apply4 fnExpr arg1 arg2 arg3 arg4 resultPlaceholder) :: rest ->
            emitApplyNested fnExpr [ arg1, arg2, arg3, arg4 ] resultPlaceholder rest state

        (Apply5 fnExpr arg1 arg2 arg3 arg4 arg5 resultPlaceholder) :: rest ->
            emitApplyNested fnExpr [ arg1, arg2, arg3, arg4, arg5 ] resultPlaceholder rest state

        (PushValue valueExpr placeholderVar) :: rest ->
            emitPushValueNested valueExpr placeholderVar rest state

        (LoopDecodeList count _ itemRead order resultPlaceholder) :: rest ->
            emitLoopDecodeListNested count (fixedReadOf itemRead) order resultPlaceholder rest state

        (LoopSentinelDecodeList sentinel _ itemRead order resultPlaceholder) :: rest ->
            emitLoopSentinelDecodeListNested sentinel (fixedReadOf itemRead) order resultPlaceholder rest state

        ReturnNothing :: _ ->
            emitNothingResult state


{-| Emits the fixed-width read `read`, guarded by an `eco.span.require` of its
width, with the remaining operations `restOps` nested in the guard's
then-branch. The value read is bound to `placeholderVar`.
-}
emitReadWithNestedScfIf : FixedReadOp -> String -> List DecoderOp -> DecoderEmitState -> ( List MlirOp, String, Context )
emitReadWithNestedScfIf read placeholderVar restOps state =
    let
        ( bytesConstVar, ctx0 ) =
            Context.freshVar state.ctx

        ( ctx0b, bytesConstOp ) =
            Ops.mlirOp ctx0 "arith.constant"
                |> Ops.opBuilder.withResults [ ( bytesConstVar, I32 ) ]
                |> Ops.opBuilder.withAttrs (Dict.singleton "value" (IntAttr (Just I32) read.width))
                |> Ops.opBuilder.build

        ( okVar, ctx1 ) =
            Context.freshVar ctx0b

        requireAttrs =
            Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr spanCursorType, TypeAttr I32 ])

        ( ctx2, requireOp ) =
            Ops.mlirOp ctx1 "eco.span.require"
                |> Ops.opBuilder.withOperands [ state.cursor, bytesConstVar ]
                |> Ops.opBuilder.withResults [ ( okVar, I1 ) ]
                |> Ops.opBuilder.withAttrs requireAttrs
                |> Ops.opBuilder.build

        ( valueVar, ctx3 ) =
            Context.freshVar ctx2

        ( newCursor, ctx4 ) =
            Context.freshVar ctx3

        ( ctx5, readOp ) =
            Ops.mlirOp ctx4 read.opName
                |> Ops.opBuilder.withOperands [ state.bytesVar, state.cursor ]
                |> Ops.opBuilder.withAttrs (fixedReadAttrs read)
                |> Ops.opBuilder.withResults [ ( valueVar, read.valueType ), ( newCursor, spanCursorType ) ]
                |> Ops.opBuilder.build

        updatedState =
            { state
                | ctx = ctx5
                , cursor = newCursor
                , varMapping = Dict.insert placeholderVar valueVar state.varMapping
                , varTypes = Dict.insert valueVar read.valueType state.varTypes
            }

        ( thenBodyOps, thenResultVar, ctx6 ) =
            emitDecoderOpsNested restOps updatedState

        ( ctx7, thenYieldOp ) =
            Ops.mlirOp ctx6 "scf.yield"
                |> Ops.opBuilder.withOperands [ thenResultVar ]
                |> Ops.opBuilder.build

        thenRegion =
            Ops.mkRegion [] (readOp :: thenBodyOps) thenYieldOp

        ( nothingVar, ctx8 ) =
            Context.freshVar ctx7

        ( ctx9, nothingOp ) =
            nothingOf state ctx8 nothingVar

        ( ctx10, elseYieldOp ) =
            Ops.mlirOp ctx9 "scf.yield"
                |> Ops.opBuilder.withOperands [ nothingVar ]
                |> Ops.opBuilder.build

        elseRegion =
            Ops.mkRegion [] [ nothingOp ] elseYieldOp

        ( ifResultVar, ctx11 ) =
            Context.freshVar ctx10

        ( ctx12, ifOp ) =
            Ops.mlirOp ctx11 "scf.if"
                |> Ops.opBuilder.withOperands [ okVar ]
                |> Ops.opBuilder.withResults [ ( ifResultVar, Types.ecoValue ) ]
                |> Ops.opBuilder.withRegions [ thenRegion, elseRegion ]
                |> Ops.opBuilder.build
    in
    ( [ bytesConstOp, requireOp, ifOp ], ifResultVar, ctx12 )


{-| Turns `readOp`, an `eco.span.extract` whose bytes are `bytesVar`, into an
`eco.span.advance` over the same count when none of `laterOps` uses the bytes, and
otherwise returns it unchanged. A decoder such as `bytes n |> andThen (\_ -> ...)`
only skips `n` bytes, and need not copy them into a new object first.
-}
skipIfUnused : String -> List MlirOp -> MlirOp -> MlirOp
skipIfUnused bytesVar laterOps readOp =
    case ( readOp.operands, readOp.results ) of
        ( [ _, cursor, count ], [ _, ( newCursor, cursorType ) ] ) ->
            if List.any (usesVar bytesVar) laterOps then
                readOp

            else
                { readOp
                    | name = "eco.span.advance"
                    , operands = [ cursor, count ]
                    , results = [ ( newCursor, cursorType ) ]
                    , attrs =
                        Dict.singleton "_operand_types"
                            (ArrayAttr Nothing [ TypeAttr cursorType, TypeAttr I32 ])
                }

        _ ->
            readOp


{-| Returns whether `op`, or any operation nested in its regions, takes `var`
as an operand.
-}
usesVar : String -> MlirOp -> Bool
usesVar var op =
    List.member var op.operands
        || List.any
            (\(MlirRegion region) ->
                List.any (blockUsesVar var) (region.entry :: OrderedDict.values region.blocks)
            )
            op.regions


{-| Returns whether any operation of `block`, its terminator included, takes
`var` as an operand.
-}
blockUsesVar : String -> MlirBlock -> Bool
blockUsesVar var block =
    List.any (usesVar var) (block.terminator :: block.body)


{-| Emits a read of a bytes value whose length is the value of `lenExpr`,
guarded by an `eco.span.require` of that length, with the remaining operations
nested in the guard's then-branch. The bytes read are bound to `placeholderVar`.
When nothing emitted for the remaining operations uses them, the read only moves
the cursor.
-}
emitReadBytesNested : Mono.MonoExpr -> String -> List DecoderOp -> DecoderEmitState -> ( List MlirOp, String, Context )
emitReadBytesNested lenExpr placeholderVar restOps state =
    let
        lenResult =
            state.compileExpr lenExpr state.ctx

        ( lenI32Var, ctxTrunc0 ) =
            Context.freshVar lenResult.ctx

        truncAttrs =
            Dict.singleton "_operand_types"
                (ArrayAttr Nothing [ TypeAttr lenResult.resultType ])

        ( ctxTrunc1, truncOp ) =
            Ops.mlirOp ctxTrunc0 "arith.trunci"
                |> Ops.opBuilder.withOperands [ lenResult.resultVar ]
                |> Ops.opBuilder.withResults [ ( lenI32Var, I32 ) ]
                |> Ops.opBuilder.withAttrs truncAttrs
                |> Ops.opBuilder.build

        ( okVar, ctx1 ) =
            Context.freshVar ctxTrunc1

        -- The require takes the untruncated length: a negative one, or one of
        -- 2^32 or more, must fail it rather than pass truncated. The truncated
        -- one is used only where the require has passed.
        requireAttrs =
            Dict.singleton "_operand_types"
                (ArrayAttr Nothing [ TypeAttr spanCursorType, TypeAttr lenResult.resultType ])

        ( ctx2, requireOp ) =
            Ops.mlirOp ctx1 "eco.span.require"
                |> Ops.opBuilder.withOperands [ state.cursor, lenResult.resultVar ]
                |> Ops.opBuilder.withResults [ ( okVar, I1 ) ]
                |> Ops.opBuilder.withAttrs requireAttrs
                |> Ops.opBuilder.build

        ( bytesVar, ctx3 ) =
            Context.freshVar ctx2

        ( newCursor, ctx4 ) =
            Context.freshVar ctx3

        readAttrs =
            Dict.singleton "_operand_types"
                (ArrayAttr Nothing [ TypeAttr Types.ecoValue, TypeAttr spanCursorType, TypeAttr I32 ])

        ( ctx5, readOp ) =
            Ops.mlirOp ctx4 "eco.span.extract"
                |> Ops.opBuilder.withOperands [ state.bytesVar, state.cursor, lenI32Var ]
                |> Ops.opBuilder.withAttrs readAttrs
                |> Ops.opBuilder.withResults [ ( bytesVar, Types.ecoValue ), ( newCursor, spanCursorType ) ]
                |> Ops.opBuilder.build

        updatedState =
            { state
                | ctx = ctx5
                , cursor = newCursor
                , varMapping = Dict.insert placeholderVar bytesVar state.varMapping
                , varTypes = Dict.insert bytesVar Types.ecoValue state.varTypes
            }

        ( thenBodyOps, thenResultVar, ctx6 ) =
            emitDecoderOpsNested restOps updatedState

        ( ctx7, thenYieldOp ) =
            Ops.mlirOp ctx6 "scf.yield"
                |> Ops.opBuilder.withOperands [ thenResultVar ]
                |> Ops.opBuilder.build

        thenRegion =
            Ops.mkRegion [] (skipIfUnused bytesVar (thenYieldOp :: thenBodyOps) readOp :: thenBodyOps) thenYieldOp

        ( nothingVar, ctx8 ) =
            Context.freshVar ctx7

        ( ctx9, nothingOp ) =
            nothingOf state ctx8 nothingVar

        ( ctx10, elseYieldOp ) =
            Ops.mlirOp ctx9 "scf.yield"
                |> Ops.opBuilder.withOperands [ nothingVar ]
                |> Ops.opBuilder.build

        elseRegion =
            Ops.mkRegion [] [ nothingOp ] elseYieldOp

        ( ifResultVar, ctx11 ) =
            Context.freshVar ctx10

        ( ctx12, ifOp ) =
            Ops.mlirOp ctx11 "scf.if"
                |> Ops.opBuilder.withOperands [ okVar ]
                |> Ops.opBuilder.withResults [ ( ifResultVar, Types.ecoValue ) ]
                |> Ops.opBuilder.withRegions [ thenRegion, elseRegion ]
                |> Ops.opBuilder.build
    in
    ( lenResult.ops ++ [ truncOp, requireOp, ifOp ], ifResultVar, ctx12 )


{-| Emits a read of a UTF-8 string whose length in bytes is the value of
`lenExpr`, and binds the string to `placeholderVar`. An `eco.span.require` of
that length guards the read, and the read's own result, whether the bytes are
valid UTF-8, guards the remaining operations; either failing gives `Nothing`.
-}
emitReadUtf8Nested : Mono.MonoExpr -> String -> List DecoderOp -> DecoderEmitState -> ( List MlirOp, String, Context )
emitReadUtf8Nested lenExpr placeholderVar restOps state =
    let
        lenResult =
            state.compileExpr lenExpr state.ctx

        ( lenI32Var, ctxTrunc0 ) =
            Context.freshVar lenResult.ctx

        truncAttrs =
            Dict.singleton "_operand_types"
                (ArrayAttr Nothing [ TypeAttr lenResult.resultType ])

        ( ctxTrunc1, truncOp ) =
            Ops.mlirOp ctxTrunc0 "arith.trunci"
                |> Ops.opBuilder.withOperands [ lenResult.resultVar ]
                |> Ops.opBuilder.withResults [ ( lenI32Var, I32 ) ]
                |> Ops.opBuilder.withAttrs truncAttrs
                |> Ops.opBuilder.build

        ( okVar, ctx1 ) =
            Context.freshVar ctxTrunc1

        -- The require takes the untruncated length: a negative one, or one of
        -- 2^32 or more, must fail it rather than pass truncated. The truncated
        -- one is used only where the require has passed.
        requireAttrs =
            Dict.singleton "_operand_types"
                (ArrayAttr Nothing [ TypeAttr spanCursorType, TypeAttr lenResult.resultType ])

        ( ctx2, requireOp ) =
            Ops.mlirOp ctx1 "eco.span.require"
                |> Ops.opBuilder.withOperands [ state.cursor, lenResult.resultVar ]
                |> Ops.opBuilder.withResults [ ( okVar, I1 ) ]
                |> Ops.opBuilder.withAttrs requireAttrs
                |> Ops.opBuilder.build

        ( stringVar, ctx3 ) =
            Context.freshVar ctx2

        ( newCursor, ctx4 ) =
            Context.freshVar ctx3

        ( readOkVar, ctx4b ) =
            Context.freshVar ctx4

        readAttrs =
            Dict.singleton "_operand_types"
                (ArrayAttr Nothing [ TypeAttr spanCursorType, TypeAttr I32 ])

        ( ctx5, readOp ) =
            Ops.mlirOp ctx4b "eco.string.utf8_decode"
                |> Ops.opBuilder.withOperands [ state.cursor, lenI32Var ]
                |> Ops.opBuilder.withAttrs readAttrs
                |> Ops.opBuilder.withResults [ ( stringVar, Types.ecoValue ), ( newCursor, spanCursorType ), ( readOkVar, I1 ) ]
                |> Ops.opBuilder.build

        updatedState =
            { state
                | ctx = ctx5
                , cursor = newCursor
                , varMapping = Dict.insert placeholderVar stringVar state.varMapping
                , varTypes = Dict.insert stringVar Types.ecoValue state.varTypes
            }

        ( validIfOp, validIfVar, ctx6 ) =
            emitIfElseNothing state readOkVar (emitDecoderOpsNested restOps updatedState)

        ( ctx7, thenYieldOp ) =
            Ops.mlirOp ctx6 "scf.yield"
                |> Ops.opBuilder.withOperands [ validIfVar ]
                |> Ops.opBuilder.build

        thenRegion =
            Ops.mkRegion [] [ readOp, validIfOp ] thenYieldOp

        ( nothingVar, ctx8 ) =
            Context.freshVar ctx7

        ( ctx9, nothingOp ) =
            nothingOf state ctx8 nothingVar

        ( ctx10, elseYieldOp ) =
            Ops.mlirOp ctx9 "scf.yield"
                |> Ops.opBuilder.withOperands [ nothingVar ]
                |> Ops.opBuilder.build

        elseRegion =
            Ops.mkRegion [] [ nothingOp ] elseYieldOp

        ( ifResultVar, ctx11 ) =
            Context.freshVar ctx10

        ( ctx12, ifOp ) =
            Ops.mlirOp ctx11 "scf.if"
                |> Ops.opBuilder.withOperands [ okVar ]
                |> Ops.opBuilder.withResults [ ( ifResultVar, Types.ecoValue ) ]
                |> Ops.opBuilder.withRegions [ thenRegion, elseRegion ]
                |> Ops.opBuilder.build
    in
    ( lenResult.ops ++ [ truncOp, requireOp, ifOp ], ifResultVar, ctx12 )


{-| Emits a read of a bytes value whose length is the earlier value bound to
`lenPlaceholderVar`, as `emitReadBytesNested` does for a length expression, and
binds the bytes to `resultPlaceholderVar`. A placeholder with no value is used
as an SSA name itself, and a value of unknown type is taken to be an `i64`.
-}
emitReadBytesVarNested : String -> String -> List DecoderOp -> DecoderEmitState -> ( List MlirOp, String, Context )
emitReadBytesVarNested lenPlaceholderVar resultPlaceholderVar restOps state =
    let
        actualLenVar =
            Dict.get lenPlaceholderVar state.varMapping
                |> Maybe.withDefault lenPlaceholderVar

        lenType =
            Dict.get actualLenVar state.varTypes
                |> Maybe.withDefault I64

        ( lenI32Var, ctxTrunc0 ) =
            Context.freshVar state.ctx

        truncAttrs =
            Dict.singleton "_operand_types"
                (ArrayAttr Nothing [ TypeAttr lenType ])

        ( ctxTrunc1, truncOp ) =
            Ops.mlirOp ctxTrunc0 "arith.trunci"
                |> Ops.opBuilder.withOperands [ actualLenVar ]
                |> Ops.opBuilder.withResults [ ( lenI32Var, I32 ) ]
                |> Ops.opBuilder.withAttrs truncAttrs
                |> Ops.opBuilder.build

        ( okVar, ctx1 ) =
            Context.freshVar ctxTrunc1

        -- The require takes the untruncated length: a negative one, or one of
        -- 2^32 or more, must fail it rather than pass truncated. The truncated
        -- one is used only where the require has passed.
        requireAttrs =
            Dict.singleton "_operand_types"
                (ArrayAttr Nothing [ TypeAttr spanCursorType, TypeAttr lenType ])

        ( ctx2, requireOp ) =
            Ops.mlirOp ctx1 "eco.span.require"
                |> Ops.opBuilder.withOperands [ state.cursor, actualLenVar ]
                |> Ops.opBuilder.withResults [ ( okVar, I1 ) ]
                |> Ops.opBuilder.withAttrs requireAttrs
                |> Ops.opBuilder.build

        ( bytesVar, ctx3 ) =
            Context.freshVar ctx2

        ( newCursor, ctx4 ) =
            Context.freshVar ctx3

        readAttrs =
            Dict.singleton "_operand_types"
                (ArrayAttr Nothing [ TypeAttr Types.ecoValue, TypeAttr spanCursorType, TypeAttr I32 ])

        ( ctx5, readOp ) =
            Ops.mlirOp ctx4 "eco.span.extract"
                |> Ops.opBuilder.withOperands [ state.bytesVar, state.cursor, lenI32Var ]
                |> Ops.opBuilder.withAttrs readAttrs
                |> Ops.opBuilder.withResults [ ( bytesVar, Types.ecoValue ), ( newCursor, spanCursorType ) ]
                |> Ops.opBuilder.build

        updatedState =
            { state
                | ctx = ctx5
                , cursor = newCursor
                , varMapping = Dict.insert resultPlaceholderVar bytesVar state.varMapping
                , varTypes = Dict.insert bytesVar Types.ecoValue state.varTypes
            }

        ( thenBodyOps, thenResultVar, ctx6 ) =
            emitDecoderOpsNested restOps updatedState

        ( ctx7, thenYieldOp ) =
            Ops.mlirOp ctx6 "scf.yield"
                |> Ops.opBuilder.withOperands [ thenResultVar ]
                |> Ops.opBuilder.build

        thenRegion =
            Ops.mkRegion [] (skipIfUnused bytesVar (thenYieldOp :: thenBodyOps) readOp :: thenBodyOps) thenYieldOp

        ( nothingVar, ctx8 ) =
            Context.freshVar ctx7

        ( ctx9, nothingOp ) =
            nothingOf state ctx8 nothingVar

        ( ctx10, elseYieldOp ) =
            Ops.mlirOp ctx9 "scf.yield"
                |> Ops.opBuilder.withOperands [ nothingVar ]
                |> Ops.opBuilder.build

        elseRegion =
            Ops.mkRegion [] [ nothingOp ] elseYieldOp

        ( ifResultVar, ctx11 ) =
            Context.freshVar ctx10

        ( ctx12, ifOp ) =
            Ops.mlirOp ctx11 "scf.if"
                |> Ops.opBuilder.withOperands [ okVar ]
                |> Ops.opBuilder.withResults [ ( ifResultVar, Types.ecoValue ) ]
                |> Ops.opBuilder.withRegions [ thenRegion, elseRegion ]
                |> Ops.opBuilder.build
    in
    ( [ truncOp, requireOp, ifOp ], ifResultVar, ctx12 )


{-| Emits a read of a UTF-8 string whose length in bytes is the earlier value
bound to `lenPlaceholderVar`, as `emitReadUtf8Nested` does for a length
expression, and binds the string to `resultPlaceholderVar`. A placeholder with
no value is used as an SSA name itself, and a value of unknown type is taken to
be an `i64`.
-}
emitReadUtf8VarNested : String -> String -> List DecoderOp -> DecoderEmitState -> ( List MlirOp, String, Context )
emitReadUtf8VarNested lenPlaceholderVar resultPlaceholderVar restOps state =
    let
        actualLenVar =
            Dict.get lenPlaceholderVar state.varMapping
                |> Maybe.withDefault lenPlaceholderVar

        lenType =
            Dict.get actualLenVar state.varTypes
                |> Maybe.withDefault I64

        ( lenI32Var, ctxTrunc0 ) =
            Context.freshVar state.ctx

        truncAttrs =
            Dict.singleton "_operand_types"
                (ArrayAttr Nothing [ TypeAttr lenType ])

        ( ctxTrunc1, truncOp ) =
            Ops.mlirOp ctxTrunc0 "arith.trunci"
                |> Ops.opBuilder.withOperands [ actualLenVar ]
                |> Ops.opBuilder.withResults [ ( lenI32Var, I32 ) ]
                |> Ops.opBuilder.withAttrs truncAttrs
                |> Ops.opBuilder.build

        ( okVar, ctx1 ) =
            Context.freshVar ctxTrunc1

        -- The require takes the untruncated length: a negative one, or one of
        -- 2^32 or more, must fail it rather than pass truncated. The truncated
        -- one is used only where the require has passed.
        requireAttrs =
            Dict.singleton "_operand_types"
                (ArrayAttr Nothing [ TypeAttr spanCursorType, TypeAttr lenType ])

        ( ctx2, requireOp ) =
            Ops.mlirOp ctx1 "eco.span.require"
                |> Ops.opBuilder.withOperands [ state.cursor, actualLenVar ]
                |> Ops.opBuilder.withResults [ ( okVar, I1 ) ]
                |> Ops.opBuilder.withAttrs requireAttrs
                |> Ops.opBuilder.build

        ( stringVar, ctx3 ) =
            Context.freshVar ctx2

        ( newCursor, ctx4 ) =
            Context.freshVar ctx3

        ( readOkVar, ctx4b ) =
            Context.freshVar ctx4

        readAttrs =
            Dict.singleton "_operand_types"
                (ArrayAttr Nothing [ TypeAttr spanCursorType, TypeAttr I32 ])

        ( ctx5, readOp ) =
            Ops.mlirOp ctx4b "eco.string.utf8_decode"
                |> Ops.opBuilder.withOperands [ state.cursor, lenI32Var ]
                |> Ops.opBuilder.withAttrs readAttrs
                |> Ops.opBuilder.withResults [ ( stringVar, Types.ecoValue ), ( newCursor, spanCursorType ), ( readOkVar, I1 ) ]
                |> Ops.opBuilder.build

        updatedState =
            { state
                | ctx = ctx5
                , cursor = newCursor
                , varMapping = Dict.insert resultPlaceholderVar stringVar state.varMapping
                , varTypes = Dict.insert stringVar Types.ecoValue state.varTypes
            }

        ( validIfOp, validIfVar, ctx6 ) =
            emitIfElseNothing state readOkVar (emitDecoderOpsNested restOps updatedState)

        ( ctx7, thenYieldOp ) =
            Ops.mlirOp ctx6 "scf.yield"
                |> Ops.opBuilder.withOperands [ validIfVar ]
                |> Ops.opBuilder.build

        thenRegion =
            Ops.mkRegion [] [ readOp, validIfOp ] thenYieldOp

        ( nothingVar, ctx8 ) =
            Context.freshVar ctx7

        ( ctx9, nothingOp ) =
            nothingOf state ctx8 nothingVar

        ( ctx10, elseYieldOp ) =
            Ops.mlirOp ctx9 "scf.yield"
                |> Ops.opBuilder.withOperands [ nothingVar ]
                |> Ops.opBuilder.build

        elseRegion =
            Ops.mkRegion [] [ nothingOp ] elseYieldOp

        ( ifResultVar, ctx11 ) =
            Context.freshVar ctx10

        ( ctx12, ifOp ) =
            Ops.mlirOp ctx11 "scf.if"
                |> Ops.opBuilder.withOperands [ okVar ]
                |> Ops.opBuilder.withResults [ ( ifResultVar, Types.ecoValue ) ]
                |> Ops.opBuilder.withRegions [ thenRegion, elseRegion ]
                |> Ops.opBuilder.build
    in
    ( [ truncOp, requireOp, ifOp ], ifResultVar, ctx12 )


{-| Emits the application of the function `fnExpr` to the values bound to
`argPlaceholders`, binds the result to `resultPlaceholder`, and emits the
remaining operations after it.

A lambda literal with as many parameters as there are arguments is compiled in
place, by `emitApplyInPlace`. Any other function is called, by `emitApplyCall`.

-}
emitApplyNested : Mono.MonoExpr -> List String -> String -> List DecoderOp -> DecoderEmitState -> ( List MlirOp, String, Context )
emitApplyNested fnExpr argPlaceholders resultPlaceholder restOps state =
    case fnExpr of
        Mono.MonoClosure info body _ ->
            if List.length info.params == List.length argPlaceholders then
                emitApplyInPlace info body argPlaceholders resultPlaceholder restOps state

            else
                emitApplyCall fnExpr argPlaceholders resultPlaceholder restOps state

        _ ->
            emitApplyCall fnExpr argPlaceholders resultPlaceholder restOps state


{-| Applies a lambda literal in place, given its `info` and `body`, binds the
result to `resultPlaceholder`, and emits the remaining operations after it.

Each parameter is bound to the value of its argument, each capture to the
expression it captures (a `let` around `body`), and `body` is compiled where the
call would be, so no closure is built for the lambda. An argument placeholder with
no value is used as an SSA name itself, and one of unknown type is taken to be an
`!eco.value`.

-}
emitApplyInPlace : Mono.ClosureInfo -> Mono.MonoExpr -> List String -> String -> List DecoderOp -> DecoderEmitState -> ( List MlirOp, String, Context )
emitApplyInPlace info body argPlaceholders resultPlaceholder restOps state =
    let
        ctxArgs =
            List.foldl
                (\( placeholder, ( name, _ ) ) c ->
                    let
                        var =
                            Dict.get placeholder state.varMapping
                                |> Maybe.withDefault placeholder

                        ty =
                            Dict.get var state.varTypes
                                |> Maybe.withDefault Types.ecoValue
                    in
                    Context.addVarMapping name var ty c
                )
                state.ctx
                (List.map2 Tuple.pair argPlaceholders info.params)

        -- A capture of the variable of the same name needs no binding: it is in scope
        -- already, and `let k = k` would bind `k` to itself.
        withCaptures =
            List.foldr
                (\( name, captured, _ ) inner ->
                    case captured of
                        Mono.MonoVarLocal outer _ ->
                            if outer == name then
                                inner

                            else
                                Mono.MonoLet (Mono.MonoDef name captured) inner (Mono.typeOf inner)

                        _ ->
                            Mono.MonoLet (Mono.MonoDef name captured) inner (Mono.typeOf inner)
                )
                body
                info.captures

        bodyResult =
            state.compileExpr withCaptures ctxArgs

        -- The body's value as a call would return it: a raw Bool (`i1`) is boxed.
        boxed =
            if bodyResult.resultType == I1 then
                let
                    ( boxedVar, c1 ) =
                        Context.freshVar bodyResult.ctx

                    ( c2, boxOp ) =
                        Ops.mlirOp c1 "eco.box"
                            |> Ops.opBuilder.withOperands [ bodyResult.resultVar ]
                            |> Ops.opBuilder.withResults [ ( boxedVar, Types.ecoValue ) ]
                            |> Ops.opBuilder.withAttrs (Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr I1 ]))
                            |> Ops.opBuilder.build
                in
                { ops = [ boxOp ], var = boxedVar, ty = Types.ecoValue, ctx = c2 }

            else
                { ops = [], var = bodyResult.resultVar, ty = bodyResult.resultType, ctx = bodyResult.ctx }

        updatedState =
            { state
                | -- The parameters are in scope in the body only.
                  ctx = Context.leaveInPlace state.ctx boxed.ctx
                , varMapping = Dict.insert resultPlaceholder boxed.var state.varMapping
                , varTypes = Dict.insert boxed.var boxed.ty state.varTypes
            }

        ( restBodyOps, resultVar, finalCtx ) =
            emitDecoderOpsNested restOps updatedState
    in
    ( bodyResult.ops ++ boxed.ops ++ restBodyOps, resultVar, finalCtx )


{-| Emits a call of the function `fnExpr` on the values bound to
`argPlaceholders`, binds the result to `resultPlaceholder`, and emits the
remaining operations after it.

The call is compiled as the Elm expression `fnExpr a1 .. an`, with each `ai` a
fresh local bound to the argument's value, so the expression generator chooses
how the function is called. When the parameters in the first stage of `fnExpr`'s
type are not as many as the arguments, `emitApplyPapExtend` applies it instead.

-}
emitApplyCall : Mono.MonoExpr -> List String -> String -> List DecoderOp -> DecoderEmitState -> ( List MlirOp, String, Context )
emitApplyCall fnExpr argPlaceholders resultPlaceholder restOps state =
    let
        nArgs =
            List.length argPlaceholders

        paramTypes =
            case Mono.typeOf fnExpr of
                Mono.MFunction _ params _ ->
                    List.map Hash.value params

                _ ->
                    []
    in
    if List.length paramTypes /= nArgs then
        emitApplyPapExtend fnExpr argPlaceholders resultPlaceholder restOps state

    else
        let
            -- One fresh local per argument, mapped to the SSA value read for it.
            ( argLocals, ctxArgs ) =
                List.foldl
                    (\( placeholder, paramType ) ( acc, c ) ->
                        let
                            var =
                                Dict.get placeholder state.varMapping
                                    |> Maybe.withDefault placeholder

                            ty =
                                Dict.get var state.varTypes
                                    |> Maybe.withDefault Types.ecoValue

                            ( localName, c1 ) =
                                Context.freshVar c

                            name =
                                "bf_arg" ++ String.dropLeft 1 localName
                        in
                        ( Mono.MonoVarLocal name paramType :: acc
                        , Context.addVarMapping name var ty c1
                        )
                    )
                    ( [], state.ctx )
                    (List.map2 Tuple.pair argPlaceholders paramTypes)

            -- A global or kernel gets the call kind that allows a direct call, and
            -- any other function value the generic kind.
            callInfo =
                case fnExpr of
                    Mono.MonoVarGlobal _ _ _ ->
                        directCallInfo

                    Mono.MonoVarKernel _ _ _ _ _ ->
                        directCallInfo

                    _ ->
                        Mono.defaultCallInfo

            directCallInfo =
                let
                    info =
                        Mono.defaultCallInfo
                in
                { info | callKind = Mono.CallDirectFlat }

            callExpr =
                Mono.MonoCall A.zero
                    fnExpr
                    (List.reverse argLocals)
                    (uncurryReturnType (Mono.typeOf fnExpr) nArgs)
                    callInfo

            callResult =
                state.compileExpr callExpr ctxArgs

            updatedState =
                { state
                    | ctx = callResult.ctx
                    , varMapping = Dict.insert resultPlaceholder callResult.resultVar state.varMapping
                    , varTypes = Dict.insert callResult.resultVar callResult.resultType state.varTypes
                }

            ( restBodyOps, resultVar, finalCtx ) =
                emitDecoderOpsNested restOps updatedState
        in
        ( callResult.ops ++ restBodyOps, resultVar, finalCtx )


{-| Emits an `eco.papExtend` that applies the value of `fnExpr` to the values
bound to `argPlaceholders`, binds the result to `resultPlaceholder`, and emits
the remaining operations after it.

The result's type is the one `fnExprReturnType` gives. An argument placeholder
with no value is used as an SSA name itself, and one of unknown type is taken to
be an `!eco.value`.

-}
emitApplyPapExtend : Mono.MonoExpr -> List String -> String -> List DecoderOp -> DecoderEmitState -> ( List MlirOp, String, Context )
emitApplyPapExtend fnExpr argPlaceholders resultPlaceholder restOps state =
    let
        fnResult =
            state.compileExpr fnExpr state.ctx

        actualArgVarsAndTypes =
            List.map
                (\placeholder ->
                    let
                        var =
                            Dict.get placeholder state.varMapping
                                |> Maybe.withDefault placeholder

                        ty =
                            Dict.get var state.varTypes
                                |> Maybe.withDefault Types.ecoValue
                    in
                    ( var, ty )
                )
                argPlaceholders

        actualArgVars =
            List.map Tuple.first actualArgVarsAndTypes

        actualArgTypes =
            List.map Tuple.second actualArgVarsAndTypes

        saturatedResultType =
            fnExprReturnType fnExpr (List.length argPlaceholders)

        ( resVar, ctx1 ) =
            Context.freshVar fnResult.ctx

        allOperandNames =
            fnResult.resultVar :: actualArgVars

        allOperandTypes =
            fnResult.resultType :: actualArgTypes

        papExtendAttrs =
            Dict.fromList
                [ ( "_operand_types", ArrayAttr Nothing (List.map TypeAttr allOperandTypes) )
                , ( "remaining_arity", IntAttr Nothing (List.length argPlaceholders) )
                , ( "slot_kinds", Ops.slotKindsAttr actualArgTypes )
                ]

        ( ctx2, papExtendOp ) =
            Ops.mlirOp ctx1 "eco.papExtend"
                |> Ops.opBuilder.withOperands allOperandNames
                |> Ops.opBuilder.withResults [ ( resVar, saturatedResultType ) ]
                |> Ops.opBuilder.withAttrs papExtendAttrs
                |> Ops.opBuilder.build

        updatedState =
            { state
                | ctx = ctx2
                , varMapping = Dict.insert resultPlaceholder resVar state.varMapping
                , varTypes = Dict.insert resVar saturatedResultType state.varTypes
            }

        ( restBodyOps, resultVar, finalCtx ) =
            emitDecoderOpsNested restOps updatedState
    in
    ( fnResult.ops ++ [ papExtendOp ] ++ restBodyOps, resultVar, finalCtx )


{-| Returns the ABI type of the type that `uncurryReturnType` finds for
`nArgs` arguments in the type recorded on `fnExpr`.
-}
fnExprReturnType : Mono.MonoExpr -> Int -> MlirType
fnExprReturnType fnExpr nArgs =
    let
        fnType =
            Mono.typeOf fnExpr
    in
    Types.monoTypeToAbi (uncurryReturnType fnType nArgs)


{-| Returns the type reached by handing `remainingArgs` arguments to the
nested function types of `monoType`, as many at a time as each has parameters. A
function type that gets only some of its arguments is stepped over whole, so the
parameters still missing are not in the type returned. A type that is not a
function is returned as it is, even with arguments left over.
-}
uncurryReturnType : Mono.MonoType -> Int -> Mono.MonoType
uncurryReturnType monoType remainingArgs =
    if remainingArgs <= 0 then
        monoType

    else
        case monoType of
            Mono.MFunction _ params returnType ->
                let
                    consumed =
                        min (List.length params) remainingArgs
                in
                uncurryReturnType (Hash.value returnType) (remainingArgs - consumed)

            _ ->
                monoType


{-| Emits the value of `valueExpr`, binds it to `placeholderVar`, and emits the
remaining operations after it.
-}
emitPushValueNested : Mono.MonoExpr -> String -> List DecoderOp -> DecoderEmitState -> ( List MlirOp, String, Context )
emitPushValueNested valueExpr placeholderVar restOps state =
    let
        exprResult =
            state.compileExpr valueExpr state.ctx

        updatedState =
            { state
                | ctx = exprResult.ctx
                , varMapping = Dict.insert placeholderVar exprResult.resultVar state.varMapping
                , varTypes = Dict.insert exprResult.resultVar exprResult.resultType state.varTypes
            }

        ( restBodyOps, resultVar, finalCtx ) =
            emitDecoderOpsNested restOps updatedState
    in
    ( exprResult.ops ++ restBodyOps, resultVar, finalCtx )


{-| Emits `Just` the value `varName`. A value whose recorded type is `i64`,
`f64` or `i32` is stored unboxed, with that type's slot kind; anything else,
including a value of unknown type, is stored as an `!eco.value`. Where the result
is nullable, `Just` the value is the value itself.
-}
emitJustResultWithVar : String -> DecoderEmitState -> ( List MlirOp, String, Context )
emitJustResultWithVar varName state =
    let
        varType =
            Dict.get varName state.varTypes
                |> Maybe.withDefault Types.ecoValue
    in
    if state.nullWord /= Nothing then
        -- The payload of a nullable type is never an Int, Float or Char.
        ( [], varName, state.ctx )

    else if Types.isUnboxable varType then
        let
            ( justVar, ctx1 ) =
                Context.freshVar state.ctx

            ( ctx2, justOp ) =
                Ops.ecoConstructCustom ctx1 justVar 0 "Just" [ ( varName, varType, Types.mlirTypeToKind varType ) ]
                    |> Tuple.mapSecond (Ops.withCensusId (CtorCensus.idForBytesFusionJust ctx1.ctorCensus))
        in
        ( [ justOp ], justVar, ctx2 )

    else
        let
            ( justVar, ctx1 ) =
                Context.freshVar state.ctx

            ( ctx2, justOp ) =
                Ops.ecoConstructCustom ctx1 justVar 0 "Just" [ ( varName, Types.ecoValue, 0 ) ]
                    |> Tuple.mapSecond (Ops.withCensusId (CtorCensus.idForBytesFusionJust ctx1.ctorCensus))
        in
        ( [ justOp ], justVar, ctx2 )


{-| Builds `Nothing` of the decoder's `Maybe`: its null word if that type is nullable.
-}
nothingOf : DecoderEmitState -> Context -> String -> ( Context, MlirOp )
nothingOf state ctx var =
    case state.nullWord of
        Just nullWord ->
            Ops.ecoNullWord ctx var nullWord

        Nothing ->
            Ops.ecoConstantNothing ctx var


{-| Emits `Nothing` as the decoder's result, in the form that `nothingOf` gives it.
-}
emitNothingResult : DecoderEmitState -> ( List MlirOp, String, Context )
emitNothingResult state =
    let
        ( nothingVar, ctx1 ) =
            Context.freshVar state.ctx

        ( ctx2, nothingOp ) =
            nothingOf state ctx1 nothingVar
    in
    ( [ nothingOp ], nothingVar, ctx2 )


{-| A fixed-width read: the op that does it (`eco.span.read` or
`eco.span.read_scalar`), the scalar code of a `read_scalar` (the `SpanScalar`
codes: i8 0, u16 1, i16 2, u32 3, i32 4, f32 5, f64 6), its byte order, its width
in bytes, and the type of the value it produces.
-}
type alias FixedReadOp =
    { opName : String
    , scalar : Maybe Int
    , endian : Maybe Endianness
    , width : Int
    , valueType : MlirType
    }


{-| Returns the op, scalar, byte order, width and value type of a fixed-width
read. Integer reads produce an `i64` and float reads an `f64`.
-}
fixedReadOf : IR.FixedRead -> FixedReadOp
fixedReadOf read =
    let
        scalarRead code endian width valueType =
            { opName = "eco.span.read_scalar", scalar = Just code, endian = endian, width = width, valueType = valueType }
    in
    case read of
        IR.RU8 ->
            { opName = "eco.span.read", scalar = Nothing, endian = Nothing, width = 1, valueType = I64 }

        IR.RI8 ->
            scalarRead 0 Nothing 1 I64

        IR.RU16 endian ->
            scalarRead 1 (Just endian) 2 I64

        IR.RI16 endian ->
            scalarRead 2 (Just endian) 2 I64

        IR.RU32 endian ->
            scalarRead 3 (Just endian) 4 I64

        IR.RI32 endian ->
            scalarRead 4 (Just endian) 4 I64

        IR.RF32 endian ->
            scalarRead 5 (Just endian) 4 F64

        IR.RF64 endian ->
            scalarRead 6 (Just endian) 8 F64


{-| Returns the attributes of the op that does `read`: its `scalar` and `endian`
when it has them, and its operand types.
-}
fixedReadAttrs : FixedReadOp -> Dict.Dict String MlirAttr
fixedReadAttrs read =
    [ Maybe.map (\code -> ( "scalar", IntAttr (Just I32) code )) read.scalar
    , Maybe.map (\endian -> ( "endian", endianToAttr endian )) read.endian
    , Just ( "_operand_types", ArrayAttr Nothing [ TypeAttr Types.ecoValue, TypeAttr spanCursorType ] )
    ]
        |> List.filterMap identity
        |> Dict.fromList


{-| Emits `read` at `cursor` into the bytes `buffer` with no bounds check.
Returns the ops, the value and the new cursor. The caller must already have
checked that `read.width` bytes are there.
-}
emitFixedRead : FixedReadOp -> String -> String -> Context -> ( List MlirOp, ( String, String ), Context )
emitFixedRead read buffer cursor ctx0 =
    let
        ( valueVar, ctx1 ) =
            Context.freshVar ctx0

        ( newCursor, ctx2 ) =
            Context.freshVar ctx1

        ( ctx3, readOp ) =
            Ops.mlirOp ctx2 read.opName
                |> Ops.opBuilder.withOperands [ buffer, cursor ]
                |> Ops.opBuilder.withAttrs (fixedReadAttrs read)
                |> Ops.opBuilder.withResults [ ( valueVar, read.valueType ), ( newCursor, spanCursorType ) ]
                |> Ops.opBuilder.build
    in
    ( [ readOp ], ( valueVar, newCursor ), ctx3 )


{-| Emits an `i64` constant. Returns the op and its SSA name.
-}
emitI64Const : Int -> Context -> ( MlirOp, String, Context )
emitI64Const value ctx0 =
    let
        ( var, ctx1 ) =
            Context.freshVar ctx0

        ( ctx2, op ) =
            Ops.arithConstantInt ctx1 var value
    in
    ( op, var, ctx2 )


{-| Emits the binary `arith` op `opName` on `lhs` and `rhs`, both of type
`operandType`, with a result of type `resultType`. Returns the op and its
result.
-}
emitArith : String -> MlirType -> MlirType -> String -> String -> Context -> ( MlirOp, String, Context )
emitArith opName operandType resultType lhs rhs ctx0 =
    let
        ( var, ctx1 ) =
            Context.freshVar ctx0

        ( ctx2, op ) =
            Ops.mlirOp ctx1 opName
                |> Ops.opBuilder.withOperands [ lhs, rhs ]
                |> Ops.opBuilder.withResults [ ( var, resultType ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.singleton "_operand_types"
                        (ArrayAttr Nothing [ TypeAttr operandType, TypeAttr operandType ])
                    )
                |> Ops.opBuilder.build
    in
    ( op, var, ctx2 )


{-| Emits the cons cell `head :: tail`, with the head stored unboxed under its
type's slot kind. Returns the op and the new list.
-}
emitConsUnboxed : ( String, MlirType ) -> String -> Context -> ( MlirOp, String, Context )
emitConsUnboxed head tail ctx0 =
    let
        ( var, ctx1 ) =
            Context.freshVar ctx0

        ( ctx2, op ) =
            Ops.ecoConstructList ctx1 var head ( tail, Types.ecoValue ) True
    in
    ( op, var, ctx2 )


{-| Emits a call to the `List.reverse` kernel on `list`. Returns the ops and
the reversed list.
-}
emitReverseList : String -> Context -> ( List MlirOp, String, Context )
emitReverseList list ctx0 =
    let
        ( reversed, ctx1 ) =
            Context.freshVar ctx0

        ( ctx2, callOp ) =
            Ops.ecoCallNamed ctx1 reversed "Elm_Kernel_List_reverse" [ ( list, Types.ecoValue ) ] Types.ecoValue
    in
    ( [ callOp ], reversed, ctx2 )


{-| Emits the empty list constant. Returns the op and its SSA name.
-}
emitEmptyList : Context -> ( MlirOp, String, Context )
emitEmptyList ctx0 =
    let
        ( var, ctx1 ) =
            Context.freshVar ctx0

        ( ctx2, op ) =
            Ops.ecoConstantNil ctx1 var
    in
    ( op, var, ctx2 )


{-| Finishes a decoding loop whose accumulated list (items consed, so in reverse
read order) is `acc` and whose cursor is `cursor`: puts the list in `order`,
binds it to `resultPlaceholder` and emits the remaining operations. Returns the
ops and the result of the remaining operations.
-}
emitLoopResultThenRest : IR.ListOrder -> String -> String -> String -> List DecoderOp -> DecoderEmitState -> ( List MlirOp, String, Context )
emitLoopResultThenRest order acc cursor resultPlaceholder restOps state =
    let
        ( reverseOps, listVar, ctx1 ) =
            case order of
                IR.ReverseReadOrder ->
                    ( [], acc, state.ctx )

                IR.InReadOrder ->
                    emitReverseList acc state.ctx

        updatedState =
            { state
                | ctx = ctx1
                , cursor = cursor
                , varMapping = Dict.insert resultPlaceholder listVar state.varMapping
                , varTypes = Dict.insert listVar Types.ecoValue state.varTypes
            }

        ( restOpsEmitted, resultVar, ctx2 ) =
            emitDecoderOpsNested restOps updatedState
    in
    ( reverseOps ++ restOpsEmitted, resultVar, ctx2 )


{-| Emits `scf.if %ok` whose then-branch is `thenBody` (its ops and result) and
whose else-branch is `Nothing`. Returns the op and its result.
-}
emitIfElseNothing : DecoderEmitState -> String -> ( List MlirOp, String, Context ) -> ( MlirOp, String, Context )
emitIfElseNothing state okVar ( thenOps, thenResult, ctx0 ) =
    let
        ( ctx1, thenYield ) =
            Ops.scfYieldMany ctx0 [ ( thenResult, Types.ecoValue ) ]

        ( nothingVar, ctx2 ) =
            Context.freshVar ctx1

        ( ctx3, nothingOp ) =
            nothingOf state ctx2 nothingVar

        ( ctx4, elseYield ) =
            Ops.scfYieldMany ctx3 [ ( nothingVar, Types.ecoValue ) ]

        ( ifVar, ctx5 ) =
            Context.freshVar ctx4

        ( ctx6, ifOp ) =
            Ops.mlirOp ctx5 "scf.if"
                |> Ops.opBuilder.withOperands [ okVar ]
                |> Ops.opBuilder.withResults [ ( ifVar, Types.ecoValue ) ]
                |> Ops.opBuilder.withRegions
                    [ Ops.mkRegion [] thenOps thenYield
                    , Ops.mkRegion [] [ nothingOp ] elseYield
                    ]
                |> Ops.opBuilder.build
    in
    ( ifOp, ifVar, ctx6 )


{-| Emits a loop that decodes `count` items, each one fixed-width read, binds
the list of them in `order` to `resultPlaceholder`, and emits the remaining
operations after it.

A negative count is taken as zero. The bytes of all the items are checked once,
before the loop: an `eco.span.require` of the count times the item width, together with
a check that the product is at most 2147483647. When the check fails the decoder gives
`Nothing`; otherwise the reads inside the loop need no check of their own. The
loop is an `scf.while` over a counter, the cursor and the list so far, which
reads an item and conses it until the counter reaches zero.

-}
emitLoopDecodeListNested : IR.LoopCount -> FixedReadOp -> IR.ListOrder -> String -> List DecoderOp -> DecoderEmitState -> ( List MlirOp, String, Context )
emitLoopDecodeListNested count read order resultPlaceholder restOps state =
    let
        ( countOps, countVar, ctx1 ) =
            emitLoopCount count state

        ( zeroOp, zeroVar, ctx2 ) =
            emitI64Const 0 ctx1

        ( clampOp, clampedVar, ctx3 ) =
            emitArith "arith.maxsi" I64 I64 countVar zeroVar ctx2

        ( limitOp, limitVar, ctx4 ) =
            emitI64Const (2147483647 // read.width) ctx3

        ( fitsVar, ctx5 ) =
            Context.freshVar ctx4

        ( ctx6, fitsOp ) =
            Ops.arithCmpI ctx5 Ops.CmpSle fitsVar ( clampedVar, I64 ) ( limitVar, I64 )

        ( widthOp, widthVar, ctx7 ) =
            emitI64Const read.width ctx6

        ( totalOp, totalVar, ctx8 ) =
            emitArith "arith.muli" I64 I64 clampedVar widthVar ctx7

        ( total32Var, ctx9 ) =
            Context.freshVar ctx8

        ( ctx10, truncOp ) =
            Ops.mlirOp ctx9 "arith.trunci"
                |> Ops.opBuilder.withOperands [ totalVar ]
                |> Ops.opBuilder.withResults [ ( total32Var, I32 ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr I64 ]))
                |> Ops.opBuilder.build

        ( requireVar, ctx11 ) =
            Context.freshVar ctx10

        ( ctx12, requireOp ) =
            Ops.mlirOp ctx11 "eco.span.require"
                |> Ops.opBuilder.withOperands [ state.cursor, total32Var ]
                |> Ops.opBuilder.withResults [ ( requireVar, I1 ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.singleton "_operand_types"
                        (ArrayAttr Nothing [ TypeAttr spanCursorType, TypeAttr I32 ])
                    )
                |> Ops.opBuilder.build

        ( okOp, okVar, ctx13 ) =
            emitArith "arith.andi" I1 I1 fitsVar requireVar ctx12

        -- The loop goes inside the then-branch of the check.
        ( nilOp, nilVar, ctx14 ) =
            emitEmptyList ctx13

        ( beforeCounter, ctx15 ) =
            Context.freshVar ctx14

        ( beforeCursor, ctx16 ) =
            Context.freshVar ctx15

        ( beforeAcc, ctx17 ) =
            Context.freshVar ctx16

        ( moreVar, ctx18 ) =
            Context.freshVar ctx17

        ( ctx19, moreOp ) =
            Ops.arithCmpI ctx18 Ops.CmpSgt moreVar ( beforeCounter, I64 ) ( zeroVar, I64 )

        loopTypes =
            [ I64, spanCursorType, Types.ecoValue ]

        ( ctx20, conditionOp ) =
            Ops.scfCondition ctx19 moreVar (List.map2 Tuple.pair [ beforeCounter, beforeCursor, beforeAcc ] loopTypes)

        beforeRegion =
            Ops.mkRegion (List.map2 Tuple.pair [ beforeCounter, beforeCursor, beforeAcc ] loopTypes)
                [ moreOp ]
                conditionOp

        ( afterCounter, ctx21 ) =
            Context.freshVar ctx20

        ( afterCursor, ctx22 ) =
            Context.freshVar ctx21

        ( afterAcc, ctx23 ) =
            Context.freshVar ctx22

        ( readOps, ( valueVar, nextCursor ), ctx24 ) =
            emitFixedRead read state.bytesVar afterCursor ctx23

        ( oneOp, oneVar, ctx25 ) =
            emitI64Const 1 ctx24

        ( decOp, nextCounter, ctx26 ) =
            emitArith "arith.subi" I64 I64 afterCounter oneVar ctx25

        ( consOp, nextAcc, ctx27 ) =
            emitConsUnboxed ( valueVar, read.valueType ) afterAcc ctx26

        ( ctx28, yieldOp ) =
            Ops.scfYieldMany ctx27 (List.map2 Tuple.pair [ nextCounter, nextCursor, nextAcc ] loopTypes)

        afterRegion =
            Ops.mkRegion (List.map2 Tuple.pair [ afterCounter, afterCursor, afterAcc ] loopTypes)
                (readOps ++ [ oneOp, decOp, consOp ])
                yieldOp

        ( whileCounter, ctx29 ) =
            Context.freshVar ctx28

        ( whileCursor, ctx30 ) =
            Context.freshVar ctx29

        ( whileAcc, ctx31 ) =
            Context.freshVar ctx30

        ( ctx32, whileOp ) =
            Ops.scfWhile ctx31
                [ ( whileCounter, clampedVar, I64 )
                , ( whileCursor, state.cursor, spanCursorType )
                , ( whileAcc, nilVar, Types.ecoValue )
                ]
                beforeRegion
                afterRegion

        ( restOps_, restResult, ctx33 ) =
            emitLoopResultThenRest order whileAcc whileCursor resultPlaceholder restOps { state | ctx = ctx32 }

        ( ifOp, ifVar, ctx34 ) =
            emitIfElseNothing state okVar ( [ nilOp, whileOp ] ++ restOps_, restResult, ctx33 )
    in
    ( countOps
        ++ [ zeroOp, clampOp, limitOp, fitsOp, widthOp, totalOp, truncOp, requireOp, okOp, ifOp ]
    , ifVar
    , ctx34
    )


{-| Emits the count of a `LoopDecodeList` as an `i64`.

It crashes the compiler when the count is a placeholder with no value, or an
expression whose value is not an `i64`.

-}
emitLoopCount : IR.LoopCount -> DecoderEmitState -> ( List MlirOp, String, Context )
emitLoopCount count state =
    case count of
        IR.CountLiteral n ->
            let
                ( op, var, ctx1 ) =
                    emitI64Const n state.ctx
            in
            ( [ op ], var, ctx1 )

        IR.CountPlaceholder placeholder ->
            case Dict.get placeholder state.varMapping of
                Just var ->
                    ( [], var, state.ctx )

                Nothing ->
                    Crash.crash ("BytesFusion.Emit: loop count placeholder " ++ placeholder ++ " has no value")

        IR.CountExpression expr ->
            let
                result =
                    state.compileExpr expr state.ctx
            in
            if result.resultType == I64 then
                ( result.ops, result.resultVar, result.ctx )

            else
                Crash.crash "BytesFusion.Emit.emitLoopCount: REP_SSA_001 (an Int count expression compiles to i64)"


{-| Emits a loop that decodes items, each one fixed-width read, until one
equals `sentinel`, binds the list of the items before it in `order` to
`resultPlaceholder`, and emits the remaining operations after it.

The loop is an `scf.while` over the cursor, the list so far, and whether the
sentinel has been found. It continues while the sentinel has not been found and
an `eco.span.require` shows the next item's bytes are there, so every read is checked.
An item equal to the sentinel is consumed and sets the flag, and any other item
is consed. When the loop stops without the sentinel, because the input ran out,
the decoder gives `Nothing`.

The comparison with the sentinel is an integer comparison on the value read, so
`read` must be an integer read.

-}
emitLoopSentinelDecodeListNested : Int -> FixedReadOp -> IR.ListOrder -> String -> List DecoderOp -> DecoderEmitState -> ( List MlirOp, String, Context )
emitLoopSentinelDecodeListNested sentinel read order resultPlaceholder restOps state =
    let
        ( nilOp, nilVar, ctx1 ) =
            emitEmptyList state.ctx

        ( sentinelOp, sentinelVar, ctx2 ) =
            emitI64Const sentinel ctx1

        ( falseVar, ctx3 ) =
            Context.freshVar ctx2

        ( ctx4, falseOp ) =
            Ops.arithConstantBool ctx3 falseVar False

        ( trueVar, ctx5 ) =
            Context.freshVar ctx4

        ( ctx6, trueOp ) =
            Ops.arithConstantBool ctx5 trueVar True

        ( widthVar, ctx7 ) =
            Context.freshVar ctx6

        ( ctx8, widthOp ) =
            Ops.arithConstantInt32 ctx7 widthVar read.width

        loopTypes =
            [ spanCursorType, Types.ecoValue, I1 ]

        ( beforeCursor, ctx9 ) =
            Context.freshVar ctx8

        ( beforeAcc, ctx10 ) =
            Context.freshVar ctx9

        ( beforeFound, ctx11 ) =
            Context.freshVar ctx10

        ( requireVar, ctx12 ) =
            Context.freshVar ctx11

        ( ctx13, requireOp ) =
            Ops.mlirOp ctx12 "eco.span.require"
                |> Ops.opBuilder.withOperands [ beforeCursor, widthVar ]
                |> Ops.opBuilder.withResults [ ( requireVar, I1 ) ]
                |> Ops.opBuilder.withAttrs
                    (Dict.singleton "_operand_types"
                        (ArrayAttr Nothing [ TypeAttr spanCursorType, TypeAttr I32 ])
                    )
                |> Ops.opBuilder.build

        ( notFoundOp, notFoundVar, ctx14 ) =
            emitArith "arith.xori" I1 I1 beforeFound trueVar ctx13

        ( continueOp, continueVar, ctx15 ) =
            emitArith "arith.andi" I1 I1 notFoundVar requireVar ctx14

        ( ctx16, conditionOp ) =
            Ops.scfCondition ctx15 continueVar (List.map2 Tuple.pair [ beforeCursor, beforeAcc, beforeFound ] loopTypes)

        beforeRegion =
            Ops.mkRegion (List.map2 Tuple.pair [ beforeCursor, beforeAcc, beforeFound ] loopTypes)
                [ requireOp, notFoundOp, continueOp ]
                conditionOp

        ( afterCursor, ctx17 ) =
            Context.freshVar ctx16

        ( afterAcc, ctx18 ) =
            Context.freshVar ctx17

        ( afterFound, ctx19 ) =
            Context.freshVar ctx18

        ( readOps, ( valueVar, nextCursor ), ctx20 ) =
            emitFixedRead read state.bytesVar afterCursor ctx19

        ( isSentinelVar, ctx21 ) =
            Context.freshVar ctx20

        ( ctx22, isSentinelOp ) =
            Ops.arithCmpI ctx21 Ops.CmpEq isSentinelVar ( valueVar, I64 ) ( sentinelVar, I64 )

        ( ctx23, keepYield ) =
            Ops.scfYieldMany ctx22 [ ( afterAcc, Types.ecoValue ) ]

        ( consOp, consVar, ctx24 ) =
            emitConsUnboxed ( valueVar, read.valueType ) afterAcc ctx23

        ( ctx25, consYield ) =
            Ops.scfYieldMany ctx24 [ ( consVar, Types.ecoValue ) ]

        ( nextAcc, ctx26 ) =
            Context.freshVar ctx25

        ( ctx27, accIfOp ) =
            Ops.mlirOp ctx26 "scf.if"
                |> Ops.opBuilder.withOperands [ isSentinelVar ]
                |> Ops.opBuilder.withResults [ ( nextAcc, Types.ecoValue ) ]
                |> Ops.opBuilder.withRegions
                    [ Ops.mkRegion [] [] keepYield
                    , Ops.mkRegion [] [ consOp ] consYield
                    ]
                |> Ops.opBuilder.build

        ( ctx28, yieldOp ) =
            Ops.scfYieldMany ctx27 (List.map2 Tuple.pair [ nextCursor, nextAcc, isSentinelVar ] loopTypes)

        afterRegion =
            Ops.mkRegion (List.map2 Tuple.pair [ afterCursor, afterAcc, afterFound ] loopTypes)
                (readOps ++ [ isSentinelOp, accIfOp ])
                yieldOp

        ( whileCursor, ctx29 ) =
            Context.freshVar ctx28

        ( whileAcc, ctx30 ) =
            Context.freshVar ctx29

        ( whileFound, ctx31 ) =
            Context.freshVar ctx30

        ( ctx32, whileOp ) =
            Ops.scfWhile ctx31
                [ ( whileCursor, state.cursor, spanCursorType )
                , ( whileAcc, nilVar, Types.ecoValue )
                , ( whileFound, falseVar, I1 )
                ]
                beforeRegion
                afterRegion

        ( restOps_, restResult, ctx33 ) =
            emitLoopResultThenRest order whileAcc whileCursor resultPlaceholder restOps { state | ctx = ctx32 }

        ( ifOp, ifVar, ctx34 ) =
            emitIfElseNothing state whileFound ( restOps_, restResult, ctx33 )
    in
    ( [ nilOp, sentinelOp, falseOp, trueOp, widthOp, whileOp, ifOp ], ifVar, ctx34 )
