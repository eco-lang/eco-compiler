module Compiler.MonoOpt.KnownCtorCaseTest exposing (suite)

{-| `Compiler.MonoOpt.KnownCtorCase` replaces a `case` on a value that a `let` has just built by the
branch it takes. A fold that stopped happening would go unnoticed, since the program would still be
right. Such a `case` is called a _site_. The fixture has six, in a program monomorphized with the
representation passes off:

    type Work = WorkA Int | WorkB Int Int | Idle
    type Holder = Full Work | Empty

    direct x = let w = WorkA x in case w of WorkA n -> n ; _ -> 0
    callArg x = let w = WorkB (x * 3) 1 in case w of WorkB a _ -> a ; _ -> 0
    nested x = let m = Full (WorkA x) in case m of Full (WorkA n) -> n ; _ -> 0
    enum x = let w = Idle in case w of Idle -> x ; _ -> 0
    wrapped x = let w = (let a = x + 1 in WorkB a a) in case w of WorkB p _ -> p ; _ -> 0
    renamed x = let w = WorkA x ; v = w in case v of WorkA n -> n ; _ -> 0

`Holder` stands in for `Maybe`: this pipeline has only the interfaces of elm/core, so the graph has
no constructor node for `Just`, and the pass would not know it.

The tests establish:

  - With `fold = False` the pass counts 6 sites, 4 of them with trivial arguments (`direct`, `enum`,
    `wrapped` and `renamed`) and 5 decided by the constructor alone (all but `nested`). It folds none, and
    the `case`s of the graph are on the same variables as before.
  - With `fold = True` it folds 4 sites and drops their 5 bindings, and the graph has 4 `case`s
    fewer. The four are meant to be `direct`, `enum`, `wrapped` and `renamed`, which has two bindings. `callArg` has an argument that
    is a call, and `nested` tests a field, so the pass should leave them alone.

The site in `wrapped` is a constructor call at the end of a chain of `let`s, the shape left by
inlining a function that builds a value. The pass moves the chain out in front of the constructor's
binding. The site in `renamed` is a `case` on a second name of the value, the shape that a local gets
when it is used at another type than it is bound at.

Among what is not tested: which four sites are folded, other than by the counts, and the values
the folded program computes.

-}

import Array
import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , UnionDef
        , binopsExpr
        , callExpr
        , caseExpr
        , ctorExpr
        , define
        , intExpr
        , letExpr
        , makeModuleWithTypedDefsUnionsAliases
        , pAnything
        , pCtor
        , pVar
        , tLambda
        , tType
        , varExpr
        )
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Source as Src
import Compiler.MonoOpt.KnownCtorRun as KnownCtorRun
import Expect
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| The source type `Int`.
-}
tInt : Src.Type
tInt =
    tType "Int" []


