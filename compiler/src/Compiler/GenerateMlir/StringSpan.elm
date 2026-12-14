module Compiler.GenerateMlir.StringSpan exposing (length, sub, reverse, affix, stringCase, toInt, cons, charCase, append)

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

The extension of plans/eco-span-06-eta-expand.md adds kernels that handle their
common inputs inline and call the kernel for the rest (ropes, non-ASCII, long
inputs), each giving exactly the kernel's result (elm-kernel-cpp's
`StringOps.hpp`): `affix` (`startsWith`, `endsWith`), `stringCase` (`toUpper`,
`toLower`), `toInt`, `cons`, and `charCase` (`Char.toUpper`, `Char.toLower`).
plans/native-vs-js-gaps-2.md adds `append` (`++`).

@docs affix, stringCase, toInt, cons, charCase, append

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

From a flat String the result is built inline (plans/native-vs-js-gaps-2.md M5)
as `StringOps::sliceMode` builds it: a shared range as `eco.string.rest_view`
(a view of a UTF-8 form, a slice of a UTF-16 one, collapsed onto the root base),
and a copy of at most 31 bytes from a UTF-8 form as a leaf allocated inline
(`eco.small_u8`) with the hash slot `sliceMode`'s short copies get
(`eco.hash_slot`, HEAP\_088). Other copies, and every range of a rope, are the
runtime's.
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

        -- A cursor over `s` at `st`, then `opName` on it (the runtime's slice).
        runtimeSub opName cursorTy e =
            let
                ( c0, ea ) =
                    cursorOver s cursorTy e

                ( c1, eb ) =
                    E.op1 "eco.span.advance" [ ( c0, cursorTy ), ( st, I64 ) ] cursorTy [] ea
            in
            subRange opName s c1 n cursorTy eb

        restView e =
            E.op1 "eco.string.rest_view" [ ( s, Types.ecoValue ), ( st, I64 ), ( n, I64 ) ] Types.ecoValue [] e

        -- `n` (1 to 31) bytes of the UTF-8 form `s` from `st` into a leaf allocated inline; the cursor
        -- over `s` is made after the allocation, which may collect.
        inlineCopy e =
            let
                ct =
                    cursorType "u8"

                ( t32, ea ) =
                    E.truncI32 n e

                ( out, eb ) =
                    E.fresh ea

                ( oc, ec ) =
                    E.fresh eb

                ed =
                    E.op "eco.span.alloc"
                        [ ( t32, I32 ) ]
                        [ ( out, Types.ecoValue ), ( oc, ct ) ]
                        [ ( "eco.small_u8", UnitAttr ), ( "eco.hash_slot", UnitAttr ) ]
                        ec

                ( c0, ee ) =
                    cursorOver s ct ed

                ( c1, ef ) =
                    E.op1 "eco.span.advance" [ ( c0, ct ), ( st, I64 ) ] ct [] ee

                ( oc1, eg ) =
                    E.fresh ef

                ( c2, eh ) =
                    E.fresh eg

                ei =
                    E.op "eco.span.copy"
                        [ ( out, Types.ecoValue ), ( oc, ct ), ( s, Types.ecoValue ), ( c1, ct ), ( n, I64 ) ]
                        [ ( oc1, ct ), ( c2, ct ) ]
                        []
                        eh
            in
            ( out, E.op "eco.span.finish" [ ( out, Types.ecoValue ), ( oc1, ct ) ] [] [] ei )

        -- One unit of a UTF-8 form (an ASCII byte): the runtime's shared one-unit String when it has one
        -- (eco.string.ascii_unit, plans/native-perf-gaps-from-jvm-study.md P8.2), else the inline copy.
        oneOrCopy oe =
            let
                ( oneUnit, oa ) =
                    E.constI64 1 oe

                ( isOne, ob ) =
                    E.cmpI 0 n oneUnit oa

                shared se =
                    let
                        sct =
                            cursorType "u8"

                        ( sc0, sa ) =
                            cursorOver s sct se

                        ( sc1, sb ) =
                            E.op1 "eco.span.advance" [ ( sc0, sct ), ( st, I64 ) ] sct [] sa

                        ( su, sc ) =
                            E.fresh sb

                        ( sc2, sd ) =
                            E.fresh sc

                        sf =
                            E.op "eco.span.read" [ ( s, Types.ecoValue ), ( sc1, sct ) ] [ ( su, I64 ), ( sc2, sct ) ] [] sd
                    in
                    sharedOr su inlineCopy sf
            in
            E.ifThenElse isOne Types.ecoValue shared inlineCopy ob

        -- A UTF-8 form is never a rope.
        generalU8 e =
            let
                ( k31, ea ) =
                    E.constI64 31 e

                ( fits, eb ) =
                    E.cmpI 3 n k31 ea

                ( utf8On, ec ) =
                    E.op1 "eco.string.utf8_enabled" [] I1 [] eb

                ( copyInline, ed ) =
                    E.arith "arith.andi" fits utf8On I1 ec
            in
            E.ifThenElse small
                Types.ecoValue
                (E.ifThenElse copyInline Types.ecoValue oneOrCopy (runtimeSub "eco.span.extract" (cursorType "u8")))
                restView
                ed

        -- A UTF-16 String may be a rope (`eco.string.shape` 3), whose ranges stay the runtime's.
        generalU16 e =
            let
                ( flat16, ea ) =
                    shapeIs 2 s e
            in
            E.ifThenElse small
                Types.ecoValue
                (runtimeSub "eco.span.extract" (cursorType "u16"))
                (E.ifThenElse flat16 Types.ecoValue restView (runtimeSub "eco.span.view" (cursorType "u16")))
                ea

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
                    (E.ifThenElse isU16 Types.ecoValue generalU16 generalU8)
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



-- ====== KERNELS WITH A FALLBACK ======


{-| `String.startsWith p s`, or `String.endsWith p s` when `suffix`, as an i1:
`p` is no longer than `s` and, when not empty, equal unit for unit to the units
of `s` at offset 0 or `length s - length p`. The units are compared one at a
time, which only pays for a short affix: when `p` is longer than
`affixInlineLimit` units, or either String is a rope, the kernel (a `memcmp` on
equal widths) is called instead.
-}
affix : Bool -> Ctx.Context -> String -> String -> String -> ( Ctx.Context, List MlirOp )
affix suffix ctx resultVar p s =
    let
        ( n, e1 ) =
            lengthOf p (E.begin ctx)

        ( m, e2 ) =
            lengthOf s e1

        ( fits, e3 ) =
            E.cmpI 3 n m e2

        units e0 =
            let
                ( offset, ea ) =
                    if suffix then
                        E.arith "arith.subi" m n I64 e0

                    else
                        E.constI64 0 e0
            in
            byWidth p
                I1
                (\ctP eb ->
                    byWidth s
                        I1
                        (\ctS ec ->
                            let
                                ( cp, ed ) =
                                    cursorOver p ctP ec

                                ( cs, ee ) =
                                    cursorOver s ctS ed

                                ( zero, ef ) =
                                    E.constI64 0 ee

                                ( true, eg ) =
                                    boolConst 1 ef

                                ( outs, eh ) =
                                    E.whileLoop [ ( zero, I64 ), ( true, I1 ) ]
                                        (\args e ->
                                            case args of
                                                [ i, same ] ->
                                                    let
                                                        ( more, e_ ) =
                                                            E.cmpI 2 i n e
                                                    in
                                                    E.arith "arith.andi" same more I1 e_

                                                _ ->
                                                    boolConst 0 e
                                        )
                                        (\args e ->
                                            case args of
                                                [ i, _ ] ->
                                                    let
                                                        ( up, l4 ) =
                                                            unitAt p cp i ctP e

                                                        ( j, l5 ) =
                                                            E.arith "arith.addi" offset i I64 l4

                                                        ( us, l6 ) =
                                                            unitAt s cs j ctS l5

                                                        ( same, l7 ) =
                                                            E.cmpI 0 up us l6

                                                        ( one, l8 ) =
                                                            E.constI64 1 l7

                                                        ( next, l9 ) =
                                                            E.arith "arith.addi" i one I64 l8
                                                    in
                                                    ( [ next, same ], l9 )

                                                _ ->
                                                    ( args, e )
                                        )
                                        eg
                            in
                            ( List.drop 1 outs |> List.head |> Maybe.withDefault true, eh )
                        )
                        eb
                )
                ea

        kernel e0 =
            let
                ( r, ea ) =
                    kernelCall
                        (if suffix then
                            "Elm_Kernel_String_endsWith"

                         else
                            "Elm_Kernel_String_startsWith"
                        )
                        [ ( p, Types.ecoValue ), ( s, Types.ecoValue ) ]
                        Types.ecoValue
                        e0
            in
            E.op1 "eco.unbox" [ ( r, Types.ecoValue ) ] I1 [] ea

        nonEmpty e0 =
            let
                ( rope, ea ) =
                    eitherRope p s e0

                ( limit, eb ) =
                    E.constI64 affixInlineLimit ea

                ( long, ec ) =
                    E.cmpI 4 n limit eb

                ( toKernel, ed ) =
                    E.arith "arith.ori" rope long I1 ec
            in
            E.ifThenElse toKernel I1 kernel units ed

        whenFits e0 =
            let
                ( zero, ea ) =
                    E.constI64 0 e0

                ( empty, eb ) =
                    E.cmpI 0 n zero ea
            in
            E.ifThenElse empty I1 (boolConst 1) nonEmpty eb
    in
    E.ifThenElseTo resultVar fits I1 whenFits (boolConst 0) e3
        |> E.done


{-| The longest affix `affix` compares inline, in units.
-}
affixInlineLimit : Int
affixInlineLimit =
    32


{-| `String.toUpper s`, or `String.toLower s` when not `upper`. A non-empty UTF-8
form is all ASCII (HEAP_032), so only `a` to `z` (or `A` to `Z`) change, as
`StringOps::toUpper`'s UTF-8 branch maps them: a new UTF-8 String of the same
length. Every other String calls the kernel.
-}
stringCase : Bool -> Ctx.Context -> String -> String -> ( Ctx.Context, List MlirOp )
stringCase upper ctx resultVar s =
    let
        ( isU8, e1 ) =
            shapeIs 1 s (E.begin ctx)

        ( n, e2 ) =
            lengthOf s e1

        ( zero, e3 ) =
            E.constI64 0 e2

        ( nonEmpty, e4 ) =
            E.cmpI 4 n zero e3

        ( inline, e5 ) =
            E.arith "arith.andi" isU8 nonEmpty I1 e4

        ct =
            cursorType "u8"

        mapped e0 =
            let
                ( n32, ea ) =
                    E.truncI32 n e0

                ( out, eb ) =
                    E.fresh ea

                ( oc, ec ) =
                    E.fresh eb

                ed =
                    E.op "eco.span.alloc" [ ( n32, I32 ) ] [ ( out, Types.ecoValue ), ( oc, ct ) ] [] ec

                ( ic, ee ) =
                    cursorOver s ct ed

                ( z, ef ) =
                    E.constI64 0 ee

                ( outs, eg ) =
                    E.whileLoop [ ( z, I64 ), ( ic, ct ), ( oc, ct ) ]
                        (\args e ->
                            case args of
                                [ i, _, _ ] ->
                                    E.cmpI 2 i n e

                                _ ->
                                    boolConst 0 e
                        )
                        (\args e ->
                            case args of
                                [ i, c, o ] ->
                                    let
                                        ( u, l4 ) =
                                            E.fresh e

                                        ( c1, l5 ) =
                                            E.fresh l4

                                        l6 =
                                            E.op "eco.span.read" [ ( s, Types.ecoValue ), ( c, ct ) ] [ ( u, I64 ), ( c1, ct ) ] [] l5

                                        ( v, l7 ) =
                                            asciiCase upper I64 u l6

                                        ( o1, l8 ) =
                                            E.op1 "eco.span.write" [ ( out, Types.ecoValue ), ( o, ct ), ( v, I64 ) ] ct [] l7

                                        ( one, l9 ) =
                                            E.constI64 1 l8

                                        ( next, l10 ) =
                                            E.arith "arith.addi" i one I64 l9
                                    in
                                    ( [ next, c1, o1 ], l10 )

                                _ ->
                                    ( args, e )
                        )
                        ef

                eh =
                    case outs of
                        [ _, _, o ] ->
                            E.op "eco.span.finish" [ ( out, Types.ecoValue ), ( o, ct ) ] [] [] eg

                        _ ->
                            eg
            in
            ( out, eh )

        kernel =
            kernelCall
                (if upper then
                    "Elm_Kernel_String_toUpper"

                 else
                    "Elm_Kernel_String_toLower"
                )
                [ ( s, Types.ecoValue ) ]
                Types.ecoValue
    in
    E.ifThenElseTo resultVar inline Types.ecoValue mapped kernel e5
        |> E.done


{-| `String.toInt s`. A flat String of 1 to 18 units (so no value overflows 64
bits) is read inline: an optional `+` or `-`, then at least one digit `0`-`9`
and nothing else gives `Just` the value (an `Int` field unboxed, as
`alloc::just`), anything else `Nothing`, as `StringOps::toInt` decides. A rope,
the Empty constant and a longer String call the kernel.
-}
toInt : Ctx.Context -> String -> String -> ( Ctx.Context, List MlirOp )
toInt ctx resultVar s =
    let
        ( shape, e1 ) =
            E.op1 "eco.string.shape" [ ( s, Types.ecoValue ) ] I32 [] (E.begin ctx)

        ( one32, e2 ) =
            E.constI32 1 e1

        ( two32, e3 ) =
            E.constI32 2 e2

        ( shape1, e4 ) =
            E.arith "arith.subi" shape one32 I32 e3

        ( isFlat, e5 ) =
            E.op1 "arith.cmpi" [ ( shape1, I32 ), ( two32, I32 ) ] I1 [ ( "predicate", IntAttr (Just I64) 6 ) ] e4

        ( n, e6 ) =
            lengthOf s e5

        ( one, e7 ) =
            E.constI64 1 e6

        ( eighteen, e8 ) =
            E.constI64 18 e7

        ( n1, e9 ) =
            E.arith "arith.subi" n one I64 e8

        ( short, e10 ) =
            E.op1 "arith.cmpi" [ ( n1, I64 ), ( eighteen, I64 ) ] I1 [ ( "predicate", IntAttr (Just I64) 6 ) ] e9

        ( inline, e11 ) =
            E.arith "arith.andi" isFlat short I1 e10

        parse ct e0 =
            let
                ( c, ea ) =
                    cursorOver s ct e0

                ( zero, eb ) =
                    E.constI64 0 ea

                ( u0, ec ) =
                    unitAt s c zero ct eb

                ( minus, ed ) =
                    E.constI64 45 ec

                ( plus, ee ) =
                    E.constI64 43 ed

                ( neg, ef ) =
                    E.cmpI 0 u0 minus ee

                ( pos, eg ) =
                    E.cmpI 0 u0 plus ef

                ( signed, eh ) =
                    E.arith "arith.ori" neg pos I1 eg

                ( start, ei ) =
                    E.op1 "arith.extui" [ ( signed, I1 ) ] I64 [] eh

                ( true, ej ) =
                    boolConst 1 ei

                ( outs, ek ) =
                    E.whileLoop [ ( start, I64 ), ( zero, I64 ), ( true, I1 ) ]
                        (\args e ->
                            case args of
                                [ i, _, good ] ->
                                    let
                                        ( more, e_ ) =
                                            E.cmpI 2 i n e
                                    in
                                    E.arith "arith.andi" good more I1 e_

                                _ ->
                                    boolConst 0 e
                        )
                        (\args e ->
                            case args of
                                [ i, acc, _ ] ->
                                    let
                                        ( u, l4 ) =
                                            unitAt s c i ct e

                                        ( k48, l5 ) =
                                            E.constI64 48 l4

                                        ( d, l6 ) =
                                            E.arith "arith.subi" u k48 I64 l5

                                        ( ten, l7 ) =
                                            E.constI64 10 l6

                                        ( isDigit, l8 ) =
                                            E.op1 "arith.cmpi" [ ( d, I64 ), ( ten, I64 ) ] I1 [ ( "predicate", IntAttr (Just I64) 6 ) ] l7

                                        ( acc10, l9 ) =
                                            E.arith "arith.muli" acc ten I64 l8

                                        ( acc1, l10 ) =
                                            E.arith "arith.addi" acc10 d I64 l9

                                        ( one_, l11 ) =
                                            E.constI64 1 l10

                                        ( next, l12 ) =
                                            E.arith "arith.addi" i one_ I64 l11
                                    in
                                    ( [ next, acc1, isDigit ], l12 )

                                _ ->
                                    ( args, e )
                        )
                        ej
            in
            case outs of
                [ _, acc, good ] ->
                    let
                        ( hasDigit, el ) =
                            E.cmpI 2 start n ek

                        ( valid, em ) =
                            E.arith "arith.andi" good hasDigit I1 el

                        ( negated, en ) =
                            E.arith "arith.subi" zero acc I64 em

                        ( value, eo ) =
                            E.select neg negated acc I64 en
                    in
                    E.ifThenElse valid
                        Types.ecoValue
                        (\e ->
                            let
                                ( v, e_ ) =
                                    E.fresh e

                                ( cx, o ) =
                                    Ops.ecoConstructCustom e_.ctx v 0 "Just" [ ( value, I64, 1 ) ]
                            in
                            ( v, { ctx = cx, ops = o :: e_.ops } )
                        )
                        (\e ->
                            let
                                ( v, e_ ) =
                                    E.fresh e

                                ( cx, o ) =
                                    Ops.ecoConstantNothing e_.ctx v
                            in
                            ( v, { ctx = cx, ops = o :: e_.ops } )
                        )
                        eo

                _ ->
                    ( zero, ek )
    in
    E.ifThenElseTo resultVar
        inline
        Types.ecoValue
        (byWidth s Types.ecoValue parse)
        (kernelCall "Elm_Kernel_String_toInt" [ ( s, Types.ecoValue ) ] Types.ecoValue)
        e11
        |> E.done


{-| `String.cons c s`. When `c` is ASCII, `s` is the Empty constant or a UTF-8
form, and the result is shorter than 32 units (so `StringOps::cons` composes no
hash), a new UTF-8 String of `c` and the bytes of `s`, as `StringOps::cons`'s
UTF-8 branch builds it; otherwise the kernel is called.
-}
cons : Ctx.Context -> String -> String -> String -> ( Ctx.Context, List MlirOp )
cons ctx resultVar c s =
    let
        ( shape, e1 ) =
            E.op1 "eco.string.shape" [ ( s, Types.ecoValue ) ] I32 [] (E.begin ctx)

        ( two32, e2 ) =
            E.constI32 2 e1

        ( u8OrEmpty, e3 ) =
            E.op1 "arith.cmpi" [ ( shape, I32 ), ( two32, I32 ) ] I1 [ ( "predicate", IntAttr (Just I64) 6 ) ] e2

        ( k80, e4 ) =
            E.constI32 0x80 e3

        ( ascii, e5 ) =
            E.op1 "arith.cmpi" [ ( c, Types.ecoChar ), ( k80, Types.ecoChar ) ] I1 [ ( "predicate", IntAttr (Just I64) 6 ) ] e4

        ( n, e6 ) =
            lengthOf s e5

        ( k31, e7 ) =
            E.constI64 31 e6

        ( short, e8 ) =
            E.cmpI 2 n k31 e7

        ( ok1, e9 ) =
            E.arith "arith.andi" u8OrEmpty ascii I1 e8

        ( ok2, e10a ) =
            E.arith "arith.andi" ok1 short I1 e9

        -- A UTF-8 String is built only when UTF-8 Strings are enabled (plans/native-vs-js-gaps.md N6).
        ( utf8On, e10b ) =
            E.op1 "eco.string.utf8_enabled" [] I1 [] e10a

        ( inline, e10 ) =
            E.arith "arith.andi" ok2 utf8On I1 e10b

        ct =
            cursorType "u8"

        build e0 =
            let
                ( one, ea ) =
                    E.constI64 1 e0

                ( total, eb ) =
                    E.arith "arith.addi" n one I64 ea

                ( t32, ec ) =
                    E.truncI32 total eb

                ( out, ed ) =
                    E.fresh ec

                ( oc, ee ) =
                    E.fresh ed

                -- At most 31 bytes, UTF-8 Strings enabled: allocated inline (eco.small_u8, N6).
                ef =
                    E.op "eco.span.alloc" [ ( t32, I32 ) ] [ ( out, Types.ecoValue ), ( oc, ct ) ] [ ( "eco.small_u8", UnitAttr ) ] ee

                ( c64, eg ) =
                    E.op1 "arith.extui" [ ( c, Types.ecoChar ) ] I64 [] ef

                ( oc1, eh ) =
                    E.op1 "eco.span.write" [ ( out, Types.ecoValue ), ( oc, ct ), ( c64, I64 ) ] ct [] eg

                ( zero, ei ) =
                    E.constI64 0 eh

                ( hasTail, ej ) =
                    E.cmpI 4 n zero ei

                -- `s` is a UTF-8 form exactly when it is not empty: only then
                -- is there a cursor to copy from.
                ( _, ek ) =
                    E.ifThenElse hasTail
                        Types.ecoValue
                        (\e ->
                            let
                                ( ic, e_ ) =
                                    cursorOver s ct e

                                ( oc2, e__ ) =
                                    E.fresh e_

                                ( ic2, e___ ) =
                                    E.fresh e__
                            in
                            ( out
                            , E.op "eco.span.copy"
                                [ ( out, Types.ecoValue ), ( oc1, ct ), ( s, Types.ecoValue ), ( ic, ct ), ( n, I64 ) ]
                                [ ( oc2, ct ), ( ic2, ct ) ]
                                []
                                e___
                            )
                        )
                        (\e -> ( out, e ))
                        ej

                el =
                    E.op "eco.span.finish" [ ( out, Types.ecoValue ), ( oc1, ct ) ] [] [] ek
            in
            ( out, el )

        -- An ASCII Char consed onto the empty String (String.fromChar): the runtime's shared one-unit String
        -- when it has one (P8.2), else `build`.
        buildOrShared be =
            let
                ( noUnits, ba ) =
                    E.constI64 0 be

                ( alone, bb ) =
                    E.cmpI 0 n noUnits ba

                shared se =
                    let
                        ( c64u, sa ) =
                            E.op1 "arith.extui" [ ( c, Types.ecoChar ) ] I64 [] se
                    in
                    sharedOr c64u build sa
            in
            E.ifThenElse alone Types.ecoValue shared build bb
    in
    E.ifThenElseTo resultVar
        inline
        Types.ecoValue
        buildOrShared
        (kernelCall "Elm_Kernel_String_cons" [ ( c, Types.ecoChar ), ( s, Types.ecoValue ) ] Types.ecoValue)
        e10
        |> E.done


{-| The runtime's shared one-unit String of the ASCII code `u` (an i64 below 128, `eco.string.ascii_unit`,
plans/native-perf-gaps-from-jvm-study.md P8.2), or what `orElse` builds when the runtime keeps none (the op
gives the Empty constant then).
-}
sharedOr : String -> (Emit -> ( String, Emit )) -> Emit -> ( String, Emit )
sharedOr u orElse e0 =
    let
        ( w, ea ) =
            E.op1 "eco.string.ascii_unit" [ ( u, I64 ) ] Types.ecoValue [] e0

        ( missing, eb ) =
            E.op1 "eco.is_word"
                [ ( w, Types.ecoValue ) ]
                I1
                [ ( "constant", IntAttr Nothing 2 ), ( "index", IntAttr Nothing 0 ) ]
                ea
    in
    E.ifThenElse missing Types.ecoValue orElse (\e -> ( w, e )) eb


