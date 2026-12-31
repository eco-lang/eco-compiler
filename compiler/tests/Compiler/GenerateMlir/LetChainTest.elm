module Compiler.GenerateMlir.LetChainTest exposing (suite)

{-| Tests of the code generated for a chain of `let`s that binds a name twice.

Code generation gives every name of a chain a placeholder before it generates the definitions, since they can refer to later
ones. Where a `case` on a `let` expression binds a name that the `let` binds too, the optimizer can make one chain of
both, and a definition between the two bindings means the first. `Compiler.GenerateMlir.Expr.enterLetChain` ends the
chain before the second binding for that, in the steps of a loop too (`Compiler.GenerateMlir.TailRec`), and a group of functions
that call each other ends there (`Compiler.MonoOpt.LetGroup`).

Each test compiles a program and establishes that, in every function of it, a value is defined before it is used, and
only once. That is what goes wrong when the second binding gets its placeholder too early.

-}

import Compiler.Elm.Package as Pkg
import Compiler.Parse.Module as Parse
import Expect exposing (Expectation)
import Mlir.Mlir exposing (MlirBlock, MlirOp, MlirRegion(..))
import OrderedDict
import Set exposing (Set)
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "a chain of lets that binds a name twice"
        [ test "in a function without a loop" <|
            \_ -> definedBeforeUse """
testValue : Int -> Int
testValue k =
    case
        let
            n =
                k + 1

            f =
                \\x -> x * n

            m =
                f 2
        in
        Pair n m
    of
        Pair n x ->
            n + x

        None ->
            k
"""
        , test "in the steps of a loop" <|
            \_ -> definedBeforeUse """
testValue : Int -> Int -> Int
testValue k acc =
    if k <= 0 then
        acc

    else
        case
            let
                n =
                    k + 1

                f =
                    \\x -> x * n

                m =
                    f 2
            in
            Pair n m
        of
            Pair n x ->
                testValue (k - 1) (acc + x)

            None ->
                acc
"""
        , test "in the steps of a loop, after functions that call each other" <|
            \_ -> definedBeforeUse """
testValue : Int -> Int -> Int
testValue k acc =
    if k <= 0 then
        acc

    else
        case
            let
                up i =
                    if i <= 0 then
                        k

                    else
                        down (i - 1) + 1

                down i =
                    if i <= 0 then
                        k * 2

                    else
                        up (i - 1) + 2

                m =
                    up 3
            in
            Pair k m
        of
            Pair up x ->
                testValue (k - 1) (acc + x)

            None ->
                acc
"""
        , test "where the second binding is a function too, right after functions that call each other" <|
            \_ -> definedBeforeUse """
testValue : Int -> Int -> List Int -> List Int
testValue k n list =
    case
        let
            up i =
                if i <= 0 then
                    k

                else
                    down (i - 1) + 1

            down i =
                if i <= 0 then
                    k * 2

                else
                    up (i - 1) + 2
        in
        Functions k up
    of
        Functions z f ->
            let
                up i =
                    i * z + n
            in
            List.map up list ++ List.map f list

        Neither ->
            []
"""
        ]


{-| Compiles the source and checks each function of the result.
-}
definedBeforeUse : String -> Expectation
definedBeforeUse source =
    case Parse.fromByteString (Parse.Package Pkg.core) ("module Test exposing (..)\n\nimport Basics exposing (..)\nimport List exposing ((::))\n\ntype Pair = Pair Int Int | None\n\ntype Functions = Functions Int (Int -> Int) | Neither\n\n" ++ source) of
        Err _ ->
            Expect.fail "the program does not parse"

        Ok srcModule ->
            case Pipeline.runToMlir srcModule of
                Err e ->
                    Expect.fail ("the program does not compile: " ++ e)

                Ok { mlirModule } ->
                    List.concatMap (\op -> (ofOp op { defined = Set.empty, faults = [] }).faults) mlirModule.body
                        |> Expect.equal []


{-| The values defined so far, and those that were used before that or defined again.
-}
type alias Walk =
    { defined : Set String, faults : List String }


ofOp : MlirOp -> Walk -> Walk
ofOp op before =
    let
        early : List String
        early =
            List.filter (\v -> String.startsWith "%" v && not (Set.member v before.defined)) op.operands

        inside : Walk
        inside =
            List.foldl ofRegion { before | faults = early ++ before.faults } op.regions
    in
    List.foldl define inside (List.map Tuple.first op.results)


{-| What a region defines is out of sight after it.
-}
ofRegion : MlirRegion -> Walk -> Walk
ofRegion (MlirRegion { entry, blocks }) before =
    let
        after : Walk
        after =
            List.foldl ofBlock before (entry :: OrderedDict.values blocks)
    in
    { after | defined = before.defined }


ofBlock : MlirBlock -> Walk -> Walk
ofBlock block before =
    List.foldl ofOp (List.foldl define before (List.map Tuple.first block.args)) (block.body ++ [ block.terminator ])


define : String -> Walk -> Walk
define name walk =
    if Set.member name walk.defined then
        { walk | faults = (name ++ " again") :: walk.faults }

    else
        { walk | defined = Set.insert name walk.defined }
