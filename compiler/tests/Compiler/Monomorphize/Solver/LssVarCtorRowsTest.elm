module Compiler.Monomorphize.Solver.LssVarCtorRowsTest exposing (suite)

{-| Checks, on two small fixtures, that the types which the registry has for a
constructor say nothing of the functions that are stored in it.

A _lambda set_ is the set of functions that may reach an arrow, and
`Mono.LambdaSetAnno` records it on every `MFunction`; `LTop`, written ⊤, means
that the members are not known. A constructor's _registry row_ is one of its
`( Global, MonoType )` entries in the graph's `reverseMapping`, one per
specialization.

The code of a constructor stores its arguments and does not call them. Once
specialization finishes, `Compiler.Monomorphize.Solver.Monomorphize` therefore
gives each constructor row its type with every set ⊤ (`widenCtorRows`). With the
sets, a constructor's symbol would name the functions that some module stores in
it, and every other module that uses the constructor would change with them.

The fixtures declare `type PS x = Mk Int (Int -> x) | Nope`, and the tests read
`Mk`'s second argument, the arrow `Int -> x`. `fixtureClean` builds one `PS Int`
with `Mk` and a literal lambda and consumes it, and also builds a `PS String` with
`Nope` alone. `fixtureFlex` keeps `fixtureClean`'s `mkBox` and `useBox`, drops the
`PS String` definitions, and adds a `Mk` construction whose payload is a function
parameter rather than a literal lambda. Both are run by `runWith`.

  - Each fixture gives at least one `Mk` row, every `Mk` row has a readable
    payload annotation (curried or flat), and all of them are ⊤.
  - `fixtureFlex`, which constructs `Mk` with two functions, gives one `Mk` row.

Among what is not tested: that the values keep their sets, and rows of
constructors with no function in them.

-}

import Array
import Compiler.AST.SourceBuilder
    exposing
        ( binopsExpr
        , callExpr
        , caseExpr
        , ctorExpr
        , intExpr
        , lambdaExpr
        , makeModuleWithTypedDefsUnionsAliases
        , pCtor
        , pVar
        , tLambda
        , tType
        , tVar
        , varExpr
        )
import Compiler.Config as Config
import Compiler.IR.Mono as Mono
import Compiler.IR.Source as Src
import Expect
import Hash
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The tests described in the module docstring.
-}
suite : Test
suite =
    Test.describe "constructor rows have no lambda sets"
        [ Test.test "one function stored" <|
            \() -> expectPayloads (\annos -> List.all Mono.isTopAnno annos) fixtureClean
        , Test.test "two functions stored, one of them a parameter" <|
            \() -> expectPayloads (\annos -> List.all Mono.isTopAnno annos) fixtureFlex
        , Test.test "two functions stored, one row" <|
            \() -> expectPayloads (\annos -> List.length annos == 1) fixtureFlex
        ]


{-| Passes when the module's graph has at least one `Mk` row, the payload of every
one can be read, and `holds` is true of the annotations of the payloads.
-}
expectPayloads : (List Mono.LambdaSetAnno -> Bool) -> Src.Module -> Expect.Expectation
expectPayloads holds srcModule =
    case Result.map mkPayloadAnnos (runWith srcModule) of
        Err e ->
            Expect.fail e

        Ok [] ->
            Expect.fail "no Mk rows — fixture broken"

        Ok rows ->
            case List.foldr (Maybe.map2 (::)) (Just []) rows of
                Nothing ->
                    Expect.fail "a Mk row's payload is not an arrow at the second parameter — reader or fixture broken"

                Just annos ->
                    if holds annos then
                        Expect.pass

                    else
                        Expect.fail ("the rows are " ++ describe annos)



-- ====== FIXTURES ======


{-| The source type `Int`.
-}
hInt : Src.Type
hInt =
    tType "Int" []