{-| `a ++ b` on two Strings. When both are UTF-8 forms (`eco.string.shape` 1, so
neither is empty) of at most 31 bytes together and UTF-8 Strings are enabled, a
new UTF-8 leaf allocated inline (`eco.small_u8`) holding `a`'s bytes then `b`'s
(plans/native-vs-js-gaps-2.md M3), as `StringOps::append` would build it: a
UTF-8 copy, with no hash slot under 32 units (HEAP\_088). Anything else is
`eco.string.append`, the runtime's `StringOps::append`.
-}
append : Ctx.Context -> String -> String -> String -> ( Ctx.Context, List MlirOp )
append ctx resultVar a b =
    let
        ( aU8, e1 ) =
            shapeIs 1 a (E.begin ctx)

        ( bU8, e2 ) =
            shapeIs 1 b e1

        ( na, e3 ) =
            lengthOf a e2

        ( nb, e4 ) =
            lengthOf b e3

        ( total, e5 ) =
            E.arith "arith.addi" na nb I64 e4

        ( k31, e6 ) =
            E.constI64 31 e5

        ( zero, e7 ) =
            E.constI64 0 e6

        ( short, e8 ) =
            E.cmpI 3 total k31 e7

        ( some, e9 ) =
            E.cmpI 4 total zero e8

        ( both, e10 ) =
            E.arith "arith.andi" aU8 bU8 I1 e9

        ( sized, e11 ) =
            E.arith "arith.andi" short some I1 e10

        ( ok, e12 ) =
            E.arith "arith.andi" both sized I1 e11

        ( utf8On, e13 ) =
            E.op1 "eco.string.utf8_enabled" [] I1 [] e12

        ( inline, e14 ) =
            E.arith "arith.andi" ok utf8On I1 e13

        ct =
            cursorType "u8"

        build e0 =
            let
                ( t32, ea ) =
                    E.truncI32 total e0

                ( out, eb ) =
                    E.fresh ea

                ( oc, ec ) =
                    E.fresh eb

                ed =
                    E.op "eco.span.alloc" [ ( t32, I32 ) ] [ ( out, Types.ecoValue ), ( oc, ct ) ] [ ( "eco.small_u8", UnitAttr ) ] ec

                -- The cursors over `a` and `b` are made after the allocation, which may collect.
                ( ca, ee ) =
                    cursorOver a ct ed

                ( oc1, ef ) =
                    E.fresh ee

                ( ca1, eg ) =
                    E.fresh ef

                eh =
                    E.op "eco.span.copy"
                        [ ( out, Types.ecoValue ), ( oc, ct ), ( a, Types.ecoValue ), ( ca, ct ), ( na, I64 ) ]
                        [ ( oc1, ct ), ( ca1, ct ) ]
                        []
                        eg

                ( cb, ei ) =
                    cursorOver b ct eh

                ( oc2, ej ) =
                    E.fresh ei

                ( cb1, ek ) =
                    E.fresh ej

                el =
                    E.op "eco.span.copy"
                        [ ( out, Types.ecoValue ), ( oc1, ct ), ( b, Types.ecoValue ), ( cb, ct ), ( nb, I64 ) ]
                        [ ( oc2, ct ), ( cb1, ct ) ]
                        []
                        ek

                em =
                    E.op "eco.span.finish" [ ( out, Types.ecoValue ), ( oc2, ct ) ] [] [] el
            in
            ( out, em )

        call e0 =
            let
                ( v, e1_ ) =
                    E.fresh e0

                ( c, o ) =
                    Ops.ecoBinaryOp e1_.ctx "eco.string.append" v ( a, Types.ecoValue ) ( b, Types.ecoValue ) Types.ecoValue
            in
            ( v, { ctx = c, ops = o :: e1_.ops } )
    in
    E.ifThenElseTo resultVar inline Types.ecoValue build call e14
        |> E.done


