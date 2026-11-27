module Compiler.LocalOpt.Typed.NormalizeLambdaBoundariesTest exposing (suite)

{-| Regression test for a variable-capture bug in
`Compiler.LocalOpt.Typed.NormalizeLambdaBoundaries` (recomment-bugs.txt,
NormalizeLambdaBoundaries.elm line 885).

Fixed 2026-10-28 (plans/review-bug-triage-fixes.md, item 3.4); the text
below describes the old behaviour.

The case-boundary rewrite names its fresh parameters after the first branch's
parameters with `_hl_` and a counter appended, and the counter restarts at 0
for every case boundary. `renameExpr` substitutes through the whole branch body
without stopping at binders. In

    f s t =
        case s of
            True ->
                \a -> a

            False ->
                \b ->
                    apply
                        (\y ->
                            case t of
                                True ->
                                    \a -> a + b

                                False ->
                                    \a -> a
                        )
                        1

the inner boundary is normalized first, giving `\y a_hl_0 -> ... a_hl_0 + b`.
The outer boundary then renames `b` to its own fresh `a_hl_0`, which the inner
lambda's parameter captures: `a + b` becomes `a_hl_0 + a_hl_0`.

The check: no call in the typed-optimized `f` has two arguments that are the
same local variable (the source has no such call).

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


{-| The parameter count of the outermost lambda of top-level `name` after typed optimization.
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


lambdaArity : TOpt.Expr Name -> Maybe Int
lambdaArity expr =
    case expr of
        TOpt.Function _ params _ _ ->
            Just (List.length params)

        TOpt.TrackedFunction _ params _ _ ->
            Just (List.length params)

        _ ->
            Nothing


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


{-| The names of the locals passed twice to one call, anywhere in the graph.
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


localName : TOpt.Expr Name -> Maybe Name
localName e =
    case e of
        TOpt.VarLocal n _ ->
            Just n

        TOpt.TrackedVarLocal _ n _ ->
            Just n

        _ ->
            Nothing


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

        TOpt.Let def body _ ->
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
