module Compiler.GenerateMlir.ParserSpan exposing (isAsciiCode, chompBase10, consumeBase, consumeBase16, isSubString)

{-| The parsers of elm/parser read their source by calling `Parser` kernel functions,
often for only a few units at a time. This module emits five of those functions as
ops in the calling code instead.

Each exposed function emits the ops for the kernel function of its name, binds the
result to `resultVar`, and returns the ops in order with the context after them.
Offsets count UTF-16 units.

A String can be a rope, which has no single run of units, and a flat String holds
its units in 8 or 16 bits. The ops therefore first take each String in a flat form,
with `eco.string.flat`, and then test its width. A _cursor_, a typed position in a
String, reads units of one width, so the reading code is emitted separately for each width.

@docs isAsciiCode, chompBase10, consumeBase, consumeBase16, isSubString

-}

import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Ops as Ops
import Compiler.GenerateMlir.SpanEmit as E exposing (Emit)
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Mono as Mono
import Mlir.Mlir exposing (MlirAttr(..), MlirOp, MlirType(..))



-- ====== THE KERNELS ======


{-| Emits `isAsciiCode code offset str`: whether `offset` is inside `str` and the unit
there is `code`, as an `i1`.
-}
isAsciiCode : Ctx.Context -> String -> String -> String -> String -> ( Ctx.Context, List MlirOp )
isAsciiCode ctx resultVar code offset str =
    let
        ( f, e1 ) =
            flat str (E.begin ctx)

        ( n, e2 ) =
            lengthOf f e1

        ( inRange, e3 ) =
            within offset n e2
    in
    E.ifThenElseTo resultVar
        inRange
        I1
        (byWidth f
            I1
            (\ct e ->
                let
                    ( c, ea ) =
                        cursorOver f ct e

                    ( u, eb ) =
                        unitAt f c offset ct ea
                in
                E.cmpI 0 u code eb
            )
        )
        (\e -> E.op1 "arith.constant" [] I1 [ ( "value", IntAttr (Just I1) 0 ) ] e)
        e3
        |> E.done


{-| Emits `chompBase10 offset str`: the offset after the run of digits `0` to `9` that
starts at `offset`, which is `offset` itself when there is none. Nothing checks for
a negative `offset`.
-}
chompBase10 : Ctx.Context -> String -> String -> String -> ( Ctx.Context, List MlirOp )
chompBase10 ctx resultVar offset str =
    let
        ( f, e1 ) =
            flat str (E.begin ctx)

        ( n, e2 ) =
            lengthOf f e1
    in
    byWidthTo resultVar
        f
        I64
        (\ct e ->
            let
                ( c, ea ) =
                    cursorOver f ct e

                ( outs, eb ) =
                    digitLoop f c ct n offset Nothing decimal ea
            in
            ( List.head outs |> Maybe.withDefault offset, eb )
        )
        e2
        |> E.done


{-| Emits `consumeBase base offset str`: the pair of the offset after the run of digits
that starts at `offset` and the number they spell in base `base`, 0 when there are
none. A digit is a unit whose code less that of `0` is from 0 to `base - 1`. The
number wraps to 64 bits. Nothing checks for a negative `offset`.
-}
consumeBase : Ctx.Context -> String -> String -> String -> String -> ( Ctx.Context, List MlirOp )
consumeBase ctx resultVar base offset str =
    consumeWith ctx resultVar offset str base (inBase base)


{-| Emits `consumeBase16 offset str`: what `consumeBase` gives, for base 16 with the
digits `0` to `9`, `A` to `F` and `a` to `f`.
-}
consumeBase16 : Ctx.Context -> String -> String -> String -> ( Ctx.Context, List MlirOp )
consumeBase16 ctx resultVar offset str =
    let
        ( sixteen, e0 ) =
            E.constI64 16 (E.begin ctx)
    in
    consumeWithEmit e0 resultVar offset str sixteen hexDigit


