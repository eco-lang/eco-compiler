module Compiler.GenerateMlir.ParserSpan exposing (isAsciiCode, chompBase10, consumeBase, consumeBase16, isSubString)

{-| elm/parser's kernels that read a String's units, as sequences of `eco.span`
ops (plans/eco-span-04-string.md P5). Each reproduces its kernel in
`elm-kernel-cpp/src/parser/ParserExports.cpp` exactly, positions in UTF-16 units:
a String is flattened (`eco.string.flat`, which caches a rope's copy, so a parser
that passes the same source at every step copies it once), then read through a
cursor of its width (`eco.string.width`). `isSubChar`, which calls a predicate, is
the callback op `eco.parser.is_sub_char` instead.

@docs isAsciiCode, chompBase10, consumeBase, consumeBase16, isSubString

-}

import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Ops as Ops
import Compiler.GenerateMlir.SpanEmit as E exposing (Emit)
import Compiler.GenerateMlir.Types as Types
import Compiler.IR.Mono as Mono
import Mlir.Mlir exposing (MlirAttr(..), MlirOp, MlirType(..))



-- ====== THE KERNELS ======


{-| `isAsciiCode code offset str`: whether `offset` is inside `str` and the unit
there is `code`.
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


{-| `chompBase10 offset str`: the offset after the run of ASCII digits from
`offset`.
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


{-| `consumeBase base offset str`: `(offset', value)` for the run of digits in
base `base` from `offset`, the value wrapping to 64 bits.
-}
consumeBase : Ctx.Context -> String -> String -> String -> String -> ( Ctx.Context, List MlirOp )
consumeBase ctx resultVar base offset str =
    consumeWith ctx resultVar offset str base (inBase base)


{-| `consumeBase16 offset str`: as `consumeBase` with the hexadecimal digits
0-9, A-F, a-f.
-}
consumeBase16 : Ctx.Context -> String -> String -> String -> ( Ctx.Context, List MlirOp )
consumeBase16 ctx resultVar offset str =
    let
        ( sixteen, e0 ) =
            E.constI64 16 (E.begin ctx)
    in
    consumeWithEmit e0 resultVar offset str sixteen hexDigit


{-| `isSubString target offset row col str`: `(offset', row', col')`. When
`target` fits at `offset`, its units are compared one by one; a newline moves to
the next row's column 1, any other unit one column on, and after a surrogate the
next unit is compared too, without a column of its own. `offset'` is the end of
the match, or -1; `row'` and `col'` are the position after the units that
matched before the first that did not, or `row` and `col` when `target` does not
fit.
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


{-| One step of `isSubString`'s loop: the loop values are the index in `target`,
the offset in `str`, the row, the column and whether all matched so far.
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


{-| How a digit loop reads a unit: `decimal` (0-9), `inBase base` (a unit whose
value minus '0' is below `base`) or `hexDigit`. Returns whether the unit is a
digit and its value.
-}
type alias Digit =
    String -> Emit -> ( ( String, String ), Emit )


decimal : Digit
decimal =
    inRangeDigit 0x30 0x39 0x30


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


{-| Whether `lo <= u <= hi`, and `u - minus`.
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


{-| The loop of the digit kernels: from `offset` while units are digits, the
offset after them and, with a `base`, the value `base * total + digit` they
spell (wrapping). Returns the loop's offset, and the total when there is one.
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


consumeWith : Ctx.Context -> String -> String -> String -> String -> Digit -> ( Ctx.Context, List MlirOp )
consumeWith ctx resultVar offset str base digit =
    consumeWithEmit (E.begin ctx) resultVar offset str base digit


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


{-| The `unboxed_bitmap` of a tuple of `n` Ints, all unboxed.
-}
intTupleBitmap : Int -> Int
intTupleBitmap n =
    if n == 2 then
        (Types.computeTupleLayout (Mono.T2 Mono.MInt Mono.MInt)).unboxedBitmap

    else
        (Types.computeTupleLayout (Mono.T3 Mono.MInt Mono.MInt Mono.MInt)).unboxedBitmap


{-| Whether `u` is a surrogate unit, `(u & 0xF800) == 0xD800`.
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


{-| `0 <= i < n`.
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


{-| The unit at position `pos` (i64) of the String `f`, through the cursor `c` at
its start, as an i64.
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


{-| Runs `body` with a cursor type of `f`'s width in each branch of an `scf.if`
on `eco.span.width f`, each yielding one value of type `ty`.
-}
byWidth : String -> MlirType -> (MlirType -> Emit -> ( String, Emit )) -> Emit -> ( String, Emit )
byWidth f ty body e0 =
    let
        ( isU16, e1 ) =
            E.op1 "eco.string.width" [ ( f, Types.ecoValue ) ] I1 [] e0
    in
    E.ifThenElse isU16 ty (body (cursorType "u16")) (body (cursorType "u8")) e1


{-| `byWidth` whose result is the given variable.
-}
byWidthTo : String -> String -> MlirType -> (MlirType -> Emit -> ( String, Emit )) -> Emit -> Emit
byWidthTo resultVar f ty body e0 =
    let
        ( isU16, e1 ) =
            E.op1 "eco.string.width" [ ( f, Types.ecoValue ) ] I1 [] e0
    in
    E.ifThenElseTo resultVar isU16 ty (body (cursorType "u16")) (body (cursorType "u8")) e1


{-| Registers `t` in the type table (a tuple a sequence builds, for `Debug.toString`).
-}
registerType : Mono.MonoType -> Emit -> Emit
registerType t e =
    { e | ctx = Tuple.second (Ctx.getOrCreateTypeIdForMonoType t e.ctx) }


flat : String -> Emit -> ( String, Emit )
flat s =
    E.op1 "eco.string.flat" [ ( s, Types.ecoValue ) ] Types.ecoValue []


lengthOf : String -> Emit -> ( String, Emit )
lengthOf s =
    E.op1 "eco.span.length" [ ( s, Types.ecoValue ) ] I64 [ ( "family", IntAttr (Just I32) 1 ), ( "published", UnitAttr ) ]


cursorOver : String -> MlirType -> Emit -> ( String, Emit )
cursorOver s ct =
    E.op1 "eco.span.cursor" [ ( s, Types.ecoValue ) ] ct [ ( "published", UnitAttr ) ]


cursorType : String -> MlirType
cursorType elem =
    NamedStruct ("eco.span.cursor<string, " ++ elem ++ ">")