{-| `Char.toUpper c`, or `Char.toLower c` when not `upper`: an ASCII Char by the
ASCII map, as `Char::toUpper` maps it, and any other the kernel's.
-}
charCase : Bool -> Ctx.Context -> String -> String -> ( Ctx.Context, List MlirOp )
charCase upper ctx resultVar c =
    let
        ( k80, e1 ) =
            E.constI32 0x80 (E.begin ctx)

        ( ascii, e2 ) =
            E.op1 "arith.cmpi" [ ( c, Types.ecoChar ), ( k80, Types.ecoChar ) ] I1 [ ( "predicate", IntAttr (Just I64) 6 ) ] e1
    in
    E.ifThenElseTo resultVar
        ascii
        Types.ecoChar
        (asciiCase upper Types.ecoChar c)
        (kernelCall
            (if upper then
                "Elm_Kernel_Char_toUpper"

             else
                "Elm_Kernel_Char_toLower"
            )
            [ ( c, Types.ecoChar ) ]
            Types.ecoChar
        )
        e2
        |> E.done



-- ====== PIECES ======


{-| The ASCII code `u`, an integer of type `ty`, in upper case (`a`-`z` less
32) or, when not `upper`, in lower case (`A`-`Z` plus 32); any other code as it
is.
-}
asciiCase : Bool -> MlirType -> String -> Emit -> ( String, Emit )
asciiCase upper ty u e0 =
    let
        konst k e =
            let
                ( v, e_ ) =
                    E.fresh e
            in
            ( v, E.op "arith.constant" [] [ ( v, ty ) ] [ ( "value", IntAttr (Just ty) k ) ] e_ )

        ( first, e1 ) =
            konst
                (if upper then
                    97

                 else
                    65
                )
                e0

        ( d, e2 ) =
            E.arith "arith.subi" u first ty e1

        ( k26, e3 ) =
            konst 26 e2

        ( isLetter, e4 ) =
            E.op1 "arith.cmpi" [ ( d, ty ), ( k26, ty ) ] I1 [ ( "predicate", IntAttr (Just I64) 6 ) ] e3

        ( k32, e5 ) =
            konst 32 e4

        ( flipped, e6 ) =
            E.arith
                (if upper then
                    "arith.subi"

                 else
                    "arith.addi"
                )
                u
                k32
                ty
                e5
    in
    E.select isLetter flipped u ty e6