{-| Emits `isSubString target offset row col str`: the triple of an offset, a row and
a column that tells whether `target` is in `str` at `offset`.

On a match the offset is the end of the match, and otherwise it is -1. When
`offset` is negative or `target` does not fit there, the row and column are `row`
and `col`. Otherwise they are the position after the units that matched before the
first that did not. `target` is read from its start, a surrogate together with the
unit after it, if there is one. A newline read by itself moves to column 1 of the
next row, and any other unit or pair moves one column on.

-}
isSubString : Ctx.Context -> String -> String -> String -> String -> String -> String -> ( Ctx.Context, List MlirOp )
isSubString ctx resultVar target offset row col str =
    let
        ( ft, e1 ) =
            flat target (E.begin ctx)

        ( fb, e2 ) =
            flat str e1

        ( sl, e3 ) =
            lengthOf ft e2

        ( bl, e4 ) =
            lengthOf fb e3

        ( zero, e5 ) =
            E.constI64 0 e4

        ( nonNeg, e6 ) =
            E.cmpI 5 offset zero e5

        ( endAt, e7 ) =
            E.arith "arith.addi" offset sl I64 e6

        ( fits, e8 ) =
            E.cmpI 3 endAt bl e7

        ( good0, e9 ) =
            E.arith "arith.andi" nonNeg fits I1 e8

        tuple3Ty =
            Types.ecoValue

        e10 =
            registerType (Mono.mTuple (Mono.T3 Mono.MInt Mono.MInt Mono.MInt)) e9

        compare ctS ctB e =
            let
                ( cs, ea ) =
                    cursorOver ft ctS e

                ( cb, eb ) =
                    cursorOver fb ctB ea

                ( outs, ec ) =
                    E.whileLoop
                        [ ( zero, I64 ), ( offset, I64 ), ( row, I64 ), ( col, I64 ), ( good0, I1 ) ]
                        (\args ec0 ->
                            case args of
                                [ i, _, _, _, good ] ->
                                    let
                                        ( more, ec1 ) =
                                            E.cmpI 2 i sl ec0
                                    in
                                    E.arith "arith.andi" good more I1 ec1

                                _ ->
                                    ( good0, ec0 )
                        )
                        (\args ec0 -> compareStep ft fb cs cb ctS ctB sl args ec0)
                        eb
            in
            case outs of
                [ _, off, r, c, good ] ->
                    let
                        ( minusOne, ed ) =
                            E.constI64 -1 ec

                        ( offOut, ee ) =
                            E.select good off minusOne I64 ed

                        ( t, ef ) =
                            E.fresh ee

                        ( cC, tOp ) =
                            Ops.ecoConstructTuple3 ef.ctx t ( offOut, I64 ) ( r, I64 ) ( c, I64 ) (intTupleBitmap 3)
                    in
                    ( t, { ctx = cC, ops = tOp :: ef.ops } )

                _ ->
                    ( zero, ec )
    in
    byWidthTo resultVar ft tuple3Ty (\ctS e -> byWidth fb tuple3Ty (\ctB eB -> compare ctS ctB eB) e) e10
        |> E.done



-- ====== PIECES ======


{-| Emits one step of the loop of `isSubString`, which compares one unit, or two when
the first matches, is a surrogate and `target` has another after it. `args` are the index in
`target`, the offset in `str`, the row, the column, and whether the units so far
matched. The result is their next values.
-}
compareStep : String -> String -> String -> String -> MlirType -> MlirType -> String -> List String -> Emit -> ( List String, Emit )
compareStep ft fb cs cb ctS ctB sl args e0 =
    case args of
        [ i, off, row, col, _ ] ->
            let
                ( code, e1 ) =
                    unitAt fb cb off ctB e0

                ( su, e2 ) =
                    unitAt ft cs i ctS e1

                ( m, e3 ) =
                    E.cmpI 0 su code e2

                ( ten, e4 ) =
                    E.constI64 10 e3

                ( nl, e5 ) =
                    E.cmpI 0 code ten e4

                ( surr, e6 ) =
                    isSurrogate code e5

                ( one, e7 ) =
                    E.constI64 1 e6

                ( i1, e8 ) =
                    E.arith "arith.addi" i one I64 e7

                ( hasNext, e9 ) =
                    E.cmpI 2 i1 sl e8

                ( p1, e10 ) =
                    E.arith "arith.andi" m surr I1 e9

                ( pair, e11 ) =
                    E.arith "arith.andi" p1 hasNext I1 e10

                ( off1, e12 ) =
                    E.arith "arith.addi" off one I64 e11

                ( si2, e13 ) =
                    E.select pair i1 i I64 e12

                ( bi2, e14 ) =
                    E.select pair off1 off I64 e13

                ( s2, e15 ) =
                    unitAt ft cs si2 ctS e14

                ( b2, e16 ) =
                    unitAt fb cb bi2 ctB e15

                ( m2, e17 ) =
                    E.cmpI 0 s2 b2 e16

                ( true, e18 ) =
                    E.op1 "arith.constant" [] I1 [ ( "value", IntAttr (Just I1) 1 ) ] e17

                ( secondOk, e19 ) =
                    E.select pair m2 true I1 e18

                ( good, e20 ) =
                    E.arith "arith.andi" m secondOk I1 e19

                ( two, e21 ) =
                    E.constI64 2 e20

                ( step, e22 ) =
                    E.select pair two one I64 e21

                ( iNext, e23 ) =
                    E.arith "arith.addi" i step I64 e22

                ( offNext, e24 ) =
                    E.arith "arith.addi" off step I64 e23

                ( mNl, e25 ) =
                    E.arith "arith.andi" m nl I1 e24

                ( rowUp, e26 ) =
                    E.arith "arith.addi" row one I64 e25

                ( rowNext, e27 ) =
                    E.select mNl rowUp row I64 e26

                ( colUp, e28 ) =
                    E.arith "arith.addi" col one I64 e27

                ( colMatched, e29 ) =
                    E.select nl one colUp I64 e28

                ( colNext, e30 ) =
                    E.select m colMatched col I64 e29
            in
            ( [ iNext, offNext, rowNext, colNext, good ], e30 )

        _ ->
            ( args, e0 )


