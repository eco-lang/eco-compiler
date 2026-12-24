module TestLogic.MonoOpt.FingerprintCoverageTest exposing (suite)

{-| Checks `Compiler.MonoOpt.AbiCloning.instanceFingerprint` on every closure
of every program in the standard catalogue after global optimization, so that
the fingerprint is rendered for the closure bodies and call stamps real
programs produce.

ABI cloning compares fingerprints only when one member has two instances in one
layout group, a copy the post-monomorphization inliner rarely leaves, so
without this test much of the renderer would hardly run on catalogue programs.
Taking the closures after global optimization means their calls carry the
stamps ABI cloning gives them (closure kinds, capture ABIs, fast evaluators),
which the fingerprint renders.

For each program, `TestLogic.TestPipeline.runToGlobalOpt` must succeed, and for
each closure found anywhere in the optimized graph's nodes, the fingerprint of
the closure must equal the fingerprint of the same closure with its own lambda
id moved to another home module, the uid kept. The fingerprint leaves out the
home module of lambda ids, and numbers the ids of the closures it renders in
order of first appearance, looking them up by uid, so references to the closure
from inside its own body (a self-recursive call's stamp) still match. Replacing
the uid alone could change the fingerprint: such a reference would then name an
id the closure no longer has. The programs are those
`SourceIR.Suite.StandardTestSuites.expectSuite` supplies.

Among what is not tested: that closures with different code render
differently, and copies whose ids differ in uid, which would need the
references to them renumbered as well.

-}

import Array
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.IR.Source as Src
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Expect exposing (Expectation)
import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The catalogue, under a label that contains "coverage run" so that the
coverage loop's quick run includes it.
-}
suite : Test
suite =
    Test.describe "Closure fingerprints (coverage run)"
        [ StandardTestSuites.expectSuite expectCopyInvariant "fingerprints ignore the home of a closure's id" ]


{-| Passes when `srcModule` goes through global optimization and every
closure's fingerprint is unchanged when its lambda id moves to another home
module. Otherwise fails with the pipeline's message, or with the fingerprint text
of one closure for which they differ.
-}
expectCopyInvariant : Src.Module -> Expectation
expectCopyInvariant srcModule =
    case Pipeline.runToGlobalOpt srcModule of
        Err message ->
            Expect.fail message

        Ok artifacts ->
            let
                (Mono.MonoGraph graph) =
                    artifacts.optimizedMonoGraph

                closures =
                    Array.foldl
                        (\maybeNode acc ->
                            case maybeNode of
                                Just node ->
                                    List.foldl (\e a -> MonoTraverse.foldExprAccFirst collect a e) acc (nodeExprs node)

                                Nothing ->
                                    acc
                        )
                        []
                        graph.nodes

                mismatches =
                    List.filter
                        (\( info, body ) ->
                            AbiCloning.instanceFingerprint info body
                                /= AbiCloning.instanceFingerprint { info | lambdaId = freshId info.lambdaId } body
                        )
                        closures
            in
            case mismatches of
                [] ->
                    Expect.pass

                ( info, body ) :: _ ->
                    Expect.fail ("fingerprint depends on the home of the closure's id: " ++ (AbiCloning.instanceFingerprint info body).text)


{-| Adds `expr` to the list when it is a closure.
-}
collect : List ( Mono.ClosureInfo, Mono.MonoExpr ) -> Mono.MonoExpr -> List ( Mono.ClosureInfo, Mono.MonoExpr )
collect acc expr =
    case expr of
        Mono.MonoClosure info body _ ->
            ( info, body ) :: acc

        _ ->
            acc


{-| Returns the expression a node holds, in a list, or no expression for a node
kind that has none.
-}
nodeExprs : Mono.MonoNode -> List Mono.MonoExpr
nodeExprs node =
    case node of
        Mono.MonoDefine expr _ ->
            [ expr ]

        Mono.MonoTailFunc _ expr _ ->
            [ expr ]

        Mono.MonoPortIncoming expr _ ->
            [ expr ]

        Mono.MonoPortOutgoing expr _ ->
            [ expr ]

        _ ->
            []


{-| Returns the lambda id with the same uid in a made-up home module.
-}
freshId : Mono.LambdaId -> Mono.LambdaId
freshId (Mono.AnonymousLambda _ uid) =
    Mono.AnonymousLambda (ModuleName.Canonical ( "eco", "elsewhere" ) "Elsewhere") uid