{-| A call of the kernel `name` on `operands`, giving a `resultType`.
-}
kernelCall : String -> List ( String, MlirType ) -> MlirType -> Emit -> ( String, Emit )
kernelCall name operands resultType e0 =
    let
        ( v, e1 ) =
            E.fresh e0

        ( c, o ) =
            Ops.ecoCallNamed e1.ctx v name operands resultType
    in
    ( v, { ctx = c, ops = o :: e1.ops } )


{-| Whether `a` or `b` is a rope (`eco.string.shape` 3).
-}
eitherRope : String -> String -> Emit -> ( String, Emit )
eitherRope a b e0 =
    let
        ( ra, e1 ) =
            shapeIs 3 a e0

        ( rb, e2 ) =
            shapeIs 3 b e1
    in
    E.arith "arith.ori" ra rb I1 e2


{-| Whether `eco.string.shape s` is `k`.
-}
shapeIs : Int -> String -> Emit -> ( String, Emit )
shapeIs k s e0 =
    let
        ( shape, e1 ) =
            E.op1 "eco.string.shape" [ ( s, Types.ecoValue ) ] I32 [] e0

        ( kv, e2 ) =
            E.constI32 k e1
    in
    E.op1 "arith.cmpi" [ ( shape, I32 ), ( kv, I32 ) ] I1 [ ( "predicate", IntAttr (Just I64) 0 ) ] e2


