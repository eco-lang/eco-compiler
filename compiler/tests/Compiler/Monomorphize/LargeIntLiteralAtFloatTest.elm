module Compiler.Monomorphize.LargeIntLiteralAtFloatTest exposing (suite)

{-| Tests that an integer literal too large for an `Int`, or for a `Float` to hold
exactly, gets the right value when monomorphization fixes its type. At `Float` that is
the literal's own value, correctly rounded. At `Int` it is the value modulo 2^64, as a
signed number. Converting the wrapped `Int` to a `Float` would give 2^63 as -2^63.

The fixture's literals are:

  - 2^63, in `poly` of type `number`, used once at `Float` and once at `Int`;
  - 2^64 - 1, in `big` at `Float`, which rounds to 2^64 and wraps to -1;
  - 2^53 + 3 at `Float`, which rounds to 2^53 + 4;
  - 2^64 + 4096 at `Float`, which is exact, and wraps to 4096.

Each test, one for the solver engine and one for the substitution engine, looks at the
literals of the graph. The Floats 2^63, 2^64, 2^53 + 4 and 2^64 + 4096 and the Int
-2^63 must be there, and the Floats -2^63, -1 and 4096 must not.

Among what is not tested: a literal that is negated, and a literal whose wrapped value
the host of the compiler cannot hold exactly, whose use at `Int` stops the compile.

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


{-| The program with the four literals.
-}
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


{-| Returns the literals in the bodies of the graph's definitions and tail-recursive
functions.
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


{-| 2^63 as a `Float`.
-}
twoTo63 : Float
twoTo63 =
    9.223372036854775808e18


{-| Returns a line for each expected literal that is not in `found` and for each
wrapped value that is there as a `Float`.
-}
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


{-| Parses `source`, compiles it with `run` and checks that the graph's literals have
no `problems`.
-}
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


{-| One test for each monomorphization engine.
-}
suite : Test
suite =
    Test.describe "integer literals at Float are exact after monomorphization"
        [ Test.test "solver engine (default)" (check (Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) >> Result.map .monoGraph))
        , Test.test "substitution engine" (check (Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.stage5Config) >> Result.map .monoGraph))
        ]
