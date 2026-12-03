module Compiler.GenerateMlir.StringSpan exposing (length, sub, reverse)

{-| `String` kernel intrinsics as sequences of `eco.span` ops over the `string`
family (plans/eco-span-04-string.md, P3). Each function emits the ops for one
intrinsic, binding its result to the given variable, and returns them in order
with the context after them.

A String cursor is a pair of pointers into a flat String's UTF-16 units (u16) or
bytes (u8, the all-ASCII UTF-8 forms); its positions are UTF-16 units on both
widths (plan D1). A template branches once on `eco.string.width` and makes a cursor
of that width. A rope reports UTF-16 and has no data pointer: a cursor over a
rope is used here only for `eco.span.extract` and `eco.span.view`, which pass
unit offsets to the runtime, which slices ropes itself. Loops over a String's
code points (`reverse`, and the callback templates) are ops that `EcoSpanTemplate`
expands over a rope's leaves without flattening it.

@docs length, sub, reverse

-}

import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Ops as Ops
import Compiler.GenerateMlir.SpanEmit as E exposing (Emit)
import Compiler.GenerateMlir.Types as Types
import Mlir.Mlir exposing (MlirAttr(..), MlirOp, MlirType(..))



-- ====== THE INTRINSICS ======


{-| `String.length`: the length of `s` in UTF-16 units, as an i64.
-}
length : Ctx.Context -> String -> String -> ( Ctx.Context, List MlirOp )
length ctx resultVar s =
    E.begin ctx
        |> E.op "eco.span.length"
            [ ( s, Types.ecoValue ) ]
            [ ( resultVar, I64 ) ]
            [ ( "family", stringFamily ), ( "published", UnitAttr ) ]
        |> E.done


{-| `String.slice start end s` (D4): the indices normalised as `StringOps::slice`
does (a negative one counts from the end and is then at least 0; both are clamped
to `[0, length]`); the Empty constant for an empty range; `s` itself for the
whole; otherwise the range copied (`eco.span.extract`) when it is at most
`tinyLimit` units and shared (`eco.span.view`) when longer.
-}
sub : Int -> Ctx.Context -> String -> String -> String -> String -> ( Ctx.Context, List MlirOp )
sub tinyLimit ctx resultVar start end s =
    let
        e0 =
            E.begin ctx

        ( len, e1 ) =
            lengthOf s e0

        ( zero, e2 ) =
            E.constI64 0 e1

        ( st, e3 ) =
            normalise start len zero e2

        ( en, e4 ) =
            normalise end len zero e3

        ( n, e5 ) =
            E.arith "arith.subi" en st I64 e4

        ( isEmpty, e6 ) =
            E.cmpI 3 n zero e5

        ( stZero, e7 ) =
            E.cmpI 0 st zero e6

        ( enLen, e8 ) =
            E.cmpI 0 en len e7

        ( isWhole, e9 ) =
            E.arith "arith.andi" stZero enLen I1 e8

        ( tiny, e10 ) =
            E.constI64 tinyLimit e9

        ( small, e11 ) =
            E.cmpI 3 n tiny e10

        general cursorTy e =
            let
                ( c0, ea ) =
                    cursorOver s cursorTy e

                ( c1, eb ) =
                    E.op1 "eco.span.advance" [ ( c0, cursorTy ), ( st, I64 ) ] cursorTy [] ea
            in
            E.ifThenElse small
                Types.ecoValue
                (subRange "eco.span.extract" s c1 n cursorTy)
                (subRange "eco.span.view" s c1 n cursorTy)
                eb

        ( isU16, e12 ) =
            widthOf s e11

        e13 =
            E.ifThenElseTo resultVar
                isEmpty
                Types.ecoValue
                emptyString
                (E.ifThenElse isWhole
                    Types.ecoValue
                    (\e -> ( s, e ))
                    (E.ifThenElse isU16 Types.ecoValue (general (cursorType "u16")) (general (cursorType "u8")))
                )
                e12
    in
    E.done e13


{-| `String.reverse s`: the op `eco.string.reverse`, which `EcoSpanTemplate` expands
(a flat String into one String of its length and width; a rope backward over its
leaves into the unit scratch, without flattening it).
-}
reverse : Ctx.Context -> String -> String -> ( Ctx.Context, List MlirOp )
reverse ctx resultVar s =
    E.begin ctx
        |> E.op "eco.string.reverse" [ ( s, Types.ecoValue ) ] [ ( resultVar, Types.ecoValue ) ] []
        |> E.done



-- ====== PIECES ======


{-| Index `i` of `String.slice` normalised against `len`: `max(0, len + i)` when `i`
is negative, then clamped to `[0, len]`.
-}
normalise : String -> String -> String -> Emit -> ( String, Emit )
normalise i len zero e0 =
    let
        ( neg, e1 ) =
            E.cmpI 2 i zero e0

        ( fromEnd, e2 ) =
            E.arith "arith.addi" len i I64 e1

        ( fromEnd0, e3 ) =
            E.arith "arith.maxsi" fromEnd zero I64 e2

        ( i1, e4 ) =
            E.select neg fromEnd0 i I64 e3

        ( i2, e5 ) =
            E.arith "arith.maxsi" i1 zero I64 e4
    in
    E.arith "arith.minsi" i2 len I64 e5


subRange : String -> String -> String -> String -> MlirType -> Emit -> ( String, Emit )
subRange opName s c n cursorTy e0 =
    let
        ( v, e1 ) =
            E.fresh e0

        ( rest, e2 ) =
            E.fresh e1
    in
    ( v
    , E.op opName
        [ ( s, Types.ecoValue ), ( c, cursorTy ), ( n, I64 ) ]
        [ ( v, Types.ecoValue ), ( rest, cursorTy ) ]
        []
        e2
    )


emptyString : Emit -> ( String, Emit )
emptyString e0 =
    let
        ( v, e1 ) =
            E.fresh e0

        ( c, o ) =
            Ops.ecoConstantEmptyString e1.ctx v
    in
    ( v, { ctx = c, ops = o :: e1.ops } )


cursorType : String -> MlirType
cursorType elem =
    NamedStruct ("eco.span.cursor<string, " ++ elem ++ ">")


{-| The `family` attribute of `eco.span.length`: the `i32` 1, `string`.
-}
stringFamily : MlirAttr
stringFamily =
    IntAttr (Just I32) 1


lengthOf : String -> Emit -> ( String, Emit )
lengthOf s =
    E.op1 "eco.span.length" [ ( s, Types.ecoValue ) ] I64 [ ( "family", stringFamily ), ( "published", UnitAttr ) ]


widthOf : String -> Emit -> ( String, Emit )
widthOf s =
    E.op1 "eco.string.width" [ ( s, Types.ecoValue ) ] I1 []


cursorOver : String -> MlirType -> Emit -> ( String, Emit )
cursorOver s cursorTy =
    E.op1 "eco.span.cursor" [ ( s, Types.ecoValue ) ] cursorTy [ ( "published", UnitAttr ) ]