{-| The program shown in the module docstring, with a `testValue` that calls each of the
six functions.
-}
program : Src.Module
program =
    let
        work : UnionDef
        work =
            { name = "Work"
            , args = []
            , ctors =
                [ { name = "WorkA", args = [ tInt ] }
                , { name = "WorkB", args = [ tInt, tInt ] }
                , { name = "Idle", args = [] }
                ]
            }

        holder : UnionDef
        holder =
            { name = "Holder"
            , args = []
            , ctors = [ { name = "Full", args = [ tType "Work" [] ] }, { name = "Empty", args = [] } ]
            }

        fn name body =
            { name = name, args = [ pVar "x" ], tipe = tLambda tInt tInt, body = body }

        direct : TypedDef
        direct =
            fn "direct"
                (letExpr [ define "w" [] (callExpr (ctorExpr "WorkA") [ varExpr "x" ]) ]
                    (caseExpr (varExpr "w") [ ( pCtor "WorkA" [ pVar "n" ], varExpr "n" ), ( pAnything, intExpr 0 ) ])
                )

        callArg : TypedDef
        callArg =
            fn "callArg"
                (letExpr [ define "w" [] (callExpr (ctorExpr "WorkB") [ binopsExpr [ ( varExpr "x", "*" ) ] (intExpr 3), intExpr 1 ]) ]
                    (caseExpr (varExpr "w") [ ( pCtor "WorkB" [ pVar "a", pAnything ], varExpr "a" ), ( pAnything, intExpr 0 ) ])
                )

        nested : TypedDef
        nested =
            fn "nested"
                (letExpr [ define "m" [] (callExpr (ctorExpr "Full") [ callExpr (ctorExpr "WorkA") [ varExpr "x" ] ]) ]
                    (caseExpr (varExpr "m") [ ( pCtor "Full" [ pCtor "WorkA" [ pVar "n" ] ], varExpr "n" ), ( pAnything, intExpr 0 ) ])
                )

        enum : TypedDef
        enum =
            fn "enum"
                (letExpr [ define "w" [] (ctorExpr "Idle") ]
                    (caseExpr (varExpr "w") [ ( pCtor "Idle" [], varExpr "x" ), ( pAnything, intExpr 0 ) ])
                )

        wrapped : TypedDef
        wrapped =
            fn "wrapped"
                (letExpr
                    [ define "w"
                        []
                        (letExpr [ define "a" [] (binopsExpr [ ( varExpr "x", "+" ) ] (intExpr 1)) ]
                            (callExpr (ctorExpr "WorkB") [ varExpr "a", varExpr "a" ])
                        )
                    ]
                    (caseExpr (varExpr "w") [ ( pCtor "WorkB" [ pVar "p", pAnything ], varExpr "p" ), ( pAnything, intExpr 0 ) ])
                )

        renamed : TypedDef
        renamed =
            fn "renamed"
                (letExpr [ define "w" [] (callExpr (ctorExpr "WorkA") [ varExpr "x" ]), define "v" [] (varExpr "w") ]
                    (caseExpr (varExpr "v") [ ( pCtor "WorkA" [ pVar "n" ], varExpr "n" ), ( pAnything, intExpr 0 ) ])
                )

        testValue : TypedDef
        testValue =
            { name = "testValue"
            , args = []
            , tipe = tInt
            , body =
                binopsExpr
                    [ ( callExpr (varExpr "direct") [ intExpr 1 ], "+" )
                    , ( callExpr (varExpr "callArg") [ intExpr 2 ], "+" )
                    , ( callExpr (varExpr "nested") [ intExpr 3 ], "+" )
                    , ( callExpr (varExpr "wrapped") [ intExpr 5 ], "+" )
                    , ( callExpr (varExpr "renamed") [ intExpr 6 ], "+" )
                    ]
                    (callExpr (varExpr "enum") [ intExpr 4 ])
            }
    in
    makeModuleWithTypedDefsUnionsAliases "TestMod" [ direct, callArg, nested, enum, wrapped, renamed, testValue ] [ work, holder ] []


{-| Returns the monomorphized graph of the program, before any representation pass.
-}
graph : () -> Result String Mono.MonoGraph
graph _ =
    Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) program
        |> Result.map .monoGraph


{-| Returns the variable matched by each `case` in the bodies of the `MonoDefine` nodes, one entry
per `case`.
-}
scrutinees : Mono.MonoGraph -> List String
scrutinees (Mono.MonoGraph g) =
    Array.toList g.nodes
        |> List.filterMap identity
        |> List.concatMap
            (\node ->
                case node of
                    Mono.MonoDefine e _ ->
                        Traverse.foldExpr
                            (\sub acc ->
                                case sub of
                                    Mono.MonoCase _ x _ _ _ ->
                                        x :: acc

                                    _ ->
                                        acc
                            )
                            []
                            e

                    _ ->
                        []
            )


{-| One test that only counts the sites, and one that folds them.
-}
suite : Test
suite =
    describe "Compiler.MonoOpt.KnownCtorCase"
        [ test "the census counts the sites and changes nothing" <|
            \_ ->
                case graph () of
                    Err msg ->
                        Expect.fail msg

                    Ok g ->
                        let
                            ( g1, stats ) =
                                KnownCtorRun.run Nothing { fold = False } g
                        in
                        Expect.all
                            [ \_ -> Expect.equal stats.sites 6
                            , \_ -> Expect.equal stats.trivialArgs 4
                            , \_ -> Expect.equal stats.rootOnly 5
                            , \_ -> Expect.equal stats.folded 0
                            , \_ -> Expect.equal (scrutinees g1) (scrutinees g)
                            ]
                            ()
        , test "the fold takes the trivial, root-only sites and drops their bindings" <|
            \_ ->
                case graph () of
                    Err msg ->
                        Expect.fail msg

                    Ok g ->
                        let
                            ( g1, stats ) =
                                KnownCtorRun.run Nothing { fold = True } g
                        in
                        Expect.all
                            [ \_ -> Expect.equal stats.folded 4
                            , \_ -> Expect.equal stats.bindingsDropped 5
                            , \_ -> Expect.equal (List.length (scrutinees g1)) (List.length (scrutinees g) - 4)
                            ]
                            ()
        ]