{-| A way to read a digit: a function that takes a unit, an `i64`, and emits whether
it is a digit, an `i1`, and its value, an `i64`. The value means nothing when the
unit is not a digit.
-}
type alias Digit =
    String -> Emit -> ( ( String, String ), Emit )


{-| Reads the digits `0` to `9`.
-}
decimal : Digit
decimal =
    inRangeDigit 0x30 0x39 0x30


{-| Reads the digits of base `base`, an `i64` variable: the units whose code less that
of `0` is from 0 to `base - 1`.
-}
inBase : String -> Digit
inBase base u e0 =
    let
        ( zeroChar, e1 ) =
            E.constI64 0x30 e0

        ( d, e2 ) =
            E.arith "arith.subi" u zeroChar I64 e1

        ( zero, e3 ) =
            E.constI64 0 e2

        ( nonNeg, e4 ) =
            E.cmpI 5 d zero e3

        ( below, e5 ) =
            E.cmpI 2 d base e4

        ( ok, e6 ) =
            E.arith "arith.andi" nonNeg below I1 e5
    in
    ( ( ok, d ), e6 )


{-| Reads the digits `0` to `9`, `A` to `F` and `a` to `f`.
-}
hexDigit : Digit
hexDigit u e0 =
    let
        ( ( isDec, dDec ), e1 ) =
            inRangeDigit 0x30 0x39 0x30 u e0

        ( ( isUp, dUp ), e2 ) =
            inRangeDigit 0x41 0x46 55 u e1

        ( ( isLow, dLow ), e3 ) =
            inRangeDigit 0x61 0x66 87 u e2

        ( a, e4 ) =
            E.arith "arith.ori" isDec isUp I1 e3

        ( ok, e5 ) =
            E.arith "arith.ori" a isLow I1 e4

        ( d1, e6 ) =
            E.select isUp dUp dLow I64 e5

        ( d, e7 ) =
            E.select isDec dDec d1 I64 e6
    in
    ( ( ok, d ), e7 )


{-| Reads as a digit a unit from `lo` to `hi`, both included, with the value
`u - minus`.
-}
inRangeDigit : Int -> Int -> Int -> Digit
inRangeDigit lo hi minus u e0 =
    let
        ( l, e1 ) =
            E.constI64 lo e0

        ( h, e2 ) =
            E.constI64 hi e1

        ( m, e3 ) =
            E.constI64 minus e2

        ( geL, e4 ) =
            E.cmpI 5 u l e3

        ( leH, e5 ) =
            E.cmpI 3 u h e4

        ( ok, e6 ) =
            E.arith "arith.andi" geL leH I1 e5

        ( d, e7 ) =
            E.arith "arith.subi" u m I64 e6
    in
    ( ( ok, d ), e7 )


