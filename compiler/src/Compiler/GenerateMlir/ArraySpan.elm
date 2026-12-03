module Compiler.GenerateMlir.ArraySpan exposing (get, length, singleton, set, push, slice, appendN)

{-| The JsArray element intrinsics as sequences of `eco.span` ops over the
array family (design_docs/span-fusion.md §3.3a; plans/eco-span-03-jsarray.md,
follow-up 2, Step C). Each function emits the ops for one intrinsic, binding
its result to the given variable, and returns them in order with the context
after them.

An array that a function reads is published, so its `eco.span.cursor`,
`eco.span.length` and `eco.span.load` carry `published` and have no memory
effect, as `eco.array.get` and `eco.array.length` were `Pure`. An array that a
function builds comes from `eco.span.alloc`, which makes it a builder of the
cursor's element kind, and is published by `eco.span.finish`, which sets its
length to the cursor's end. No op between the two runs a GC.

The element type decides the cursor, `!eco.span.cursor<array, int>` for an
Int, and so the new array's kind (HEAP_046): the callers emit these only for
a known element type (`Compiler.IR.Kernel.Intrinsics.knownElementAbi`).

@docs get, length, singleton, set, push, slice, appendN

-}

import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Ops as Ops
import Compiler.GenerateMlir.Types as Types
import Dict
import Mlir.Mlir exposing (MlirAttr(..), MlirOp, MlirType(..))



-- ====== THE INTRINSICS ======


{-| `unsafeGet`: element `index` (i64) of `array`, of type `elementType`.
-}
get : Ctx.Context -> String -> String -> String -> MlirType -> ( Ctx.Context, List MlirOp )
get ctx resultVar array index elementType =
    let
        cursorTy =
            cursorType elementType

        ( c, e1 ) =
            cursorOver array cursorTy (begin ctx)
    in
    e1
        |> op "eco.span.load"
            [ ( array, Types.ecoValue ), ( c, cursorTy ), ( index, I64 ) ]
            [ ( resultVar, elementType ) ]
            [ ( "published", UnitAttr ) ]
        |> done


{-| `length`: the length of `array` as an i64.
-}
length : Ctx.Context -> String -> String -> ( Ctx.Context, List MlirOp )
length ctx resultVar array =
    begin ctx
        |> op "eco.span.length"
            [ ( array, Types.ecoValue ) ]
            [ ( resultVar, I64 ) ]
            [ ( "family", arrayFamily ), ( "published", UnitAttr ) ]
        |> done


{-| `singleton`: a new array holding `value`, of type `elementType`.
-}
singleton : Ctx.Context -> String -> String -> MlirType -> ( Ctx.Context, List MlirOp )
singleton ctx resultVar value elementType =
    let
        cursorTy =
            cursorType elementType

        ( one, e1 ) =
            constI32 1 (begin ctx)

        ( c0, e2 ) =
            alloc resultVar one cursorTy e1

        ( c1, e3 ) =
            write resultVar c0 value elementType cursorTy e2
    in
    e3
        |> spanFinish resultVar c1 cursorTy
        |> done


{-| `unsafeSet`: a copy of `array` with element `index` (i64) replaced by
`value`. The copy is one `eco.span.copy` of every element, then an
`eco.span.store` at the index. For a boxed array the store sets the builder's
length to `index + 1` (SPAN_005); `eco.span.finish` sets it back to the whole
length, and nothing between them can collect.
-}
set : Ctx.Context -> String -> String -> String -> String -> MlirType -> ( Ctx.Context, List MlirOp )
set ctx resultVar array index value elementType =
    let
        cursorTy =
            cursorType elementType

        ( n, e1 ) =
            lengthOf array (begin ctx)

        ( n32, e2 ) =
            truncI32 n e1

        ( d0, e3 ) =
            alloc resultVar n32 cursorTy e2

        ( s0, e4 ) =
            cursorOver array cursorTy e3

        ( d1, e5 ) =
            copy resultVar d0 array s0 n cursorTy e4
    in
    e5
        |> op "eco.span.store"
            [ ( resultVar, Types.ecoValue ), ( d0, cursorTy ), ( index, I64 ), ( value, elementType ) ]
            []
            []
        |> spanFinish resultVar d1 cursorTy
        |> done


{-| `push`: a copy of `array` with `value` added at the end.
-}
push : Ctx.Context -> String -> String -> String -> MlirType -> ( Ctx.Context, List MlirOp )
push ctx resultVar value array elementType =
    let
        cursorTy =
            cursorType elementType

        ( n, e1 ) =
            lengthOf array (begin ctx)

        ( one, e2 ) =
            constI64 1 e1

        ( n1, e3 ) =
            arith "arith.addi" n one I64 e2

        ( n32, e4 ) =
            truncI32 n1 e3

        ( d0, e5 ) =
            alloc resultVar n32 cursorTy e4

        ( s0, e6 ) =
            cursorOver array cursorTy e5

        ( d1, e7 ) =
            copy resultVar d0 array s0 n cursorTy e6

        ( d2, e8 ) =
            write resultVar d1 value elementType cursorTy e7
    in
    e8
        |> spanFinish resultVar d2 cursorTy
        |> done


