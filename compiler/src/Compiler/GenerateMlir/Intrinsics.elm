module Compiler.GenerateMlir.Intrinsics exposing (operationResultMlirType, unboxOperands, unboxToType, boxFromType, generateOperationOps, withValueEqType)

{-| Emits the MLIR for an intrinsic `Operation`: a kernel call that the back
end lowers to inline operations instead of a call to the kernel function.

Which calls are intrinsics, and which `Operation` each becomes, is decided by
`Compiler.IR.Kernel.Intrinsics`, whose `Intrinsic` docstring says what each
constructor stands for. The other kind of intrinsic, `ConstructList`, is
emitted by `Compiler.GenerateMlir.Expr`, because its operands may need boxing.
This module takes the decision as given and answers three questions about an
`Operation`: what MLIR type its result has, how its operands are brought to the
types the operation needs, and which operations compute it.

Operands arrive as SSA variables that may be boxed (`!eco.value`) where the
operation wants a primitive (`i64`, `f64`, `i1` or the Char type).
`unboxOperands` inserts an `eco.unbox` for each boxed operand in a primitive
slot. It never boxes; a slot that wants `!eco.value` takes the operand as it
is. Strings and Lists are always `!eco.value` operands.

Most operations are one MLIR operation. Three need more: `StringOrderCompare`
is a three-way compare followed by a test of its sign against zero; `ValueEq`
with `negate` (`/=`) is `eco.value.eq` followed by `eco.bool.not`; `StringEq`
is the same with `eco.string.eq`; and `BoolEq`
without `negate` (`==`) is `eco.bool.xor` followed by `eco.bool.not`, since
`eco.bool.xor` already computes `/=`. The operations of the extension of
plans/eco-span-06-eta-expand.md are sequences with loops and a fallback kernel
call: `CompositeCompare` (`Compiler.GenerateMlir.CompareSpan`), and
`StringAffix`, `CharCase`, `StringCase`, `StringToInt` and `StringCons`
(`Compiler.GenerateMlir.StringSpan`). `generateOperationOps` emits every
operation, these included. `AppendString` is the span sequence of
`StringSpan.append` while `spanIntrinsics` is on, and otherwise the plain
`eco.string.append` (H13). `withValueEqType` records the operands' type on an
`eco.value.eq` under `valueEqTypes`.

@docs operationResultMlirType, unboxOperands, unboxToType, boxFromType, generateOperationOps, withValueEqType

-}

import Compiler.GenerateMlir.ArraySpan as ArraySpan
import Compiler.GenerateMlir.CompareSpan as CompareSpan
import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Ops as Ops
import Compiler.GenerateMlir.ParserSpan as ParserSpan
import Compiler.GenerateMlir.StringSpan as StringSpan
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Kernel.Intrinsics exposing (CompareKind(..), Operation(..))
import Compiler.IR.Mono as Mono
import Dict
import Mlir.Mlir exposing (MlirAttr(..), MlirOp, MlirType(..))



-- ====== INTRINSIC TYPE INFO ======


