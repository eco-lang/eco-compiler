module Compiler.LocalOpt.Typed.NormalizeLambdaBoundariesTest exposing (suite)

{-| `Compiler.LocalOpt.Typed.NormalizeLambdaBoundaries` merges a lambda with one that lies behind a
`case` or a `let` in its body. These tests guard two ways in which that could go wrong with no
error from the compiler: the renaming that a `case` needs could capture a variable, and a merge
across a `let` could repeat costly work.

What the tests establish:

  - In `source`, a `case` whose branches are lambdas sits inside a branch of another such `case`,
    and its lambda uses the outer branch's parameter: `\a -> a + b`. The parameters of both merges
    are named after an `a`. If the two fresh names were the same, `a + b` would become the sum of
    one variable with itself. The test checks that `sameVarCalls` finds no call whose two arguments
    are the same local.
  - In `costSource`, a `let` whose definition calls a function keeps the lambdas apart, so that a
    partial application computes it once: `makeLookup` still has one parameter.
  - A `let` whose definition is a variable, or a tuple of variables, is merged: `cheapVar` and
    `cheapTuple` have two parameters.

-}

import Compiler.AST.SourceBuilder exposing (makeModule, unitExpr)
import Compiler.Core.Name exposing (Name)
import Compiler.IR.Source as Src
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.Parse.Module as M
import Data.Map
import Data.NonEmptyList as NE
import Expect
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The capture test, then the three tests of merging across a `let`.
-}
suite : Test
suite =
    Test.describe "NormalizeLambdaBoundaries"
        [ Test.test "Regression: case-boundary merge does not capture a free variable of an inner boundary" <|
            \_ ->
                case parse source |> Result.andThen Pipeline.runToTypedOpt of
                    Err msg ->
                        Expect.fail msg

                    Ok result ->
                        Expect.equal [] (sameVarCalls result.localGraph)
        , Test.describe "a let boundary is merged only when its bindings are cheap (plans/kv-stores-and-interning.md §2.4)"
            [ arityTest "a binding that calls a function keeps the boundary: the partial application shares it" "makeLookup" 1
            , arityTest "a binding that is a variable is merged" "cheapVar" 2
            , arityTest "a binding that is a tuple of variables is merged" "cheapTuple" 2
            ]
        ]


{-| Builds a test that the outermost lambda of `name` in `costSource` has `expected` parameters
after typed optimization.
-}
arityTest : String -> Name -> Int -> Test
arityTest label name expected =
    Test.test label <|
        \_ ->
            case parse costSource |> Result.andThen Pipeline.runToTypedOpt of
                Err msg ->
                    Expect.fail msg

                Ok result ->
                    Expect.equal (Just expected) (outerArity name result.localGraph)


{-| A module with one function for each kind of `let` definition the arity tests use.
-}
costSource : String
costSource =
    """module Test exposing (..)


expensive : Int -> Int
expensive n =
    n * 3 + 1


makeLookup : Int -> Int -> Int
makeLookup n =
    let
        x =
            expensive n
    in
    \\i -> x + i


cheapVar : Int -> Int -> Int
cheapVar n =
    let
        k =
            n
    in
    \\i -> k + i


cheapTuple : Int -> Int -> Int
cheapTuple n =
    let
        t =
            ( n, n )
    in
    \\i ->
        case t of
            ( a, b ) ->
                a + b + i


testValue : Int
testValue =
    makeLookup 3 1 + cheapVar 1 2 + cheapTuple 1 2
"""


{-| Returns the parameter count of the outermost lambda of the top-level definition `name`, or
`Nothing` when there is no such definition or it is not a lambda.
-}
outerArity : Name -> TOpt.LocalGraph Name -> Maybe Int
outerArity name (TOpt.LocalGraph data) =
    Data.Map.foldl
        (\(TOpt.Global _ n) node acc ->
            if n /= name then
                acc

            else
                case node of
                    TOpt.Define expr _ _ ->
                        lambdaArity expr

                    TOpt.TrackedDefine _ expr _ _ ->
                        lambdaArity expr

                    _ ->
                        acc
        )
        Nothing
        data.nodes