{-| `slice`: the elements of `array` from `start` up to `end` (i64), each
normalised as the kernel does (`elm_array_slice`, JavaScript's semantics): a
negative one counts from the end, `end` is at most the length, and an empty
range gives an empty array. With `s = max(start', 0)` and `e = min(end',
length)`, the slice is the `max(e - s, 0)` elements at `min(s, length)`, one
`eco.span.extract` after an `eco.span.advance`.
-}
slice : Ctx.Context -> String -> String -> String -> String -> MlirType -> ( Ctx.Context, List MlirOp )
slice ctx resultVar start end array elementType =
    let
        cursorTy =
            cursorType elementType

        ( len, e1 ) =
            lengthOf array (begin ctx)

        ( zero, e2 ) =
            constI64 0 e1

        ( s1, e3 ) =
            fromEnd start len zero e2

        ( en1, e4 ) =
            fromEnd end len zero e3

        ( s2, e5 ) =
            arith "arith.maxsi" s1 zero I64 e4

        ( en2, e6 ) =
            arith "arith.minsi" en1 len I64 e5

        ( diff, e7 ) =
            arith "arith.subi" en2 s2 I64 e6

        ( count, e8 ) =
            arith "arith.maxsi" diff zero I64 e7

        ( pos, e9 ) =
            arith "arith.minsi" s2 len I64 e8

        ( c0, e10 ) =
            cursorOver array cursorTy e9

        ( c1, e11 ) =
            advance c0 pos cursorTy e10

        ( rest, e12 ) =
            fresh e11
    in
    e12
        |> op "eco.span.extract"
            [ ( array, Types.ecoValue ), ( c1, cursorTy ), ( count, I64 ) ]
            [ ( resultVar, Types.ecoValue ), ( rest, cursorTy ) ]
            []
        |> done


{-| `appendN`: `dest` followed by as many of the first elements of `source` as
bring the length up to `n`, and none when `dest` is already that long. As the
kernel (`elm_array_append_n`) does, `n` is taken as an unsigned 32-bit count.
One `eco.span.copy` of `dest` and one of the elements of `source`.
-}
appendN : Ctx.Context -> String -> String -> String -> String -> MlirType -> ( Ctx.Context, List MlirOp )
appendN ctx resultVar n dest source elementType =
    let
        cursorTy =
            cursorType elementType

        ( destLen, e1 ) =
            lengthOf dest (begin ctx)

        ( srcLen, e2 ) =
            lengthOf source e1

        ( mask, e3 ) =
            constI64 4294967295 e2

        ( cap, e4 ) =
            arith "arith.andi" n mask I64 e3

        ( room, e5 ) =
            arith "arith.subi" cap destLen I64 e4

        ( zero, e6 ) =
            constI64 0 e5

        ( avail, e7 ) =
            arith "arith.maxsi" room zero I64 e6

        ( toCopy, e8 ) =
            arith "arith.minsi" avail srcLen I64 e7

        ( total, e9 ) =
            arith "arith.addi" destLen toCopy I64 e8

        ( total32, e10 ) =
            truncI32 total e9

        ( d0, e11 ) =
            alloc resultVar total32 cursorTy e10

        ( dc, e12 ) =
            cursorOver dest cursorTy e11

        ( d1, e13 ) =
            copy resultVar d0 dest dc destLen cursorTy e12

        ( sc, e14 ) =
            cursorOver source cursorTy e13

        ( d2, e15 ) =
            copy resultVar d1 source sc toCopy cursorTy e14
    in
    e15
        |> spanFinish resultVar d2 cursorTy
        |> done



-- ====== SPAN OPS ======


{-| The type of a cursor over an array of elements of ABI type `elementType`.
-}
cursorType : MlirType -> MlirType
cursorType elementType =
    let
        elem =
            if elementType == Types.ecoInt then
                "int"

            else if elementType == Types.ecoFloat then
                "float"

            else if elementType == Types.ecoChar then
                "char"

            else
                "boxed"
    in
    NamedStruct ("eco.span.cursor<array, " ++ elem ++ ">")


{-| The `family` attribute of `eco.span.length`: the `i32` 2, `array`.
-}
arrayFamily : MlirAttr
arrayFamily =
    IntAttr (Just I32) 2


cursorOver : String -> MlirType -> Emit -> ( String, Emit )
cursorOver array cursorTy =
    op1 "eco.span.cursor" [ ( array, Types.ecoValue ) ] cursorTy [ ( "published", UnitAttr ) ]


lengthOf : String -> Emit -> ( String, Emit )
lengthOf array =
    op1 "eco.span.length" [ ( array, Types.ecoValue ) ] I64 [ ( "family", arrayFamily ), ( "published", UnitAttr ) ]


{-| An `eco.span.alloc` of `size` (i32) elements binding the new array to
`buffer`; returns its cursor.
-}
alloc : String -> String -> MlirType -> Emit -> ( String, Emit )
alloc buffer size cursorTy e0 =
    let
        ( c, e1 ) =
            fresh e0
    in
    ( c, op "eco.span.alloc" [ ( size, I32 ) ] [ ( buffer, Types.ecoValue ), ( c, cursorTy ) ] [] e1 )


write : String -> String -> String -> MlirType -> MlirType -> Emit -> ( String, Emit )
write buffer cursor value elementType cursorTy =
    op1 "eco.span.write" [ ( buffer, Types.ecoValue ), ( cursor, cursorTy ), ( value, elementType ) ] cursorTy []


advance : String -> String -> MlirType -> Emit -> ( String, Emit )
advance cursor count cursorTy =
    op1 "eco.span.advance" [ ( cursor, cursorTy ), ( count, I64 ) ] cursorTy []


{-| An `eco.span.copy` of `count` (i64) elements from `src` at `srcCursor` to
`dst` at `dstCursor`; returns the destination cursor after them.
-}
copy : String -> String -> String -> String -> String -> MlirType -> Emit -> ( String, Emit )
copy dst dstCursor src srcCursor count cursorTy e0 =
    let
        ( d, e1 ) =
            fresh e0

        ( s, e2 ) =
            fresh e1
    in
    ( d
    , op "eco.span.copy"
        [ ( dst, Types.ecoValue ), ( dstCursor, cursorTy ), ( src, Types.ecoValue ), ( srcCursor, cursorTy ), ( count, I64 ) ]
        [ ( d, cursorTy ), ( s, cursorTy ) ]
        []
        e2
    )


spanFinish : String -> String -> MlirType -> Emit -> Emit
spanFinish buffer cursor cursorTy =
    op "eco.span.finish" [ ( buffer, Types.ecoValue ), ( cursor, cursorTy ) ] [] []



-- ====== ARITHMETIC ======


constI64 : Int -> Emit -> ( String, Emit )
constI64 value e0 =
    let
        ( v, e1 ) =
            fresh e0

        ( c, o ) =
            Ops.arithConstantInt e1.ctx v value
    in
    ( v, { ctx = c, ops = o :: e1.ops } )


constI32 : Int -> Emit -> ( String, Emit )
constI32 value e0 =
    let
        ( v, e1 ) =
            fresh e0

        ( c, o ) =
            Ops.arithConstantInt32 e1.ctx v value
    in
    ( v, { ctx = c, ops = o :: e1.ops } )


arith : String -> String -> String -> MlirType -> Emit -> ( String, Emit )
arith name a b ty =
    op1 name [ ( a, ty ), ( b, ty ) ] ty []


truncI32 : String -> Emit -> ( String, Emit )
truncI32 a =
    op1 "arith.trunci" [ ( a, I64 ) ] I32 []


{-| `x + len` when `x` is negative, else `x` (a JavaScript index from the end).
-}
fromEnd : String -> String -> String -> Emit -> ( String, Emit )
fromEnd x len zero e0 =
    let
        ( neg, e1 ) =
            fresh e0

        e2 =
            op "arith.cmpi"
                [ ( x, I64 ), ( zero, I64 ) ]
                [ ( neg, I1 ) ]
                [ ( "predicate", IntAttr (Just I64) 2 ) ]
                e1

        ( shifted, e3 ) =
            arith "arith.addi" x len I64 e2
    in
    op1 "arith.select" [ ( neg, I1 ), ( shifted, I64 ), ( x, I64 ) ] I64 [] e3



-- ====== EMISSION ======


{-| The context and the ops emitted so far, latest first.
-}
type alias Emit =
    { ctx : Ctx.Context
    , ops : List MlirOp
    }


begin : Ctx.Context -> Emit
begin ctx =
    { ctx = ctx, ops = [] }


done : Emit -> ( Ctx.Context, List MlirOp )
done e =
    ( e.ctx, List.reverse e.ops )


fresh : Emit -> ( String, Emit )
fresh e =
    let
        ( v, c ) =
            Ctx.freshVar e.ctx
    in
    ( v, { e | ctx = c } )


{-| Emits the op `name` with `operands`, `results` and `attrs`, and the
`_operand_types` attribute the printer needs.
-}
op : String -> List ( String, MlirType ) -> List ( String, MlirType ) -> List ( String, MlirAttr ) -> Emit -> Emit
op name operands results attrs e =
    let
        ( c, o ) =
            Ops.mlirOp e.ctx name
                |> Ops.opBuilder.withOperands (List.map Tuple.first operands)
                |> Ops.opBuilder.withResults results
                |> Ops.opBuilder.withAttrs
                    (Dict.fromList
                        (( "_operand_types", ArrayAttr Nothing (List.map (Tuple.second >> TypeAttr) operands) ) :: attrs)
                    )
                |> Ops.opBuilder.build
    in
    { ctx = c, ops = o :: e.ops }


{-| `op` with one result, a fresh variable of type `ty`, which it returns.
-}
op1 : String -> List ( String, MlirType ) -> MlirType -> List ( String, MlirAttr ) -> Emit -> ( String, Emit )
op1 name operands ty attrs e0 =
    let
        ( v, e1 ) =
            fresh e0
    in
    ( v, op name operands [ ( v, ty ) ] attrs e1 )