{-| Returns the MLIR type of the value an operation produces.

Comparisons and equality give `i1`; `compare` gives a boxed `Order`. `ArrayGet`
gives the element type it carries, so an element stored unboxed is read
unboxed.

-}
operationResultMlirType : Operation a -> MlirType
operationResultMlirType operation =
    case operation of
        UnaryInt _ _ ->
            Types.ecoInt

        BinaryInt _ _ _ ->
            Types.ecoInt

        UnaryFloat _ _ ->
            Types.ecoFloat

        BinaryFloat _ _ _ ->
            Types.ecoFloat

        UnaryBool _ _ ->
            I1

        BinaryBool _ _ _ ->
            I1

        IntToFloat _ ->
            Types.ecoFloat

        FloatToInt _ _ ->
            Types.ecoInt

        IntComparison _ _ _ ->
            I1

        FloatComparison _ _ _ ->
            I1

        CharComparison _ _ _ ->
            I1

        FloatClassify _ _ ->
            I1

        CharToInt _ ->
            Types.ecoInt

        CharFromInt _ ->
            Types.ecoChar

        StringFromInt _ ->
            Types.ecoValue

        StringFromFloat _ ->
            Types.ecoValue

        ArrayGet { elementMlirType } _ _ ->
            elementMlirType

        ArraySet _ _ _ _ ->
            Types.ecoValue

        ArrayLength _ ->
            Types.ecoInt

        StringLength _ ->
            Types.ecoInt

        StringSlice _ _ _ ->
            Types.ecoValue

        StringReverse _ ->
            Types.ecoValue

        ParserIsAsciiCode _ _ _ ->
            I1

        ParserChompBase10 _ _ ->
            I64

        ParserConsumeBase _ _ _ ->
            Types.ecoValue

        ParserConsumeBase16 _ _ ->
            Types.ecoValue

        ParserIsSubString _ _ _ _ _ ->
            Types.ecoValue

        ArraySingleton _ _ ->
            Types.ecoValue

        ArrayPush _ _ _ ->
            Types.ecoValue

        ArraySlice _ _ _ _ ->
            Types.ecoValue

        ArrayAppendN _ _ _ _ ->
            Types.ecoValue

        AppendString _ _ ->
            Types.ecoValue

        AppendList _ _ _ ->
            Types.ecoValue

        CompareToOrder _ _ _ ->
            Types.ecoValue

        StringOrderCompare _ _ _ ->
            I1

        ValueEq _ _ _ ->
            I1

        StringEq _ _ _ ->
            I1

        BoolEq _ _ _ ->
            I1

        CompositeCompare { op } _ _ ->
            if op == "compare" then
                Types.ecoValue

            else
                I1

        StringAffix _ _ _ ->
            I1

        CharCase _ _ ->
            Types.ecoChar

        StringCase _ _ ->
            Types.ecoValue

        StringToInt _ ->
            Types.ecoValue

        StringCons _ _ ->
            Types.ecoValue


{-| Returns the MLIR type of the two operands of a `compare` of `kind`.
-}
compareOperandType : CompareKind -> MlirType
compareOperandType kind =
    case kind of
        CompareIntKind ->
            I64

        CompareFloatKind ->
            F64

        CompareCharKind ->
            Types.ecoChar

        CompareStringKind ->
            Types.ecoValue



-- ====== UNBOXING HELPERS ======


{-| Returns one `eco.unbox` that reads the boxed `var` as a value of
`targetType`, together with the fresh variable holding the result.
-}
unboxToType : Ctx.Context -> String -> MlirType -> ( List MlirOp, String, Ctx.Context )
unboxToType ctx var targetType =
    let
        ( unboxedVar, ctx1 ) =
            Ctx.freshVar ctx

        attrs =
            Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr Types.ecoValue ])

        ( ctx2, unboxOp ) =
            Ops.mlirOp ctx1 "eco.unbox"
                |> Ops.opBuilder.withOperands [ var ]
                |> Ops.opBuilder.withResults [ ( unboxedVar, targetType ) ]
                |> Ops.opBuilder.withAttrs attrs
                |> Ops.opBuilder.build
    in
    ( [ unboxOp ], unboxedVar, ctx2 )


{-| Returns the ops that box the primitive or `i1` value `var` of type
`fromType` as an `!eco.value`, with the boxed variable.
-}
boxFromType : Ctx.Context -> String -> MlirType -> ( List MlirOp, String, Ctx.Context )
boxFromType ctx var fromType =
    let
        ( boxedVar, ctx1 ) =
            Ctx.freshVar ctx

        attrs =
            Dict.singleton "_operand_types" (ArrayAttr Nothing [ TypeAttr fromType ])

        ( ctx2, boxOp ) =
            Ops.mlirOp ctx1 "eco.box"
                |> Ops.opBuilder.withOperands [ var ]
                |> Ops.opBuilder.withResults [ ( boxedVar, Types.ecoValue ) ]
                |> Ops.opBuilder.withAttrs attrs
                |> Ops.opBuilder.build
    in
    ( [ boxOp ], boxedVar, ctx2 )