{-| The source type `PS Int`.
-}
psOfInt : Src.Type
psOfInt =
    tType "PS" [ hInt ]


{-| The source type `Int -> x`, the field type of `Mk`'s function payload.
-}
psField : Src.Type
psField =
    tLambda hInt (tVar "x")


{-| The declaration `type PS x = Mk Int (Int -> x) | Nope`, in the form the
module builder takes.
-}
psUnion : { name : String, args : List String, ctors : List { name : String, args : List Src.Type } }
psUnion =
    { name = "PS"
    , args = [ "x" ]
    , ctors =
        [ { name = "Mk", args = [ hInt, psField ] }
        , { name = "Nope", args = [] }
        ]
    }


{-| A module in which `Mk` is constructed in one place, by `mkBox`, with
the literal lambda `\x -> x + 1` as its payload, and that payload is called
by `useBox`.

`nopeStr` is a `PS String` built with `Nope`, and `peekStr` matches on it with
a `Mk` branch, so `PS String` is used without `Mk` ever being constructed at
that type. `testValue` calls `useBox` and `peekStr` so that both are
specialized.

-}
fixtureClean : Src.Module
fixtureClean =
    makeModuleWithTypedDefsUnionsAliases "Test"
        [ { name = "mkBox"
          , args = []
          , tipe = psOfInt
          , body =
                callExpr (ctorExpr "Mk")
                    [ intExpr 3
                    , lambdaExpr [ pVar "x" ] (binopsExpr [ ( varExpr "x", "+" ) ] (intExpr 1))
                    ]
          }
        , { name = "useBox"
          , args = [ pVar "b" ]
          , tipe = tLambda psOfInt hInt
          , body =
                caseExpr (varExpr "b")
                    [ ( pCtor "Mk" [ pVar "r", pVar "f" ]
                      , binopsExpr [ ( varExpr "r", "+" ) ] (callExpr (varExpr "f") [ intExpr 2 ])
                      )
                    , ( pCtor "Nope" [], intExpr 0 )
                    ]
          }
        , { name = "nopeStr"
          , args = []
          , tipe = tType "PS" [ tType "String" [] ]
          , body = ctorExpr "Nope"
          }
        , { name = "peekStr"
          , args = [ pVar "b" ]
          , tipe = tLambda (tType "PS" [ tType "String" [] ]) hInt
          , body =
                caseExpr (varExpr "b")
                    [ ( pCtor "Mk" [ pVar "r", pVar "f" ], varExpr "r" )
                    , ( pCtor "Nope" [], intExpr 0 )
                    ]
          }
        , { name = "testValue"
          , args = []
          , tipe = hInt
          , body =
                binopsExpr [ ( callExpr (varExpr "useBox") [ varExpr "mkBox" ], "+" ) ]
                    (callExpr (varExpr "peekStr") [ varExpr "nopeStr" ])
          }
        ]
        [ psUnion ]
        []


