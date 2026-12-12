module Compiler.GenerateMlir.CompareSpan exposing (composite)

{-| `compare`, `<`, `<=`, `>` and `>=` on two tuples or two lists of comparable
values, inline (plans/eco-span-06-eta-expand.md, extension E1), instead of a
call to the `Utils` kernel, which walks both values by their run-time tags.

The two values are compared to an i64 whose sign is their order, part by part
as elm-kernel-cpp's `Utils.cpp` compares them: Ints as signed numbers, Floats in
Float's total order (CGEN_086: NaN equals NaN and is above every number, -0
equals +0), Chars by code point, Strings by `eco.string.cmp3` (whose sign is
not clamped to -1, 0 or 1), tuples field by field, and lists element by element,
a list that is a proper prefix of the other being below it. A part is compared
only when every part before it was equal.

A field or element is read at the ABI type of its static type
(REP_BOUNDARY_003), so the type must have no type variable
(`Compiler.IR.Kernel.Intrinsics.compositeComparable`).

@docs composite

-}

import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Ops as Ops
import Compiler.GenerateMlir.SpanEmit as E exposing (Emit)
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Mono as Mono
import Hash
import Mlir.Mlir exposing (MlirAttr(..), MlirOp, MlirType(..))



-- ====== THE OPERATION ======


{-| `op a b` on two values of type `ty`, into `resultVar`: for `"compare"` an
`Order` (`eco.int.cmp_order` of the sign against 0, which
`EcoCompareCaseRewrite` turns back into tests of the sign when a `case`
consumes it), and for `"lt"`, `"le"`, `"gt"` and `"ge"` a Bool, the sign tested
against 0.
-}
composite : Ctx.Context -> String -> String -> Mono.MonoType -> String -> String -> ( Ctx.Context, List MlirOp )
composite ctx resultVar op ty a b =
    let
        ( s, e1 ) =
            sign ty a b (E.begin ctx)

        ( zero, e2 ) =
            E.constI64 0 e1
    in
    (if op == "compare" then
        E.op "eco.int.cmp_order" [ ( s, I64 ), ( zero, I64 ) ] [ ( resultVar, Types.ecoValue ) ] [] e2

     else
        E.op ("eco.int." ++ op) [ ( s, I64 ), ( zero, I64 ) ] [ ( resultVar, I1 ) ] [] e2
    )
        |> E.done



-- ====== THE SIGN ======


{-| An i64 that is negative, zero or positive as `a` is below, equal to or
above `b`, two values of type `ty` at its ABI type.
-}
sign : Mono.MonoType -> String -> String -> Emit -> ( String, Emit )
sign ty a b e =
    case ty of
        Mono.MInt ->
            orderSign I64 4 2 a b e

        Mono.MChar ->
            orderSign Types.ecoChar 8 6 a b e

        Mono.MFloat ->
            floatSign a b e

        Mono.MString ->
            E.op1 "eco.string.cmp3" [ ( a, Types.ecoValue ), ( b, Types.ecoValue ) ] I64 [] e

        Mono.MTuple shape ->
            let
                parts =
                    List.map Hash.value (Mono.tupleToList shape)
            in
            fieldsSign (List.map Types.slotKindOf parts) 0 parts a b e

        Mono.MList elt ->
            listSign (Hash.value elt) a b e

        _ ->
            -- Not reached: `compositeComparable` admits no other type.
            E.constI64 0 e


{-| `zext(a > b) - zext(a < b)` for two integers of type `ty`, with the
`arith.cmpi` predicates `gt` and `lt` (signed for Int, unsigned for Char).
-}
orderSign : MlirType -> Int -> Int -> String -> String -> Emit -> ( String, Emit )
orderSign ty gtPred ltPred a b e0 =
    let
        ( gt, e1 ) =
            cmpI ty gtPred a b e0

        ( lt, e2 ) =
            cmpI ty ltPred a b e1
    in
    difference gt lt e2


{-| The sign of two Floats in Float's total order, as `eco.float.cmp_order`
lowers it: below is `a < b` or `b` NaN and `a` not; above is `a > b` or `a` NaN
and `b` not.
-}
floatSign : String -> String -> Emit -> ( String, Emit )
floatSign a b e0 =
    let
        ( aNaN, e1 ) =
            cmpF 14 a a e0

        ( bNaN, e2 ) =
            cmpF 14 b b e1

        ( aNum, e3 ) =
            cmpF 7 a a e2

        ( bNum, e4 ) =
            cmpF 7 b b e3

        ( olt, e5 ) =
            cmpF 4 a b e4

        ( ogt, e6 ) =
            cmpF 2 a b e5

        ( ltNaN, e7 ) =
            E.arith "arith.andi" bNaN aNum I1 e6

        ( gtNaN, e8 ) =
            E.arith "arith.andi" aNaN bNum I1 e7

        ( lt, e9 ) =
            E.arith "arith.ori" olt ltNaN I1 e8

        ( gt, e10 ) =
            E.arith "arith.ori" ogt gtNaN I1 e9
    in
    difference gt lt e10


{-| The sign of two tuples whose slot kinds are `kinds` (one per field), from
field `index` on, whose types are `parts`: the first non-zero sign of a field,
each compared only when the ones before it were equal.
-}
fieldsSign : List Int -> Int -> List Mono.MonoType -> String -> String -> Emit -> ( String, Emit )
fieldsSign kinds index parts a b e0 =
    case parts of
        [] ->
            E.constI64 0 e0

        part :: rest ->
            let
                ( fa, e1 ) =
                    project kinds index part a e0

                ( fb, e2 ) =
                    project kinds index part b e1

                ( s, e3 ) =
                    sign part fa fb e2
            in
            if List.isEmpty rest then
                ( s, e3 )

            else
                let
                    ( zero, e4 ) =
                        E.constI64 0 e3

                    ( differs, e5 ) =
                        E.cmpI 1 s zero e4
                in
                E.ifThenElse differs
                    I64
                    (\e -> ( s, e ))
                    (fieldsSign kinds (index + 1) rest a b)
                    e5