{-| Returns the operation with each operand, a variable and its SSA type,
replaced by the variable to pass to the MLIR operation, with the operations
that prepare them, in operand order.

An operand whose type is `!eco.value` where the operation wants a primitive is
unboxed into a fresh variable; every other operand is passed as it is. Nothing
is boxed.

-}
unboxOperands : Ctx.Context -> Operation ( String, MlirType ) -> ( List MlirOp, Operation String, Ctx.Context )
unboxOperands ctx operation =
    case operation of
        UnaryInt r a ->
            unbox1 ctx (UnaryInt r) ( a, I64 )

        BinaryInt r a b ->
            unbox2 ctx (BinaryInt r) ( a, I64 ) ( b, I64 )

        UnaryFloat r a ->
            unbox1 ctx (UnaryFloat r) ( a, F64 )

        BinaryFloat r a b ->
            unbox2 ctx (BinaryFloat r) ( a, F64 ) ( b, F64 )

        UnaryBool r a ->
            unbox1 ctx (UnaryBool r) ( a, I1 )

        BinaryBool r a b ->
            unbox2 ctx (BinaryBool r) ( a, I1 ) ( b, I1 )

        IntToFloat a ->
            unbox1 ctx IntToFloat ( a, I64 )

        FloatToInt r a ->
            unbox1 ctx (FloatToInt r) ( a, F64 )

        IntComparison r a b ->
            unbox2 ctx (IntComparison r) ( a, I64 ) ( b, I64 )

        FloatComparison r a b ->
            unbox2 ctx (FloatComparison r) ( a, F64 ) ( b, F64 )

        CharComparison r a b ->
            unbox2 ctx (CharComparison r) ( a, Types.ecoChar ) ( b, Types.ecoChar )

        FloatClassify r a ->
            unbox1 ctx (FloatClassify r) ( a, F64 )

        CharToInt a ->
            unbox1 ctx CharToInt ( a, Types.ecoChar )

        CharFromInt a ->
            unbox1 ctx CharFromInt ( a, I64 )

        StringFromInt a ->
            unbox1 ctx StringFromInt ( a, I64 )

        StringFromFloat a ->
            unbox1 ctx StringFromFloat ( a, F64 )

        ArrayGet r index array ->
            unbox2 ctx (ArrayGet r) ( index, I64 ) ( array, Types.ecoValue )

        ArraySet r index value array ->
            unbox3 ctx (ArraySet r) ( index, I64 ) ( value, r.elementMlirType ) ( array, Types.ecoValue )

        ArrayLength array ->
            unbox1 ctx ArrayLength ( array, Types.ecoValue )

        StringLength string ->
            unbox1 ctx StringLength ( string, Types.ecoValue )

        StringSlice start end string ->
            unbox3 ctx StringSlice ( start, I64 ) ( end, I64 ) ( string, Types.ecoValue )

        StringReverse string ->
            unbox1 ctx StringReverse ( string, Types.ecoValue )

        ParserIsAsciiCode code offset str ->
            unbox3 ctx ParserIsAsciiCode ( code, I64 ) ( offset, I64 ) ( str, Types.ecoValue )

        ParserChompBase10 offset str ->
            unbox2 ctx ParserChompBase10 ( offset, I64 ) ( str, Types.ecoValue )

        ParserConsumeBase base offset str ->
            unbox3 ctx ParserConsumeBase ( base, I64 ) ( offset, I64 ) ( str, Types.ecoValue )

        ParserConsumeBase16 offset str ->
            unbox2 ctx ParserConsumeBase16 ( offset, I64 ) ( str, Types.ecoValue )

        ParserIsSubString target offset row col str ->
            unbox5 ctx ParserIsSubString ( target, Types.ecoValue ) ( offset, I64 ) ( row, I64 ) ( col, I64 ) ( str, Types.ecoValue )

        ArraySingleton r value ->
            unbox1 ctx (ArraySingleton r) ( value, r.elementMlirType )

        ArrayPush r value array ->
            unbox2 ctx (ArrayPush r) ( value, r.elementMlirType ) ( array, Types.ecoValue )

        ArraySlice r start end array ->
            unbox3 ctx (ArraySlice r) ( start, I64 ) ( end, I64 ) ( array, Types.ecoValue )

        ArrayAppendN r n dest source ->
            unbox3 ctx (ArrayAppendN r) ( n, I64 ) ( dest, Types.ecoValue ) ( source, Types.ecoValue )

        AppendString a b ->
            unbox2 ctx AppendString ( a, Types.ecoValue ) ( b, Types.ecoValue )

        AppendList r a b ->
            unbox2 ctx (AppendList r) ( a, Types.ecoValue ) ( b, Types.ecoValue )

        CompareToOrder r a b ->
            unbox2 ctx (CompareToOrder r) ( a, compareOperandType r.kind ) ( b, compareOperandType r.kind )

        StringOrderCompare r a b ->
            unbox2 ctx (StringOrderCompare r) ( a, Types.ecoValue ) ( b, Types.ecoValue )

        ValueEq r a b ->
            unbox2 ctx (ValueEq r) ( a, Types.ecoValue ) ( b, Types.ecoValue )

        StringEq r a b ->
            unbox2 ctx (StringEq r) ( a, Types.ecoValue ) ( b, Types.ecoValue )

        BoolEq r a b ->
            unbox2 ctx (BoolEq r) ( a, I1 ) ( b, I1 )

        CompositeCompare r a b ->
            unbox2 ctx (CompositeCompare r) ( a, Types.ecoValue ) ( b, Types.ecoValue )

        StringAffix r p str ->
            unbox2 ctx (StringAffix r) ( p, Types.ecoValue ) ( str, Types.ecoValue )

        CharCase r c ->
            unbox1 ctx (CharCase r) ( c, Types.ecoChar )

        StringCase r str ->
            unbox1 ctx (StringCase r) ( str, Types.ecoValue )

        StringToInt str ->
            unbox1 ctx StringToInt ( str, Types.ecoValue )

        StringCons c str ->
            unbox2 ctx StringCons ( c, Types.ecoChar ) ( str, Types.ecoValue )


