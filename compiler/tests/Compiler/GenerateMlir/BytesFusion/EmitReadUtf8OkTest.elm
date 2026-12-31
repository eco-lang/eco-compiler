module Compiler.GenerateMlir.BytesFusion.EmitReadUtf8OkTest exposing (suite)

{-| Checks that the emitter of fused bytes decoders uses the validity result of a
UTF-8 read, without which a decoder would give `Just` a string for invalid UTF-8.

`eco.string.utf8_decode` has three results: the string, the advanced cursor and `ok`,
an `i1` that is false when the bytes are not valid UTF-8. The `eco.span.require`
before it checks only that enough bytes remain, so it does not catch invalid ones.
The tests call `Emit.emitFusedDecoder` directly, with hand-built decoder operations
of `Compiler.GenerateMlir.BytesFusion.LoopIR` and a stub expression compiler.

  - `ReadUtf8` with its length given by an expression: the emitted ops contain an
    `eco.string.utf8_decode`, and the third result of each one is an operand of some
    op.
  - `ReadUtf8Var` with its length read earlier by `ReadU8`: the same assertion.

Among what is not tested: which op consumes `ok`, or that it makes the decoder
return `Nothing`; the emitted MLIR is not run.

-}

import Compiler.GenerateMlir.BytesFusion.Emit as Emit
import Compiler.GenerateMlir.BytesFusion.LoopIR as IR
import Compiler.GenerateMlir.Context as Context exposing (Context)
import Compiler.GenerateMlir.Ops as Ops
import Compiler.GenerateMlir.TablesRun as TablesRun
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Expect exposing (Expectation)
import Mlir.Mlir exposing (MlirOp, MlirRegion(..), MlirType(..))
import OrderedDict
import Test exposing (Test)


{-| The two tests, one per UTF-8 read operation.
-}
suite : Test
suite =
    Test.describe "SD-23: fused eco.string.utf8_decode validity flag is used"
        [ Test.test "ReadUtf8 (length from an expression): ok result is consumed" <|
            \_ ->
                expectOkUsed
                    { body = [ IR.ReadUtf8 "c" (Mono.MonoLiteral (Mono.LInt 3) Mono.MInt) "s" ]
                    , result = "s"
                    }
        , Test.test "ReadUtf8Var (length from an earlier read): ok result is consumed" <|
            \_ ->
                expectOkUsed
                    { body =
                        [ IR.ReadU8 "c" "n"
                        , IR.ReadUtf8Var "c" "n" "s"
                        ]
                    , result = "s"
                    }
        ]


{-| A stand-in expression compiler that compiles every expression to the `i64`
constant 3.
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


{-| Emits a fused decoder for `program` and passes if it contains at least one
`eco.string.utf8_decode` and the third result of every one is an operand of some
emitted op, at any nesting depth. Otherwise it fails, naming each unused result, or
`<no ok result>` for a read with fewer than three results.
-}
expectOkUsed : IR.DecoderProgram -> Expectation
expectOkUsed program =
    let
        ( ops, _, _ ) =
            Emit.emitFusedDecoder Nothing stubCompile freshContext "%bytes" program

        all =
            List.concatMap flatten ops

        reads =
            List.filter (\o -> o.name == "eco.string.utf8_decode") all

        used =
            List.concatMap .operands all
    in
    case reads of
        [] ->
            Expect.fail "no eco.string.utf8_decode emitted"

        _ ->
            let
                unused =
                    List.filterMap
                        (\o ->
                            case List.drop 2 o.results of
                                ( okVar, _ ) :: _ ->
                                    if List.member okVar used then
                                        Nothing

                                    else
                                        Just okVar

                                [] ->
                                    Just "<no ok result>"
                        )
                        reads
            in
            if List.isEmpty unused then
                Expect.pass

            else
                Expect.fail
                    ("SD-23: the ok (UTF-8 validity) result of eco.string.utf8_decode is never used, "
                        ++ "so invalid UTF-8 decodes to Just: "
                        ++ String.join ", " unused
                    )


{-| Returns `op` followed by every op nested in its regions, depth first.
-}
flatten : MlirOp -> List MlirOp
flatten op =
    op :: List.concatMap flattenRegion op.regions


{-| Returns every op in a region, nested ones included, entry block first and
each block's terminator after its body.
-}
flattenRegion : MlirRegion -> List MlirOp
flattenRegion (MlirRegion r) =
    let
        blockOps b =
            List.concatMap flatten (b.body ++ [ b.terminator ])
    in
    blockOps r.entry ++ List.concatMap (\( _, b ) -> blockOps b) (OrderedDict.toList r.blocks)
