module Compiler.LocalOpt.Erased.ExpressionTest exposing (suite)

{-| A function that calls itself in tail position must be lowered to a `TailCall`, or its stack use
grows with the depth of the recursion while its results stay right. These tests check that
`Compiler.LocalOpt.Erased.Expression` keeps the body of a `let` in tail position when the `let`
holds recursive definitions.

Each fixture is a module with one top-level function, `count`, whose body is such a `let` with a
self call `count (n - 1)` in its last branch. The tests look for the text `TailCall` in the
printed nodes of the erased graph:

  - With two mutually recursive local functions, neither of which calls itself, the text is there.
    Only the self call of `count` can put it there.
  - With one self-recursive local function, the text is there. The local function's own self call
    is enough for that, so this test does not show that the call of `count` is a tail call.

-}

import Compiler.AST.SourceBuilder exposing (makeModule, unitExpr)
import Compiler.IR.Optimized as Opt
import Compiler.IR.Source as Src
import Compiler.LocalOpt.Erased.Module as ErasedOptimize
import Compiler.LocalOpt.Erased.Names as ErasedNames
import Compiler.Parse.Module as M
import Compiler.Reporting.Result as RResult
import Data.Map
import Expect
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The two tests the module docstring lists, the single-definition one first.
-}
suite : Test
suite =
    Test.describe "Regression: erased optimizeTail keeps tail position inside a multi-definition let rec"
        [ Test.test "control: single-definition let keeps the self tail call" <|
            \_ ->
                expectTailCall singleSource
        , Test.test "mutually recursive let: the self call in its body is a TailCall" <|
            \_ ->
                expectTailCall mutualSource
        ]


{-| A module whose `count` has a `let` with one local function, `go`, which calls itself.
-}
singleSource : String
singleSource =
    """module Test exposing (..)


count : Int -> Int
count n =
    let
        go k =
            if k == 0 then
                0

            else
                go (k - 1)
    in
    if n <= 0 then
        go n

    else
        count (n - 1)
"""


{-| A module whose `count` has a `let` with two local functions, `isEven` and `isOdd`, which call
each other.
-}
mutualSource : String
mutualSource =
    """module Test exposing (..)


count : Int -> Int
count n =
    let
        isEven k =
            if k == 0 then
                True

            else
                isOdd (k - 1)

        isOdd k =
            if k == 0 then
                False

            else
                isEven (k - 1)
    in
    if isEven n then
        0

    else
        count (n - 1)
"""


{-| Parses a module, giving it the imports of a `Compiler.AST.SourceBuilder` module in place of its
own.
-}
parse : String -> Result String Src.Module
parse source =
    case M.fromByteString M.Application source of
        Ok (Src.Module m) ->
            let
                (Src.Module template) =
                    makeModule "unused" unitExpr
            in
            Ok (Src.Module { m | imports = template.imports })

        Err _ ->
            Err "fixture failed to parse"


{-| Passes when the erased graph of `source` has a node whose printed form mentions `count` and one
such node contains `TailCall`.
-}
expectTailCall : String -> Expect.Expectation
expectTailCall source =
    case parse source |> Result.andThen Pipeline.runToTypeCheck of
        Err msg ->
            Expect.fail msg

        Ok { canonical, annotations } ->
            case RResult.run (ErasedOptimize.optimize annotations ErasedNames.emptyEnv canonical) of
                Err _ ->
                    Expect.fail "erased optimization failed"

                Ok (Opt.LocalGraph _ nodes _) ->
                    let
                        rendered =
                            Data.Map.foldl (\_ node acc -> Debug.toString node :: acc) [] nodes
                                |> List.filter (String.contains "count")
                                |> String.join "\n"
                    in
                    if String.contains "TailCall" rendered then
                        Expect.pass

                    else
                        Expect.fail ("no TailCall in the optimized `count`:\n" ++ rendered)
