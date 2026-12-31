module Compiler.GenerateMlir.BytesFusion.EmitNullableResultTest exposing (suite)

{-| Checks the form of the `Maybe` that a fused bytes decoder gives.

A decoder can end in failure at many places, and each of them must give the `Nothing` of the form
that the result type has in the program. A place that was missed would give the empty constant,
which is `Just ""` where the type is nullable. The tests call `Emit.emitFusedDecoder` directly, on a
program with an operation of each kind that can fail.

  - Given a null word, the emitted ops build no `Just` and no empty constant, and each failure gives
    the null word.
  - Without one, they build one `Just` and no null word.

-}

import Compiler.GenerateMlir.BytesFusion.Emit as Emit
import Compiler.GenerateMlir.BytesFusion.LoopIR as IR
import Compiler.GenerateMlir.Context as Context exposing (Context)
import Compiler.GenerateMlir.Ops as Ops
import Compiler.GenerateMlir.TablesRun as TablesRun
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Expect
import Mlir.Mlir exposing (MlirOp, MlirRegion(..), MlirType(..))
import OrderedDict
import Test exposing (Test, describe, test)


{-| A stand-in expression compiler that compiles every expression to the `i64` constant 3.
-}
stubCompile : Emit.ExprCompiler
stubCompile _ ctx =
    let
        ( v, ctx1 ) =
            Context.freshVar ctx

        ( ctx2, op ) =
            Ops.arithConstantInt ctx1 v 3
    in
    { ops = [ op ], resultVar = v, resultType = I64, ctx = ctx2 }


{-| A code generation context with empty tables and the default configuration.
-}
freshContext : Context
freshContext =
    Context.initContext (TablesRun.ofRegistry Registry.emptyRegistry) Mono.layoutMapEmpty


{-| Reads with a fixed and a computed length, both kinds of loop, and a `String` as the result.
-}
program : IR.DecoderProgram
program =
    { body =
        [ IR.ReadU8 "c" "n"
        , IR.ReadBytes "c" three "b1"
        , IR.ReadBytesVar "c" "n" "b2"
        , IR.ReadUtf8Var "c" "n" "s1"
        , IR.LoopDecodeList (IR.CountLiteral 2) "c" IR.RU8 IR.InReadOrder "l1"
        , IR.LoopSentinelDecodeList 0 "c" IR.RU8 IR.InReadOrder "l2"
        , IR.ReadUtf8 "c" three "s2"
        ]
    , result = "s2"
    }


three : Mono.MonoExpr
three =
    Mono.MonoLiteral (Mono.LInt 3) Mono.MInt


{-| The names of the ops emitted for `program`, at every depth, that build a `Maybe`.
-}
buildersWith : Maybe Mono.NullWord -> List String
buildersWith nullWord =
    let
        ( ops, _, _ ) =
            Emit.emitFusedDecoder nullWord stubCompile freshContext "%bytes" program
    in
    List.concatMap flatten ops
        |> List.map .name
        |> List.filter (\name -> List.member name [ "eco.construct.custom", "eco.constant", "eco.constant.spare" ])


{-| Returns `op` followed by every op nested in its regions, depth first.
-}
flatten : MlirOp -> List MlirOp
flatten op =
    let
        blockOps b =
            List.concatMap flatten (b.body ++ [ b.terminator ])
    in
    op :: List.concatMap (\(MlirRegion r) -> blockOps r.entry ++ List.concatMap (\( _, b ) -> blockOps b) (OrderedDict.toList r.blocks)) op.regions


count : String -> List String -> Int
count name names =
    List.length (List.filter ((==) name) names)


{-| The tests of the module docstring. The two loops each start their list with one `eco.constant`.
-}
suite : Test
suite =
    describe "The form of the Maybe of a fused decoder"
        [ test "a nullable result has the null word at each failure, and no Just" <|
            \_ ->
                let
                    names =
                        buildersWith (Just { nullCons = False, index = Mono.nullWordMaxIndex })
                in
                ( count "eco.construct.custom" names, count "eco.constant" names, count "eco.constant.spare" names )
                    |> Expect.equal ( 0, 2, failures )
        , test "an ordinary result has the empty constant at each failure, and one Just" <|
            \_ ->
                let
                    names =
                        buildersWith Nothing
                in
                ( count "eco.construct.custom" names, count "eco.constant" names, count "eco.constant.spare" names )
                    |> Expect.equal ( 1, 2 + failures, 0 )
        ]


{-| How often the decoder of `program` can fail: once for each operation, and once more for each of
the two texts, whose bytes may not be UTF-8.
-}
failures : Int
failures =
    9