{-| Emits a loop over the String `f` from `offset` while units are digits. `c` is a
cursor of type `ct` at the start of `f`, and `n` is the length of `f`.

The result is the loop's values: the offset after the digits, an `i1` that only the
loop uses, and, when there is a `base`, the number the digits spell in it, wrapped
to 64 bits.

-}
digitLoop : String -> String -> MlirType -> String -> String -> Maybe String -> Digit -> Emit -> ( List String, Emit )
digitLoop f c ct n offset base digit e0 =
    let
        ( zero, e1 ) =
            E.constI64 0 e0

        ( true, e2 ) =
            E.op1 "arith.constant" [] I1 [ ( "value", IntAttr (Just I1) 1 ) ] e1

        withTotal =
            base /= Nothing

        inits =
            [ ( offset, I64 ), ( true, I1 ) ]
                ++ (if withTotal then
                        [ ( zero, I64 ) ]

                    else
                        []
                   )
    in
    E.whileLoop inits
        (\args ec0 ->
            case args of
                pos :: go :: _ ->
                    let
                        ( more, ec1 ) =
                            E.cmpI 2 pos n ec0
                    in
                    E.arith "arith.andi" go more I1 ec1

                _ ->
                    ( true, ec0 )
        )
        (\args ec0 ->
            case args of
                pos :: _ :: rest ->
                    let
                        ( u, ec1 ) =
                            unitAt f c pos ct ec0

                        ( ( isD, d ), ec2 ) =
                            digit u ec1

                        ( one, ec3 ) =
                            E.constI64 1 ec2

                        ( pos1, ec4 ) =
                            E.arith "arith.addi" pos one I64 ec3

                        ( next, ec5 ) =
                            E.select isD pos1 pos I64 ec4
                    in
                    case ( rest, base ) of
                        ( [ total ], Just b ) ->
                            let
                                ( scaled, ec6 ) =
                                    E.arith "arith.muli" b total I64 ec5

                                ( added, ec7 ) =
                                    E.arith "arith.addi" scaled d I64 ec6

                                ( totalNext, ec8 ) =
                                    E.select isD added total I64 ec7
                            in
                            ( [ next, isD, totalNext ], ec8 )

                        _ ->
                            ( [ next, isD ], ec5 )

                _ ->
                    ( args, ec0 )
        )
        e2


{-| Emits the ops of `consumeBase` for the given way to read a digit, from a new
`Emit`.
-}
consumeWith : Ctx.Context -> String -> String -> String -> String -> Digit -> ( Ctx.Context, List MlirOp )
consumeWith ctx resultVar offset str base digit =
    consumeWithEmit (E.begin ctx) resultVar offset str base digit


{-| Emits the pair of the offset after the digits and the number they spell in `base`,
an `i64` variable, following the ops already in `e0`.
-}
consumeWithEmit : Emit -> String -> String -> String -> String -> Digit -> ( Ctx.Context, List MlirOp )
consumeWithEmit e0 resultVar offset str base digit =
    let
        ( f, e1 ) =
            flat str e0

        ( n, e2 ) =
            lengthOf f e1

        e3 =
            registerType (Mono.mTuple (Mono.T2 Mono.MInt Mono.MInt)) e2
    in
    byWidthTo resultVar
        f
        Types.ecoValue
        (\ct e ->
                let
                    ( c, ea ) =
                        cursorOver f ct e

                    ( outs, eb ) =
                        digitLoop f c ct n offset (Just base) digit ea
                in
                case outs of
                    [ pos, _, total ] ->
                        let
                            ( t, ec ) =
                                E.fresh eb

                            ( cC, tOp ) =
                                Ops.ecoConstructTuple2 ec.ctx t ( pos, I64 ) ( total, I64 ) (intTupleBitmap 2)
                        in
                        ( t, { ctx = cC, ops = tOp :: ec.ops } )

                    _ ->
                        ( offset, eb )
        )
        e3
        |> E.done


{-| Returns the `unboxed_bitmap` of a pair of Ints when `n` is 2, and of a triple of
Ints otherwise.
-}
intTupleBitmap : Int -> Int
intTupleBitmap n =
    if n == 2 then
        (Types.computeTupleLayout (Mono.T2 Mono.MInt Mono.MInt)).unboxedBitmap

    else
        (Types.computeTupleLayout (Mono.T3 Mono.MInt Mono.MInt Mono.MInt)).unboxedBitmap


