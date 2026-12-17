module Compiler.Monomorphize.LargeIntLiteralAtFloatTest exposing (suite)

{-| Tests that monomorphization gives an integer literal at type `Float` its
exact value, correctly rounded, and at type `Int` its digits modulo 2^64
(plans/eco-0.3.0-elm-exp-issue-fixes.md F3, decision D1), in both engines.

The fixture's `poly` is `9223372036854775808` with type `number`, used once at
`Float` and once at `Int`; `big` is `18446744073709551615` annotated `Float`
(2^64 - 1, which rounds to 2^64 and wraps to -1); and `9007199254740995`
(2^53 + 3, rounding to 2^53 + 4) and `18446744073709555712` (2^64 + 4096,
exact as a Float, wrapping to the Int 4096) are used at `Float` directly. The literal's
type is known only per specialisation (MONO\_028), which is where its value is
chosen.

Each test collects every `MonoLiteral` of the graph and checks that the
correctly rounded Floats 2^63, 2^64, 2^53 + 4 and 2^64 + 4096 and the Int -2^63
are there, and that the wrapped values as Floats (-2^63, -1, 4096) are not. Before the fix the
Float uses were `toFloat` of the wrapped Int.

-}

import Array
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.IR.Source as Src
import Compiler.Parse.Module as Parse
import Expect
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


source : String
source =
    """module Test exposing (..)

import Basics exposing (..)


poly =
    9223372036854775808


big : Float
big =
    18446744073709551615


testValue : ( Float, Int, ( Float, Float, Float ) )
testValue =
    ( poly, poly, ( big, 9007199254740995, 18446744073709555712 ) )
"""


{-| Every literal in the graph.
-}
literals : Mono.MonoGraph -> List Mono.Literal
literals (Mono.MonoGraph g) =
    let
        visit sub acc =
            case sub of
                Mono.MonoLiteral lit _ ->
                    lit :: acc

                _ ->
                    acc
    in
    Array.foldl
        (\maybeNode acc ->
            case maybeNode of
                Just (Mono.MonoDefine e _) ->
                    MonoTraverse.foldExpr visit acc e

                Just (Mono.MonoTailFunc _ e _) ->
                    MonoTraverse.foldExpr visit acc e

                _ ->
                    acc
        )
        []
        g.nodes


twoTo63 : Float
twoTo63 =
    9.223372036854775808e18


problems : List Mono.Literal -> List String
problems found =
    let
        want description lit =
            if List.member lit found then
                Nothing

            else
                Just ("missing " ++ description)

        forbid description lit =
            if List.member lit found then
                Just ("present: " ++ description)

            else
                Nothing
    in
    List.filterMap identity
        [ want "LFloat 2^63 (poly at Float)" (Mono.LFloat twoTo63)
        , want "LInt -2^63 (poly at Int, D1)" (Mono.LInt (-4611686018427387904 * 2))
        , want "LFloat 2^64 (big)" (Mono.LFloat (twoTo63 * 2))
        , want "LFloat 2^53 + 4" (Mono.LFloat 9007199254740996)
        , want "LFloat 2^64 + 4096" (Mono.LFloat 1.8446744073709555712e19)
        , forbid "LFloat -2^63 (wrapped poly at Float)" (Mono.LFloat -twoTo63)
        , forbid "LFloat 4096 (wrapped 2^64 + 4096)" (Mono.LFloat 4096)
        , forbid "LFloat -1 (wrapped big)" (Mono.LFloat -1)
        ]


check : (Src.Module -> Result String Mono.MonoGraph) -> () -> Expect.Expectation
check run _ =
    case Parse.fromByteString (Parse.Package Pkg.core) source of
        Err _ ->
            Expect.fail "fixture does not parse"

        Ok m ->
            case run m of
                Err e ->
                    Expect.fail ("fixture does not compile: " ++ e)

                Ok graph ->
                    Expect.equal [] (problems (literals graph))


suite : Test
suite =
    Test.describe "integer literals at Float are exact after monomorphization"
        [ Test.test "solver engine (default)" (check (Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) >> Result.map .monoGraph))
        , Test.test "substitution engine" (check (Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.stage5Config) >> Result.map .monoGraph))
        ]