{-| Returns the variable to pass for `operand` in a slot of type
`expectedType`: unboxed into a fresh variable when it is `!eco.value` and the
slot is a primitive, and as it is otherwise.
-}
unboxOperand : Ctx.Context -> ( ( String, MlirType ), MlirType ) -> ( List MlirOp, String, Ctx.Context )
unboxOperand ctx ( ( var, actualType ), expectedType ) =
    if Types.isEcoValueType actualType && not (Types.isEcoValueType expectedType) then
        unboxToType ctx var expectedType

    else
        ( [], var, ctx )


{-| `unboxOperands` for an operation of one operand, rebuilt with `make`.
-}
unbox1 : Ctx.Context -> (String -> b) -> ( ( String, MlirType ), MlirType ) -> ( List MlirOp, b, Ctx.Context )
unbox1 ctx make a =
    let
        ( opsA, varA, ctxA ) =
            unboxOperand ctx a
    in
    ( opsA, make varA, ctxA )


{-| `unboxOperands` for an operation of two operands, rebuilt with `make`.
-}
unbox2 : Ctx.Context -> (String -> String -> b) -> ( ( String, MlirType ), MlirType ) -> ( ( String, MlirType ), MlirType ) -> ( List MlirOp, b, Ctx.Context )
unbox2 ctx make a b =
    let
        ( opsA, varA, ctxA ) =
            unboxOperand ctx a

        ( opsB, varB, ctxB ) =
            unboxOperand ctxA b
    in
    ( opsA ++ opsB, make varA varB, ctxB )


{-| `unboxOperands` for an operation of three operands, rebuilt with `make`.
-}
unbox3 :
    Ctx.Context
    -> (String -> String -> String -> b)
    -> ( ( String, MlirType ), MlirType )
    -> ( ( String, MlirType ), MlirType )
    -> ( ( String, MlirType ), MlirType )
    -> ( List MlirOp, b, Ctx.Context )