{-| Field `index` of the heap tuple `t` whose slot kinds are `kinds` (two or
three), at the ABI type of its type `part`; `kinds` is the projection's
`layout` when the `projectionLayouts` switch is on (JVM\_CGEN\_009).
-}
project : List Int -> Int -> Mono.MonoType -> String -> Emit -> ( String, Emit )
project kinds index part t e =
    E.op1
        (if List.length kinds == 2 then
            "eco.project.tuple2"

         else
            "eco.project.tuple3"
        )
        [ ( t, Types.ecoValue ) ]
        (Types.monoTypeToAbi part)
        (( "field", IntAttr Nothing index ) :: Ops.layoutAttrs e.ctx kinds)
        e


{-| The sign of two lists of `elt`: a loop over both while the sign so far is 0
and both are cons cells, comparing the heads; then that sign when it is not 0,
and otherwise `isCons x - isCons y` for what is left of each (a proper prefix
is below). Reading a tail may allocate (a chunk view's successor, HEAP_037).
-}
listSign : Mono.MonoType -> String -> String -> Emit -> ( String, Emit )
listSign elt a b e0 =
    let
        ( zero, e1 ) =
            E.constI64 0 e0

        ( outs, e2 ) =
            E.whileLoop
                [ ( a, Types.ecoValue ), ( b, Types.ecoValue ), ( zero, I64 ) ]
                (\args ec0 ->
                    case args of
                        [ x, y, s ] ->
                            let
                                ( z, ec1 ) =
                                    E.constI64 0 ec0

                                ( equal, ec2 ) =
                                    E.cmpI 0 s z ec1

                                ( cx, ec3 ) =
                                    isCons x ec2

                                ( cy, ec4 ) =
                                    isCons y ec3

                                ( both, ec5 ) =
                                    E.arith "arith.andi" cx cy I1 ec4
                            in
                            E.arith "arith.andi" equal both I1 ec5

                        _ ->
                            E.op1 "arith.constant" [] I1 [ ( "value", IntAttr (Just I1) 0 ) ] ec0
                )
                (\args ec0 ->
                    case args of
                        [ x, y, _ ] ->
                            let
                                headTy =
                                    Types.monoTypeToAbi elt

                                ( hx, ec1 ) =
                                    E.op1 "eco.project.list_head" [ ( x, Types.ecoValue ) ] headTy [] ec0

                                ( hy, ec2 ) =
                                    E.op1 "eco.project.list_head" [ ( y, Types.ecoValue ) ] headTy [] ec1

                                ( s, ec3 ) =
                                    sign elt hx hy ec2

                                ( tx, ec4 ) =
                                    E.op1 "eco.project.list_tail" [ ( x, Types.ecoValue ) ] Types.ecoValue [] ec3

                                ( ty, ec5 ) =
                                    E.op1 "eco.project.list_tail" [ ( y, Types.ecoValue ) ] Types.ecoValue [] ec4
                            in
                            ( [ tx, ty, s ], ec5 )

                        _ ->
                            ( args, ec0 )
                )
                e1
    in
    case outs of
        [ x, y, s ] ->
            let
                ( z, e3 ) =
                    E.constI64 0 e2

                ( differs, e4 ) =
                    E.cmpI 1 s z e3

                ( cx, e5 ) =
                    isCons x e4

                ( cy, e6 ) =
                    isCons y e5

                ( rest, e7 ) =
                    difference cx cy e6
            in
            E.select differs s rest I64 e7

        _ ->
            ( zero, e2 )



-- ====== PIECES ======


{-| `zext(gt) - zext(lt)` of two Bools, as an i64.
-}
difference : String -> String -> Emit -> ( String, Emit )
difference gt lt e0 =
    let
        ( g, e1 ) =
            E.op1 "arith.extui" [ ( gt, I1 ) ] I64 [] e0

        ( l, e2 ) =
            E.op1 "arith.extui" [ ( lt, I1 ) ] I64 [] e1
    in
    E.arith "arith.subi" g l I64 e2


{-| Whether the list `l` is a cons cell: its `eco.get_tag` is 1, as
`Compiler.GenerateMlir.Patterns` tests it (a chunk view reports 1 too).
-}
isCons : String -> Emit -> ( String, Emit )
isCons l e0 =
    let
        ( tag, e1 ) =
            E.op1 "eco.get_tag" [ ( l, Types.ecoValue ) ] I32 [] e0

        ( one, e2 ) =
            E.constI32 1 e1
    in
    cmpI I32 0 tag one e2


{-| `arith.cmpi` of two integers of type `ty` by the predicate number `pred`
(0 eq, 1 ne, 2 slt, 4 sgt, 6 ult, 8 ugt).
-}
cmpI : MlirType -> Int -> String -> String -> Emit -> ( String, Emit )
cmpI ty pred a b =
    E.op1 "arith.cmpi" [ ( a, ty ), ( b, ty ) ] I1 [ ( "predicate", IntAttr (Just I64) pred ) ]


{-| `arith.cmpf` of two Floats by the predicate number `pred` (2 ogt, 4 olt,
7 ord, 14 uno).
-}
cmpF : Int -> String -> String -> Emit -> ( String, Emit )
cmpF pred a b =
    E.op1 "arith.cmpf" [ ( a, F64 ), ( b, F64 ) ] I1 [ ( "predicate", IntAttr (Just I64) pred ) ]
