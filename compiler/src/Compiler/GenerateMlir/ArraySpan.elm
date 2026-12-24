module Compiler.GenerateMlir.ArraySpan exposing (get, length, singleton, set, push, slice, appendN)

{-| Reading or copying a `JsArray` through its kernel costs a call, although compiled
code that knows the element type can do much of the work itself. This module emits seven
of the `JsArray` kernel functions with ops of the `eco.span` family instead.

Each exposed function emits the ops for one kernel function, binds the result to
`resultVar`, and returns the ops in order with the context after them.

A _cursor_ is a position in an array with the end it may go up to, and its type
names how the elements are held: `int`, `float`, `char` or `boxed`. So these
functions, `length` apart, need the ABI type of the element, `elementType`.
`Compiler.IR.Kernel.Intrinsics` decides when it is known.

An array that is only read is _published_: it is finished and does not change, so
ops marked `published` have no memory effect. A new array starts as a _builder_,
made by `eco.span.alloc`, and is published by `eco.span.finish`, which sets its
length to the cursor's end, the size it was allocated with. `slice` makes its array
with one `eco.span.extract` instead.

@docs get, length, singleton, set, push, slice, appendN

-}

import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.SpanEmit exposing (Emit, arith, begin, constI32, constI64, done, fresh, fromEnd, op, op1, truncI32)
import Compiler.GenerateMlir.Types as Types
import Mlir.Mlir exposing (MlirAttr(..), MlirOp, MlirType(..))



-- ====== THE INTRINSICS ======


{-| Emits `unsafeGet`: the element of `array` at `index`, an `i64`. Nothing checks
that the index is inside the array.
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


{-| Emits `length`: the length of `array`, as an `i64`.
-}
length : Ctx.Context -> String -> String -> ( Ctx.Context, List MlirOp )
length ctx resultVar array =
    begin ctx
        |> op "eco.span.length"
            [ ( array, Types.ecoValue ) ]
            [ ( resultVar, I64 ) ]
            [ ( "family", arrayFamily ), ( "published", UnitAttr ) ]
        |> done


{-| Emits `singleton`: a new array that holds only `value`.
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


{-| Emits `unsafeSet`: a copy of `array` with `value` at `index`, an `i64`. Nothing
checks that the index is inside the array.

The elements are all copied, and then the one at `index` is overwritten. In a
boxed array that store also sets the builder's length to `index + 1`, and
`eco.span.finish` sets it back to the whole length.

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


{-| Emits `push`: a copy of `array` with `value` added at the end.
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


{-| Emits `slice`: the elements of `array` from `start` up to, and not including,
`end`, both `i64`. A negative index counts from the end of the array. Both are
kept within the array, and a range that ends before it starts is empty.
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


{-| Emits `appendN`: the elements of `dest` followed by the first elements of
`source`, as many as fit in a total length of `n`. None are added when `dest` is
already that long. Only the low 32 bits of `n` count, as an unsigned number.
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


{-| Returns the type of a cursor over an array whose elements have the ABI type
`elementType`.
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


{-| The `family` attribute that tells `eco.span.length` it is given an array.
-}
arrayFamily : MlirAttr
arrayFamily =
    IntAttr (Just I32) 2


{-| Emits a cursor at the start of `array`, which must be published.
-}
cursorOver : String -> MlirType -> Emit -> ( String, Emit )
cursorOver array cursorTy =
    op1 "eco.span.cursor" [ ( array, Types.ecoValue ) ] cursorTy [ ( "published", UnitAttr ) ]


{-| Emits the length of `array`, which must be published, as an `i64`.
-}
lengthOf : String -> Emit -> ( String, Emit )
lengthOf array =
    op1 "eco.span.length" [ ( array, Types.ecoValue ) ] I64 [ ( "family", arrayFamily ), ( "published", UnitAttr ) ]


{-| Emits the allocation of a builder with room for `size` elements, an `i32`. The
array is bound to `buffer`, and the result is a cursor at its start.
-}
alloc : String -> String -> MlirType -> Emit -> ( String, Emit )
alloc buffer size cursorTy e0 =
    let
        ( c, e1 ) =
            fresh e0
    in
    ( c, op "eco.span.alloc" [ ( size, I32 ) ] [ ( buffer, Types.ecoValue ), ( c, cursorTy ) ] [] e1 )


{-| Emits the write of `value` at `cursor` in the builder `buffer`, and returns the
cursor after it.
-}
write : String -> String -> String -> MlirType -> MlirType -> Emit -> ( String, Emit )
write buffer cursor value elementType cursorTy =
    op1 "eco.span.write" [ ( buffer, Types.ecoValue ), ( cursor, cursorTy ), ( value, elementType ) ] cursorTy []


{-| Emits the cursor `count` elements, an `i64`, after `cursor`.
-}
advance : String -> String -> MlirType -> Emit -> ( String, Emit )
advance cursor count cursorTy =
    op1 "eco.span.advance" [ ( cursor, cursorTy ), ( count, I64 ) ] cursorTy []


{-| Emits the copy of `count` elements, an `i64`, from `src` at `srcCursor` to the
builder `dst` at `dstCursor`, and returns the cursor in `dst` after them.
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


{-| Emits the end of building `buffer`, which publishes it with its length set to the
end of `cursor`, the size it was allocated with.
-}
spanFinish : String -> String -> MlirType -> Emit -> Emit
spanFinish buffer cursor cursorTy =
    op "eco.span.finish" [ ( buffer, Types.ecoValue ), ( cursor, cursorTy ) ] [] []