{-| Emits whether the unit `u` is a surrogate, high or low: `(u & 0xF800) == 0xD800`.
-}
isSurrogate : String -> Emit -> ( String, Emit )
isSurrogate u e0 =
    let
        ( mask, e1 ) =
            E.constI64 0xF800 e0

        ( masked, e2 ) =
            E.arith "arith.andi" u mask I64 e1

        ( d800, e3 ) =
            E.constI64 0xD800 e2
    in
    E.cmpI 0 masked d800 e3


{-| Emits whether `0 <= i < n`.
-}
within : String -> String -> Emit -> ( String, Emit )
within i n e0 =
    let
        ( zero, e1 ) =
            E.constI64 0 e0

        ( nonNeg, e2 ) =
            E.cmpI 5 i zero e1

        ( below, e3 ) =
            E.cmpI 2 i n e2
    in
    E.arith "arith.andi" nonNeg below I1 e3


{-| Emits the read of the unit of the String `f` at `pos`, both the unit and `pos` as
`i64`. `c` is a cursor of type `ct` at the start of `f`. Nothing checks `pos`.
-}
unitAt : String -> String -> String -> MlirType -> Emit -> ( String, Emit )
unitAt f c pos ct e0 =
    let
        ( c1, e1 ) =
            E.op1 "eco.span.advance" [ ( c, ct ), ( pos, I64 ) ] ct [] e0

        ( u, e2 ) =
            E.fresh e1

        ( rest, e3 ) =
            E.fresh e2
    in
    ( u, E.op "eco.span.read" [ ( f, Types.ecoValue ), ( c1, ct ) ] [ ( u, I64 ), ( rest, ct ) ] [] e3 )


{-| Emits a branch on the width of the flat String `f`, with `body` in each arm. `body`
is given the type of a cursor of that arm's width and returns a value of type
`ty`.
-}
byWidth : String -> MlirType -> (MlirType -> Emit -> ( String, Emit )) -> Emit -> ( String, Emit )
byWidth f ty body e0 =
    let
        ( isU16, e1 ) =
            E.op1 "eco.string.width" [ ( f, Types.ecoValue ) ] I1 [] e0
    in
    E.ifThenElse isU16 ty (body (cursorType "u16")) (body (cursorType "u8")) e1


{-| Emits what `byWidth` does, with the result bound to the given variable
`resultVar`.
-}
byWidthTo : String -> String -> MlirType -> (MlirType -> Emit -> ( String, Emit )) -> Emit -> Emit
byWidthTo resultVar f ty body e0 =
    let
        ( isU16, e1 ) =
            E.op1 "eco.string.width" [ ( f, Types.ecoValue ) ] I1 [] e0
    in
    E.ifThenElseTo resultVar isU16 ty (body (cursorType "u16")) (body (cursorType "u8")) e1


{-| Registers `t`, the type of a tuple the ops build, in the context's type registry.
It emits nothing.
-}
registerType : Mono.MonoType -> Emit -> Emit
registerType t e =
    { e | ctx = Tuple.second (Ctx.getOrCreateTypeIdForMonoType t e.ctx) }


{-| Emits a flat form of `s`: `s` itself, or a copy when it is a rope.
-}
flat : String -> Emit -> ( String, Emit )
flat s =
    E.op1 "eco.string.flat" [ ( s, Types.ecoValue ) ] Types.ecoValue []


{-| Emits the length of the String `s` in UTF-16 units, as an `i64`.
-}
lengthOf : String -> Emit -> ( String, Emit )
lengthOf s =
    E.op1 "eco.span.length" [ ( s, Types.ecoValue ) ] I64 [ ( "family", IntAttr (Just I32) 1 ), ( "published", UnitAttr ) ]


{-| Emits a cursor of type `ct` at the start of the flat String `s`.
-}
cursorOver : String -> MlirType -> Emit -> ( String, Emit )
cursorOver s ct =
    E.op1 "eco.span.cursor" [ ( s, Types.ecoValue ) ] ct [ ( "published", UnitAttr ) ]


{-| Returns the type of a String cursor over units of width `elem`, which is `"u8"` or
`"u16"`.
-}
cursorType : String -> MlirType
cursorType elem =
    NamedStruct ("eco.span.cursor<string, " ++ elem ++ ">")
