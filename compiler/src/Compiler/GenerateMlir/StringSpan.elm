module Compiler.GenerateMlir.StringSpan exposing (length, sub, reverse, affix, stringCase, toInt, cons, charCase, append)

{-| Some of what the `String` kernel does to a short flat String can be done in compiled
code, without a call into the runtime. This module emits ops for some of its
functions, and for `Char.toUpper`, `Char.toLower` and `++` on Strings. Inputs that
the ops do not handle inline are left to the runtime.

Each exposed function emits the ops for one operation, binds the result to
`resultVar`, and returns the ops in order with the context after them.

What can be done inline depends on how the String is held. It can be the Empty
constant, a UTF-8 form, which holds only ASCII, a flat UTF-16 form, or a rope,
which joins other Strings and has no units of its own. `eco.string.shape` gives
these as 0, 1, 2 and 3. Lengths and positions count UTF-16 units, and in a UTF-8
form a unit is one byte.

A _cursor_ is a position in a String, typed by the width of the units it reads,
`u8` or `u16`. Code that reads units of either width is emitted separately for each.
A rope counts as `u16`. A cursor over one is used here only for `eco.span.extract`
and `eco.span.view`, which have the runtime cut the range out.

Allocating can start a collection, which can move a String. Where the ops here fill
a new String, they make the cursor over the source after the allocation.

@docs length, sub, reverse

The next functions test for the inputs they handle inline. The other inputs go to
the kernel function, or for `append` to the op `eco.string.append`.

@docs affix, stringCase, toInt, cons, charCase, append

-}

import Compiler.GenerateMlir.Context as Ctx
import Compiler.GenerateMlir.Ops as Ops
import Compiler.GenerateMlir.SpanEmit as E exposing (Emit)
import Compiler.GenerateMlir.Types as Types
import Mlir.Mlir exposing (MlirAttr(..), MlirOp, MlirType(..))



-- ====== THE INTRINSICS ======


{-| Emits `String.length s`: the length in UTF-16 units, as an `i64`.
-}
length : Ctx.Context -> String -> String -> ( Ctx.Context, List MlirOp )
length ctx resultVar s =
    E.begin ctx
        |> E.op "eco.span.length"
            [ ( s, Types.ecoValue ) ]
            [ ( resultVar, I64 ) ]
            [ ( "family", stringFamily ), ( "published", UnitAttr ) ]
        |> E.done