unbox3 ctx make a b c =
    let
        ( opsA, varA, ctxA ) =
            unboxOperand ctx a

        ( opsB, varB, ctxB ) =
            unboxOperand ctxA b

        ( opsC, varC, ctxC ) =
            unboxOperand ctxB c
    in
    ( opsA ++ opsB ++ opsC, make varA varB varC, ctxC )


{-| `unboxOperands` for an operation of five operands, rebuilt with `make`.
-}
unbox5 :
    Ctx.Context
    -> (String -> String -> String -> String -> String -> b)
    -> ( ( String, MlirType ), MlirType )
    -> ( ( String, MlirType ), MlirType )
    -> ( ( String, MlirType ), MlirType )
    -> ( ( String, MlirType ), MlirType )
    -> ( ( String, MlirType ), MlirType )
    -> ( List MlirOp, b, Ctx.Context )
unbox5 ctx make a b c d e =
    let
        ( opsABC, partial, ctxC ) =
            unbox3 ctx (\va vb vc -> make va vb vc) a b c

        ( opsDE, result, ctxE ) =
            unbox2 ctxC (\vd ve -> partial vd ve) d e
    in
    ( opsABC ++ opsDE, result, ctxE )



-- ====== INTRINSIC OP GENERATION ======


{-| Returns the operations that compute an operation into `resultVar` from its
operands, which must already have the types the operation needs (see
`unboxOperands`).

Most operations are one MLIR operation. `StringOrderCompare` is three: an
`eco.string.cmp3` giving a signed Int, a zero constant, and the comparison
`op` between the two. `ValueEq` and `BoolEq` with `negate` set are the equality
into a fresh variable followed by `eco.bool.not`. Two Bools are compared with
`eco.bool.xor`, which is true when they differ, so `BoolEq` without `negate` is
the one that gets the `eco.bool.not`.

-}
generateOperationOps : Ctx.Context -> Operation String -> String -> ( Ctx.Context, List MlirOp )
generateOperationOps ctx operation resultVar =
    case operation of
        UnaryInt { op } a ->
            single (Ops.ecoUnaryOp ctx op resultVar ( a, I64 ) I64)

        BinaryInt { op } a b ->
            single (Ops.ecoBinaryOp ctx op resultVar ( a, I64 ) ( b, I64 ) I64)

        UnaryFloat { op } a ->
            single (Ops.ecoUnaryOp ctx op resultVar ( a, F64 ) F64)

        BinaryFloat { op } a b ->
            single (Ops.ecoBinaryOp ctx op resultVar ( a, F64 ) ( b, F64 ) F64)

        UnaryBool { op } a ->
            single (Ops.ecoUnaryOp ctx op resultVar ( a, I1 ) I1)

        BinaryBool { op } a b ->
            single (Ops.ecoBinaryOp ctx op resultVar ( a, I1 ) ( b, I1 ) I1)

        IntToFloat a ->
            single (Ops.ecoUnaryOp ctx "eco.int.toFloat" resultVar ( a, I64 ) F64)

        FloatToInt { op } a ->
            single (Ops.ecoUnaryOp ctx op resultVar ( a, F64 ) I64)

        IntComparison { op } a b ->
            single (Ops.ecoBinaryOp ctx op resultVar ( a, I64 ) ( b, I64 ) I1)

        FloatComparison { op } a b ->
            single (Ops.ecoBinaryOp ctx op resultVar ( a, F64 ) ( b, F64 ) I1)

        FloatClassify { op } a ->
            single (Ops.ecoUnaryOp ctx op resultVar ( a, F64 ) I1)

        ArrayGet { elementMlirType } index array ->
            ArraySpan.get ctx resultVar array index elementMlirType

        ArraySet { elementMlirType } index value array ->
            ArraySpan.set ctx resultVar array index value elementMlirType

        ArrayLength array ->
            ArraySpan.length ctx resultVar array

        CharComparison { op } a b ->
            single (Ops.ecoBinaryOp ctx op resultVar ( a, Types.ecoChar ) ( b, Types.ecoChar ) I1)

        CharToInt a ->
            single (Ops.ecoUnaryOp ctx "eco.char.toInt" resultVar ( a, Types.ecoChar ) Types.ecoInt)

        CharFromInt a ->
            single (Ops.ecoUnaryOp ctx "eco.char.fromInt" resultVar ( a, I64 ) Types.ecoChar)

        StringFromInt a ->
            single (Ops.ecoUnaryOp ctx "eco.string.from_int" resultVar ( a, I64 ) Types.ecoValue)

        StringLength string ->
            StringSpan.length ctx resultVar string

        StringSlice start end string ->
            StringSpan.sub ctx.ecoConfig.stringTinySliceLimit ctx resultVar start end string

        StringReverse string ->
            StringSpan.reverse ctx resultVar string

        ParserIsAsciiCode code offset str ->
            ParserSpan.isAsciiCode ctx resultVar code offset str

        ParserChompBase10 offset str ->
            ParserSpan.chompBase10 ctx resultVar offset str

        ParserConsumeBase base offset str ->
            ParserSpan.consumeBase ctx resultVar base offset str

        ParserConsumeBase16 offset str ->
            ParserSpan.consumeBase16 ctx resultVar offset str

        ParserIsSubString target offset row col str ->
            ParserSpan.isSubString ctx resultVar target offset row col str

        StringFromFloat a ->
            single (Ops.ecoUnaryOp ctx "eco.string.from_float" resultVar ( a, F64 ) Types.ecoValue)

        ArraySingleton { elementMlirType } value ->
            ArraySpan.singleton ctx resultVar value elementMlirType

        ArrayPush { elementMlirType } value array ->
            ArraySpan.push ctx resultVar value array elementMlirType

        ArraySlice { elementMlirType } start end array ->
            ArraySpan.slice ctx resultVar start end array elementMlirType

        ArrayAppendN { elementMlirType } n dest source ->
            ArraySpan.appendN ctx resultVar n dest source elementMlirType

        AppendString a b ->
            if ctx.ecoConfig.spanIntrinsics then
                StringSpan.append ctx resultVar a b

            else
                single (Ops.ecoBinaryOp ctx "eco.string.append" resultVar ( a, Types.ecoValue ) ( b, Types.ecoValue ) Types.ecoValue)

        AppendList { elemKind } a b ->
            -- With chunked lists the element kind lets the list template expand the append
            -- (plans/native-vs-js-gaps.md N1); without, it keeps its C++ lowering (plan 05 D8).
            let
                kindAttrs =
                    if ctx.ecoConfig.list.chunks then
                        [ ( "kind", IntAttr Nothing elemKind ) ]

                    else
                        []

                ( ctx1, op ) =
                    Ops.mlirOp ctx "eco.list.append"
                        |> Ops.opBuilder.withOperands [ a, b ]
                        |> Ops.opBuilder.withResults [ ( resultVar, Types.ecoValue ) ]
                        |> Ops.opBuilder.withAttrs
                            (Dict.fromList
                                (( "_operand_types", ArrayAttr Nothing [ TypeAttr Types.ecoValue, TypeAttr Types.ecoValue ] )
                                    :: kindAttrs
                                )
                            )
                        |> Ops.opBuilder.build
            in
            ( ctx1, [ op ] )

        CompareToOrder { kind } a b ->
            let
                opName =
                    case kind of
                        CompareIntKind ->
                            "eco.int.cmp_order"

                        CompareFloatKind ->
                            "eco.float.cmp_order"

                        CompareCharKind ->
                            "eco.char.cmp_order"

                        CompareStringKind ->
                            "eco.string.cmp_order"

                operandType =
                    compareOperandType kind
            in
            single (Ops.ecoBinaryOp ctx opName resultVar ( a, operandType ) ( b, operandType ) Types.ecoValue)

        StringOrderCompare { op } a b ->
            let
                ( signVar, ctx1 ) =
                    Ctx.freshVar ctx

                ( ctx2, cmp3Op ) =
                    Ops.ecoBinaryOp ctx1 "eco.string.cmp3" signVar ( a, Types.ecoValue ) ( b, Types.ecoValue ) Types.ecoInt

                ( zeroVar, ctx3 ) =
                    Ctx.freshVar ctx2

                ( ctx4, zeroOp ) =
                    Ops.arithConstantInt ctx3 zeroVar 0

                ( ctx5, testOp ) =
                    Ops.ecoBinaryOp ctx4 op resultVar ( signVar, Types.ecoInt ) ( zeroVar, Types.ecoInt ) I1
            in
            ( ctx5, [ cmp3Op, zeroOp, testOp ] )

        ValueEq { negate } a b ->
            emitEqMaybeNegated ctx "eco.value.eq" Types.ecoValue negate resultVar a b

        StringEq { negate } a b ->
            emitEqMaybeNegated ctx "eco.string.eq" Types.ecoValue negate resultVar a b

        BoolEq { negate } a b ->
            emitEqMaybeNegated ctx "eco.bool.xor" I1 (not negate) resultVar a b

        CompositeCompare { op, ty } a b ->
            CompareSpan.composite ctx resultVar op ty a b

        StringAffix { suffix } p str ->
            StringSpan.affix suffix ctx resultVar p str

        CharCase { upper } c ->
            StringSpan.charCase upper ctx resultVar c

        StringCase { upper } str ->
            StringSpan.stringCase upper ctx resultVar str

        StringToInt str ->
            StringSpan.toInt ctx resultVar str

        StringCons c str ->
            StringSpan.cons ctx resultVar c str