{-| Returns the parameter count of a lambda, and `Nothing` for any other expression.
-}
lambdaArity : TOpt.Expr Name -> Maybe Int
lambdaArity expr =
    case expr of
        TOpt.Function _ params _ _ ->
            Just (List.length params)

        TOpt.TrackedFunction _ params _ _ ->
            Just (List.length params)

        _ ->
            Nothing


{-| A module whose `f` has one `case` of lambdas inside a branch of another.
-}
source : String
source =
    """module Test exposing (..)


apply : (Int -> Int -> Int) -> Int -> Int
apply g n =
    g n 100


f : Bool -> Bool -> Int -> Int
f s t =
    case s of
        True ->
            \\a -> a

        False ->
            \\b ->
                apply
                    (\\y ->
                        case t of
                            True ->
                                \\a -> a + b

                            False ->
                                \\a -> a
                    )
                    1


testValue : Int
testValue =
    f False True 5
"""


{-| Parses a module, giving it the imports of a `Compiler.AST.SourceBuilder` module in place of its
own.
-}
parse : String -> Result String Src.Module
parse src =
    case M.fromByteString M.Application src of
        Ok (Src.Module m) ->
            let
                (Src.Module template) =
                    makeModule "unused" unitExpr
            in
            Ok (Src.Module { m | imports = template.imports })

        Err _ ->
            Err "fixture failed to parse"


{-| Returns the locals that are passed twice to one call, from the calls that `walk` reaches in the
graph's definitions. Only calls with exactly two local variables among their arguments count.
-}
sameVarCalls : TOpt.LocalGraph Name -> List Name
sameVarCalls (TOpt.LocalGraph data) =
    Data.Map.foldl
        (\_ node acc ->
            case node of
                TOpt.Define expr _ _ ->
                    walk expr ++ acc

                TOpt.TrackedDefine _ expr _ _ ->
                    walk expr ++ acc

                _ ->
                    acc
        )
        []
        data.nodes


{-| Returns the name of a local variable reference, and `Nothing` for any other expression.
-}
localName : TOpt.Expr Name -> Maybe Name
localName e =
    case e of
        TOpt.VarLocal n _ ->
            Just n

        TOpt.TrackedVarLocal _ n _ ->
            Just n

        _ ->
            Nothing


{-| Returns the names `sameVarCalls` reports for one expression. It does not look inside records,
tuples or lists, among others.
-}
walk : TOpt.Expr Name -> List Name
walk expr =
    case expr of
        TOpt.Function _ _ body _ ->
            walk body

        TOpt.TrackedFunction _ _ body _ ->
            walk body

        TOpt.Call _ func args _ ->
            let
                names =
                    List.filterMap localName args

                dup =
                    case names of
                        [ x, y ] ->
                            if x == y then
                                [ x ]

                            else
                                []

                        _ ->
                            []
            in
            dup ++ walk func ++ List.concatMap walk args

        TOpt.If branches final _ ->
            List.concatMap (\( c, b ) -> walk c ++ walk b) branches ++ walk final

        TOpt.Let _ def body _ ->
            (case def of
                TOpt.Def _ _ e _ ->
                    walk e

                TOpt.TailDef _ _ _ e _ _ ->
                    walk e
            )
                ++ walk body

        TOpt.Destruct _ body _ ->
            walk body

        TOpt.Case _ _ decider jumps _ ->
            walkDecider decider ++ List.concatMap (\( _, e ) -> walk e) jumps

        _ ->
            []


{-| Returns the names `sameVarCalls` reports for a decision tree's inline leaves.
-}
walkDecider : TOpt.Decider (TOpt.Choice Name) -> List Name
walkDecider d =
    case d of
        TOpt.Leaf (TOpt.Inline e) ->
            walk e

        TOpt.Leaf (TOpt.Jump _) ->
            []

        TOpt.Chain _ s f ->
            walkDecider s ++ walkDecider f

        TOpt.FanOut _ edges fallback ->
            List.concatMap (\( _, x ) -> walkDecider x) (NE.toList edges) ++ walkDecider fallback
