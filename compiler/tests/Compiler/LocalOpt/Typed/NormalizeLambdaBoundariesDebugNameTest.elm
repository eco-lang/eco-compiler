module Compiler.LocalOpt.Typed.NormalizeLambdaBoundariesDebugNameTest exposing (suite)

{-| `Compiler.LocalOpt.Typed.NormalizeLambdaBoundaries` merges the lambdas of a `case`'s branches
into the enclosing function and renames each branch's parameters to fresh names. A `VarDebug` node
holds the name of a `Debug` function, not of a local, so the renaming must leave it alone. If it
did not, a branch parameter called `log` would turn `Debug.log` into a `Debug` function that does
not exist.

The fixture is the typed graph of

    f : Bool -> String -> String
    f b =
        case b of
            True ->
                \log -> Debug.log "x" log

            False ->
                \log -> log

built by hand, because the interfaces that test programs are canonicalized against have no `Debug`
module. The test checks that after `normalizeLocalGraph` the function `f` has two parameters, which
shows that the lambdas were merged, and that its one `VarDebug` is still named `log`.

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Canonical as Can
import Compiler.IR.DecisionTree.Test as DT
import Compiler.IR.DecisionTree.TypedPath as DTPath
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeIntern as TypeIntern
import Compiler.LocalOpt.Typed.NormalizeLambdaBoundaries as NLB
import Data.Map
import Data.NonEmptyList as NE
import Data.Set
import Dict
import Expect
import Test exposing (Test)


{-| The one test the module docstring describes.
-}
suite : Test
suite =
    Test.test "Regression: merging a case boundary does not rename a Debug function" <|
        \_ ->
            let
                (TOpt.LocalGraph data) =
                    NLB.normalizeLocalGraph graph

                found =
                    Data.Map.foldl
                        (\_ node acc ->
                            case node of
                                TOpt.Define expr _ _ ->
                                    ( paramCount expr, debugNames expr ) :: acc

                                _ ->
                                    acc
                        )
                        []
                        data.nodes
            in
            Expect.equal [ ( 2, [ "log" ] ) ] found


{-| The module that `f` is defined in.
-}
testHome : ModuleName.Canonical
testHome =
    ModuleName.Canonical ( "eco", "example" ) "Test"


{-| The type `String`.
-}
tString : Can.Type Name
tString =
    Can.TType ModuleName.string "String" []


{-| The type `Bool`.
-}
tBool : Can.Type Name
tBool =
    Can.TType ModuleName.basics "Bool" []


{-| Builds the metadata of an expression of type `t` with no solver variable.
-}
meta : Can.Type Name -> TOpt.Meta Name
meta t =
    { tipe = t, tvar = Nothing }


{-| The type `String -> String`, which both branches have.
-}
strToStr : Can.Type Name
strToStr =
    Can.tLambda tString tString


{-| The `True` branch, `\log -> Debug.log "x" log`.
-}
branchLog : TOpt.Expr Name
branchLog =
    TOpt.Function Nothing
        [ ( "log", tString ) ]
        (TOpt.Call A.zero
            (TOpt.VarDebug A.zero "log" testHome Nothing (meta (Can.tLambda tString strToStr)))
            [ TOpt.Str A.zero "x" (meta tString), TOpt.VarLocal "log" (meta tString) ]
            (meta tString)
        )
        (meta strToStr)


{-| The `False` branch, `\log -> log`.
-}
branchId : TOpt.Expr Name
branchId =
    TOpt.Function Nothing [ ( "log", tString ) ] (TOpt.VarLocal "log" (meta tString)) (meta strToStr)


{-| The `case` on `b`, with both branches in its jump list.
-}
caseExpr : TOpt.Expr Name
caseExpr =
    TOpt.Case "b"
        "b"
        (TOpt.Chain (NE.singleton ( DTPath.Empty, DT.IsBool True )) (TOpt.Leaf (TOpt.Jump 0)) (TOpt.Leaf (TOpt.Jump 1)))
        [ ( 0, branchLog ), ( 1, branchId ) ]
        (meta strToStr)


{-| The type of `f`.
-}
fType : Can.Type Name
fType =
    Can.tLambda tBool strToStr


{-| A graph whose one node defines `f`.
-}
graph : TOpt.LocalGraph Name
graph =
    TOpt.LocalGraph
        { main = Nothing
        , nodes =
            Data.Map.singleton TOpt.toComparableGlobal
                (TOpt.Global testHome "f")
                (TOpt.Define (TOpt.Function Nothing [ ( "b", tBool ) ] caseExpr (meta fType)) Data.Set.empty (meta fType))
        , fields = Dict.empty
        , annotations = Dict.empty
        , schemeRoots = Dict.empty
        , typeIds = TypeIntern.emptyIds
        }


{-| Returns the number of parameters of a function's outermost lambda, and 0 for an expression that
is not a lambda.
-}
paramCount : TOpt.Expr Name -> Int
paramCount expr =
    case expr of
        TOpt.Function _ params _ _ ->
            List.length params

        TOpt.TrackedFunction _ params _ _ ->
            List.length params

        _ ->
            0


{-| Returns the names in the `VarDebug` nodes of an expression. It looks inside functions, calls and
`case`s, the only expressions of the fixture that hold others.
-}
debugNames : TOpt.Expr Name -> List Name
debugNames expr =
    case expr of
        TOpt.VarDebug _ name _ _ _ ->
            [ name ]

        TOpt.Function _ _ body _ ->
            debugNames body

        TOpt.TrackedFunction _ _ body _ ->
            debugNames body

        TOpt.Call _ func args _ ->
            debugNames func ++ List.concatMap debugNames args

        TOpt.Case _ _ decider jumps _ ->
            deciderDebugNames decider ++ List.concatMap (\( _, e ) -> debugNames e) jumps

        _ ->
            []


{-| Returns the names in the `VarDebug` nodes of a decision tree's inline leaves.
-}
deciderDebugNames : TOpt.Decider (TOpt.Choice Name) -> List Name
deciderDebugNames d =
    case d of
        TOpt.Leaf (TOpt.Inline e) ->
            debugNames e

        TOpt.Leaf (TOpt.Jump _) ->
            []

        TOpt.Chain _ s f ->
            deciderDebugNames s ++ deciderDebugNames f

        TOpt.FanOut _ options fallback ->
            List.concatMap (\( _, x ) -> deciderDebugNames x) (NE.toList options) ++ deciderDebugNames fallback