{-| Wraps the one operation of a single-operation intrinsic as a list.
-}
single : ( Ctx.Context, MlirOp ) -> ( Ctx.Context, List MlirOp )
single =
    Tuple.mapSecond List.singleton


{-| Returns the two-operand operation `opName` on `lhs` and `rhs` into
`resultVar`, or, when `negate` is set, that operation into a fresh variable
followed by an `eco.bool.not` into `resultVar`. Either way `resultVar` holds
the final value.
-}
emitEqMaybeNegated : Ctx.Context -> String -> MlirType -> Bool -> String -> String -> String -> ( Ctx.Context, List MlirOp )
emitEqMaybeNegated ctx opName operandTy negate resultVar lhs rhs =
    if negate then
        let
            ( tmp, ctx1 ) =
                Ctx.freshVar ctx

            ( ctx2, eqOp ) =
                Ops.ecoBinaryOp ctx1 opName tmp ( lhs, operandTy ) ( rhs, operandTy ) I1

            ( ctx3, notOp ) =
                Ops.ecoUnaryOp ctx2 "eco.bool.not" resultVar ( tmp, I1 ) I1
        in
        ( ctx3, [ eqOp, notOp ] )

    else
        Ops.ecoBinaryOp ctx opName resultVar ( lhs, operandTy ) ( rhs, operandTy ) I1
            |> single


{-| `ops` with a `type_id` attribute on each `eco.value.eq` among them, the
type table id of `operandType`, the Mono type both operands of the equality
have, when the `valueEqTypes` switch is on (plans/jvm-phase5-05, H14); `ops`
and `ctx` unchanged when it is off, so nothing is registered in the type table.
With `names.typeDescs` on the attribute is `type`, the symbol of the type's
descriptor, instead (CGEN\_109, JVM\_EQ\_002).
-}
withValueEqType : Mono.MonoType -> Ctx.Context -> List MlirOp -> ( Ctx.Context, List MlirOp )
withValueEqType operandType ctx ops =
    if ctx.ecoConfig.valueEqTypes then
        let
            ( typeId, ctx1 ) =
                Ctx.getOrCreateTypeIdForMonoType operandType ctx

            tag op =
                if op.name == "eco.value.eq" then
                    if Ctx.typeDescsOn ctx1 then
                        { op | attrs = Dict.insert "type" (Ctx.typeIdAttr ctx1 typeId) op.attrs }

                    else
                        { op | attrs = Dict.insert "type_id" (IntAttr Nothing typeId) op.attrs }

                else
                    op
        in
        ( ctx1, List.map tag ops )

    else
        ( ctx, ops )