{-| Emits `String.slice start end s`. A negative index counts from the end, and both are
then kept within `0` and the length. An empty range gives the Empty constant, and
the whole range gives `s` itself.

Any other range is copied when it is at most `tinyLimit` units long, and shares the
units of `s` when it is longer. A shared range of a flat String is made inline. So
is a copy of at most 31 units from a UTF-8 form, while UTF-8 Strings are enabled,
and it has a slot to keep its hash in. A copy of one unit is then the runtime's
shared String for that unit, if the runtime keeps one. The other cases are left to
the runtime.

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

        -- Copies `n` bytes, 1 to 31, of a UTF-8 form. `eco.small_u8` allocates the leaf inline.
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


{-| Emits `String.reverse s`, as the one op `eco.string.reverse`.
-}
reverse : Ctx.Context -> String -> String -> ( Ctx.Context, List MlirOp )
reverse ctx resultVar s =
    E.begin ctx
        |> E.op "eco.string.reverse" [ ( s, Types.ecoValue ) ] [ ( resultVar, Types.ecoValue ) ] []
        |> E.done



-- ====== KERNELS WITH A FALLBACK ======


{-| Emits `String.startsWith p s`, or `String.endsWith p s` when `suffix`, as an `i1`.

No unit is read when `p` is longer than `s` or empty. Otherwise the units are
compared one at a time, which is meant for a short `p`: the kernel is called when
`p` is longer than 32 units, or when either String is a rope.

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


{-| The length, in UTF-16 units, of the longest affix that `affix` compares inline.
-}
affixInlineLimit : Int
affixInlineLimit =
    32


{-| Emits `String.toUpper s`, or `String.toLower s` when not `upper`.

A UTF-8 form that is not empty is mapped inline to a new one of the same length. It
holds only ASCII, so only the letters `a` to `z`, or `A` to `Z`, change. The kernel
is called for any other String.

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


{-| Emits `String.toInt s`.

A flat String of 1 to 18 units is read inline, a length at which no value can
overflow 64 bits. It gives a `Just` when it is an optional `+` or `-` followed by at
least one digit and nothing else, and `Nothing` otherwise. The kernel is called for
the Empty constant, a rope and a longer String.

The inline `Just` is a heap object with its Int unboxed. It carries no
constructor-census id (`Compiler.GenerateMlir.CtorCensus`).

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


{-| Emits `String.cons c s`.

The result is built inline, as a UTF-8 form, when `c` is ASCII, `s` is the Empty
constant or a UTF-8 form, the result has at most 31 units and UTF-8 Strings are
enabled. When `s` is empty it is then the runtime's shared String for `c`, if the
runtime keeps one. The kernel is called for other inputs.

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

        -- `eco.small_u8` and `eco.string.ascii_unit` may be used only with UTF-8 Strings enabled.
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

                -- `eco.small_u8` allocates a leaf of 1 to 31 bytes inline.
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

                -- An empty `s` has nothing to copy, and can be the Empty constant.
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


{-| Emits the String of one ASCII unit that the runtime keeps to share, for the code
`u`, an `i64` below 128, or what `orElse` emits when the runtime keeps none.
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


{-| Emits `a ++ b` on two Strings.

When both are UTF-8 forms, of 1 to 31 units together, and UTF-8 Strings are
enabled, the units of both are copied inline into a new UTF-8 form. Any other pair
goes to `eco.string.append`.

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


{-| Emits `Char.toUpper c`, or `Char.toLower c` when not `upper`. An ASCII Char is mapped
inline, and the kernel is called for any other.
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


{-| Emits the ASCII code `u`, an integer of type `ty`, in upper case, or in lower case
when not `upper`. A code that is not a letter of the other case stays as it is.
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


{-| Emits a call of the kernel function with the symbol `name` on `operands`, with a
result of type `resultType`.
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


{-| Emits whether `a` or `b` is a rope, or both.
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


{-| Emits whether the `eco.string.shape` of `s` is `k`.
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


{-| Emits an `i1` constant: 0 for false and 1 for true.
-}
boolConst : Int -> Emit -> ( String, Emit )
boolConst v =
    E.op1 "arith.constant" [] I1 [ ( "value", IntAttr (Just I1) v ) ]


{-| Emits a branch on the width of `s`, with `body` in each arm. `body` is given the
type of a cursor of that arm's width and returns a value of type `ty`.
-}
byWidth : String -> MlirType -> (MlirType -> Emit -> ( String, Emit )) -> Emit -> ( String, Emit )
byWidth s ty body e0 =
    let
        ( isU16, e1 ) =
            widthOf s e0
    in
    E.ifThenElse isU16 ty (body (cursorType "u16")) (body (cursorType "u8")) e1


{-| Emits the read of the unit of the String `s` at `pos`, both the unit and `pos` as
`i64`. `c` is a cursor of type `ct` at the start of `s`. Nothing checks `pos`.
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




{-| Emits the index `i` of `String.slice` as a position from 0 to `len`. A negative `i`
counts from the end, and `zero` is a variable holding 0.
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


{-| Emits `opName`, which is `eco.span.extract` or `eco.span.view`, for the `n` units of
`s` at the cursor `c`, and returns the String it makes.
-}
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


{-| Emits the Empty constant, which is the empty String.
-}
emptyString : Emit -> ( String, Emit )
emptyString e0 =
    let
        ( v, e1 ) =
            E.fresh e0

        ( c, o ) =
            Ops.ecoConstantEmptyString e1.ctx v
    in
    ( v, { ctx = c, ops = o :: e1.ops } )


{-| Returns the type of a String cursor over units of width `elem`, which is `"u8"` or
`"u16"`.
-}
cursorType : String -> MlirType
cursorType elem =
    NamedStruct ("eco.span.cursor<string, " ++ elem ++ ">")


{-| The `family` attribute that tells `eco.span.length` it is given a String.
-}
stringFamily : MlirAttr
stringFamily =
    IntAttr (Just I32) 1


{-| Emits the length of the String `s` in UTF-16 units, as an `i64`.
-}
lengthOf : String -> Emit -> ( String, Emit )
lengthOf s =
    E.op1 "eco.span.length" [ ( s, Types.ecoValue ) ] I64 [ ( "family", stringFamily ), ( "published", UnitAttr ) ]


{-| Emits the width of `s` as an `i1`: true for a flat UTF-16 form and for a rope, false
for a UTF-8 form and for the Empty constant.
-}
widthOf : String -> Emit -> ( String, Emit )
widthOf s =
    E.op1 "eco.string.width" [ ( s, Types.ecoValue ) ] I1 []


{-| Emits a cursor of type `cursorTy` at the start of the String `s`.
-}
cursorOver : String -> MlirType -> Emit -> ( String, Emit )
cursorOver s cursorTy =
    E.op1 "eco.span.cursor" [ ( s, Types.ecoValue ) ] cursorTy [ ( "published", UnitAttr ) ]