{-| A module with `fixtureClean`'s `mkBox` and `useBox`, plus a second `Mk`
construction whose payload is a function parameter.

`wrap f = Mk 1 f` is polymorphic in the payload's result, and is called only
through `wrap2`, which passes on its own parameter. `testValue` calls `wrap2`
with the lambda `\z -> z + 9` and hands the result to `useBox`, so two
functions reach `Mk`'s payload: `mkBox`'s lambda and that one.

-}
fixtureFlex : Src.Module
fixtureFlex =
    makeModuleWithTypedDefsUnionsAliases "Test"
        [ { name = "mkBox"
          , args = []
          , tipe = psOfInt
          , body =
                callExpr (ctorExpr "Mk")
                    [ intExpr 3
                    , lambdaExpr [ pVar "x" ] (binopsExpr [ ( varExpr "x", "+" ) ] (intExpr 1))
                    ]
          }
        , { name = "wrap"
          , args = [ pVar "f" ]
          , tipe = tLambda (tLambda hInt (tVar "x")) (tType "PS" [ tVar "x" ])
          , body = callExpr (ctorExpr "Mk") [ intExpr 1, varExpr "f" ]
          }
        , { name = "wrap2"
          , args = [ pVar "h" ]
          , tipe = tLambda (tLambda hInt (tVar "y")) (tType "PS" [ tVar "y" ])
          , body = callExpr (varExpr "wrap") [ varExpr "h" ]
          }
        , { name = "useBox"
          , args = [ pVar "b" ]
          , tipe = tLambda psOfInt hInt
          , body =
                caseExpr (varExpr "b")
                    [ ( pCtor "Mk" [ pVar "r", pVar "f" ]
                      , binopsExpr [ ( varExpr "r", "+" ) ] (callExpr (varExpr "f") [ intExpr 2 ])
                      )
                    , ( pCtor "Nope" [], intExpr 0 )
                    ]
          }
        , { name = "testValue"
          , args = []
          , tipe = hInt
          , body =
                binopsExpr
                    [ ( callExpr (varExpr "useBox") [ varExpr "mkBox" ], "+" ) ]
                    (callExpr (varExpr "useBox")
                        [ callExpr (varExpr "wrap2")
                            [ lambdaExpr [ pVar "z" ] (binopsExpr [ ( varExpr "z", "+" ) ] (intExpr 9)) ]
                        ]
                    )
          }
        ]
        [ psUnion ]
        []



-- ====== HARNESS ======


{-| Monomorphizes `srcModule` with the solver engine, under the default limits
and the default lambda-set configuration with `enabled` set, which that
default already has.
-}
runWith : Src.Module -> Result String Mono.MonoGraph
runWith srcModule =
    let
        defaults =
            Config.defaultLss
    in
    Pipeline.runSolverMonoWithLimits Config.defaultLimits
        { defaults | enabled = True }
        srcModule



-- ====== READERS ======


{-| Returns, for every registry row named `Mk`, the lambda-set annotation of
its function payload, or `Nothing` when the row's type does not have a
function as its second parameter. Both the curried shape (two one-parameter
arrows) and the flat one (one two-parameter arrow) are read. Removed
specializations are skipped.
-}
mkPayloadAnnos : Mono.MonoGraph -> List (Maybe Mono.LambdaSetAnno)
mkPayloadAnnos (Mono.MonoGraph g) =
    Array.foldl
        (\entry acc ->
            case entry of
                Just ( Mono.Global _ name, monoType ) ->
                    if name == "Mk" then
                        case monoType of
                            Mono.MFunction _ [ _ ] result ->
                                case Hash.value result of
                                    Mono.MFunction _ [ field ] _ ->
                                        case Hash.value field of
                                            Mono.MFunction anno _ _ ->
                                                Just anno :: acc

                                            _ ->
                                                Nothing :: acc

                                    _ ->
                                        Nothing :: acc

                            Mono.MFunction _ [ _, field ] _ ->
                                case Hash.value field of
                                    Mono.MFunction anno _ _ ->
                                        Just anno :: acc

                                    _ ->
                                        Nothing :: acc

                            _ ->
                                Nothing :: acc

                    else
                        acc

                _ ->
                    acc
        )
        []
        g.registry.reverseMapping


{-| Renders annotations for a failure message, giving each set's member count
rather than its members.
-}
describe : List Mono.LambdaSetAnno -> String
describe annos =
    "["
        ++ String.join ", "
            (List.map
                (\a ->
                    case a of
                        Mono.LTop k ->
                            "LTop " ++ Mono.topKindLabel k

                        Mono.LVar n ->
                            "LVar " ++ String.fromInt n

                        Mono.LSet ms ->
                            "LSet " ++ String.fromInt (List.length ms)

                        Mono.LPartial ms ->
                            "LPartial " ++ String.fromInt (List.length ms)
                )
                annos
            )
        ++ "]"