boolConst : Int -> Emit -> ( String, Emit )
boolConst v =
    E.op1 "arith.constant" [] I1 [ ( "value", IntAttr (Just I1) v ) ]


{-| Runs `body` with a cursor type of `s`'s width in each branch of an `scf.if`
on `eco.string.width s`, each yielding one value of type `ty`.
-}
byWidth : String -> MlirType -> (MlirType -> Emit -> ( String, Emit )) -> Emit -> ( String, Emit )
byWidth s ty body e0 =
    let
        ( isU16, e1 ) =
            widthOf s e0
    in
    E.ifThenElse isU16 ty (body (cursorType "u16")) (body (cursorType "u8")) e1


{-| The unit at position `pos` (i64) of the String `s`, through the cursor `c` at
its start, as an i64.
-}
unitAt : String -> String -> String -> MlirType -> Emit -> ( String, Emit )
unitAt s c pos ct e0 =
    let
        ( c1, e1 ) =
            E.op1 "eco.span.advance" [ ( c, ct ), ( pos, I64 ) ] ct [] e0

        ( u, e2 ) =
            E.fresh e1

        ( rest, e3 ) =
            E.fresh e2
    in
    ( u, E.op "eco.span.read" [ ( s, Types.ecoValue ), ( c1, ct ) ] [ ( u, I64 ), ( rest, ct ) ] [] e3 )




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
