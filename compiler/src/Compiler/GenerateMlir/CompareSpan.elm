module Compiler.GenerateMlir.CompareSpan exposing (composite)

{-| The `Utils` kernel compares values of many types, so it has to find out as it goes
what it is comparing. Where two tuples or two lists have a known type, the
comparison can be emitted inline instead, and this module does that for `compare`,
`<`, `<=`, `>` and `>=`.

It works by computing the _sign_ of the two values: an `i64` that is negative,
zero or positive as the first is below, equal to or above the second. Its
magnitude means nothing. Ints are compared as signed numbers and Chars by code
point. Floats are in a total order in which NaN equals NaN and is above every
number, and -0 equals 0. Strings are compared by `eco.string.cmp3`. Tuples are compared
field by field and lists element by element, up to the first part that differs,
and a list that is a proper prefix of another is below it.

A field or element is read at the ABI type of its static type, so the type must
have no type variable. `Compiler.IR.Kernel.Intrinsics` decides which types are
admitted.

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


{-| Emits the comparison `op` of `a` and `b`, two values of type `ty`, with its result
in `resultVar`. For `"compare"` the result is an `Order`, and for `"lt"`, `"le"`,
`"gt"` and `"ge"` it is an `i1`.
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


{-| Emits the sign of `a` and `b`, two values of type `ty` held at its ABI type.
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
            -- `compositeComparable` admits no other type.
            E.constI64 0 e


{-| Emits the sign of two integers of type `ty`, given the `arith.cmpi` predicate
numbers for greater and less than. They are signed for an Int and unsigned for a
Char.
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


{-| Emits the sign of two Floats. `a` is below `b` when `a < b`, or when only `b` is
NaN, and above it when `a > b`, or when only `a` is NaN.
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


{-| Emits the sign of two tuples from field `index` on. `kinds` has the slot kinds of
all the fields and `parts` the types of those still to compare. Later fields are
read and compared only when this one is equal.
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


{-| Emits the read of field `index` of the heap tuple `t`, at the ABI type of its type
`part`. `kinds` has the slot kinds of the tuple's two or three fields. They choose
the op, and are written on it as its layout where `Ops.layoutAttrs` gives one.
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


{-| Emits the sign of two lists with elements of type `elt`. A loop compares the heads
while both lists have one and they are equal. The sign is that of the heads that
differ, or else of what is left: a list with elements left is above one without.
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


{-| Emits `gt - lt`, two `i1`s taken as 0 or 1, as an `i64`.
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


{-| Emits the test whether the list `l` has an element, which is whether its
`eco.get_tag` is 1.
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


{-| Emits an `arith.cmpi` of two integers of type `ty`. `pred` is the number
`arith.cmpi` gives the predicate: 0 eq, 1 ne, 2 slt, 4 sgt, 6 ult, 8 ugt.
-}
cmpI : MlirType -> Int -> String -> String -> Emit -> ( String, Emit )
cmpI ty pred a b =
    E.op1 "arith.cmpi" [ ( a, ty ), ( b, ty ) ] I1 [ ( "predicate", IntAttr (Just I64) pred ) ]


{-| Emits an `arith.cmpf` of two Floats. `pred` is the number `arith.cmpf` gives the
predicate: 2 ogt, 4 olt, 7 ord (neither is NaN), 14 uno (at least one is NaN).
-}
cmpF : Int -> String -> String -> Emit -> ( String, Emit )
cmpF pred a b =
    E.op1 "arith.cmpf" [ ( a, F64 ), ( b, F64 ) ] I1 [ ( "predicate", IntAttr (Just I64) pred ) ]
