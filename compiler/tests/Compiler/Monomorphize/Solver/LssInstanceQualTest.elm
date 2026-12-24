module Compiler.Monomorphize.Solver.LssInstanceQualTest exposing (suite)

{-| Tests that a source lambda inside a let-bound function gets a separate
member id in each instance of that function.

Under lambda-set specialization (LSS), the solver engine annotates a function
type with a _lambda set_. An `LSet` annotation lists, each by an interned
integer _member id_, the functions a value of that type may be. If the
instances shared one id, a call through that lambda could see a singleton set
`LSet [m]` standing for closures with different bodies, and
`Compiler.MonoOpt.AbiCloning`, whose fingerprint check declines a set whose
closures differ, would leave the call as a generic dispatch.

A let-bound function that the solver engine meets at more than one type is
split into _local-multi instances_, `fold` and `fold$1`, numbered by an
ordinal from 0 (`Engine.recordLocalInstance`). Two types that differ only in a
lambda set the function PRODUCES give two instances. Two that differ only in the
functions a use passes to it do not, since an instance's type has ⊤, the unknown
set, there: a use translated later can pass another function. The body of each
instance is translated again, and with LSS on, as in each pipeline run here,
under an _instance tag_ from
`Engine.localInstanceTagFor`: ordinal 0, and any ordinal at or past the
_instance cap_ `stamp.maxInstances` (where a cap of 0 means none), keeps tag 0
when the enclosing context is untagged and gets `mixTag tag 0` under an
enclosing instance's tag `tag`; any other ordinal gets the enclosing tag
composed with the ordinal by `Engine.mixTag`. Tag 0 means no instance. Where
`Engine.lambdaInstanceMemberId` interns a key for a lambda's member id, a
non-zero current tag is part of that key unless the lambda is folded onto its
global's own member id, so the copies of one source lambda in differently
tagged instances can get different ids.

The fixture, `foldShapeModule`, is a let-bound `fold` whose body passes a
lambda to the top-level `apply` and which returns the function it is given,
called once with `hashA` and once with `hashB`. Tests 1 to 5 and 8 run
`TestLogic.TestPipeline` with the solver engine, LSS on and no global
optimization. Tests 2 to 4 run it twice, once with an instance cap of 1, which
tags no instance, and once with the default cap from
`Compiler.Config.defaultLss`. Test 1 runs at cap 1 only, tests 5 and 8 at the
default cap only. Member ids are interned integers whose values depend on the order
of interning, so the tests compare how many there are, not which they are.

The tests are numbered 1 to 8.

  - Test 1: at cap 1, the fixture's graph holds at least two closures that
    carry a member id, and at least two of those ids are equal.
  - Test 2: the fixture's graph has more distinct closure member ids at the
    default cap than at cap 1.
  - Test 3: the fixture's registry has more entries for a global named
    `apply` at the default cap than at cap 1.
  - Test 4: for `plainModule`, which has no let-bound function, the sorted
    closure member ids are the same at both caps.
  - Test 5: in `foldPassedModule`, where `fold` returns an `Int` and its uses
    differ only in the function they pass, there is one instance, so one
    entry for `apply` and no two closures with one member id.
  - Test 6: `mixTag` gives ordinal 1 three different tags under the tags the
    engine gives top-level enclosing instances 0, 1 and 2: `0` (ordinal 0
    stays untagged at top level), `mixTag 0 1` and `mixTag 0 2`.
  - Test 7: `mixTag 0 o` is not 0 for any `o` from 0 to 64.
  - Test 8: in `nestedShapeModule`, where `inner` is let-bound inside the
    let-bound `outer`, no member id is carried by two closures with different
    capture lists. It is meant to guard the tag of ordinal 0 under a tagged
    instance. If ordinal 0 kept the enclosing tag there, `inner$1` inside
    `outer` (outer 0, inner 1) and `inner` inside `outer$1` (outer 1, inner 0)
    would both run under the tag `mixTag 0 1`, and the lambda
    `\t -> g (hashOf t)` would get one member id in both: a singleton naming
    two different closures. `localInstanceTagFor` needs a full engine state,
    which tests cannot build, so the test reads the graph instead. It sees a
    shared id only where the closures' captured names differ.

Among what is not tested: whether `Compiler.MonoOpt.AbiCloning` stamps the
calls once the ids are split; which closure carries the shared or split id;
caps other than 1 and the default; two nested instances that share an id and
capture variables of the same names; and a lambda that is refused a tag
because it is folded onto its global's own member id.

-}

import Array
import Compiler.AST.SourceBuilder
    exposing
        ( binopsExpr
        , callExpr
        , define
        , ifExpr
        , intExpr
        , lambdaExpr
        , letExpr
        , makeModuleWithTypedDefs
        , pVar
        , tLambda
        , tType
        , varExpr
        )
import Compiler.Config as Config
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.IR.Source as Src
import Compiler.Monomorphize.Solver.Engine as Engine
import Expect
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| The instance-qualification tests, described one by one in the module
docstring.
-}
suite : Test
suite =
    Test.describe "instance-qualified lambda members"
        [ Test.test "1. CAP=1: one source lambda in two local-multi instances shares ONE member id" <|
            \() ->
                -- Without a shared id at cap 1, test 2's comparison would show
                -- nothing about the tags.
                case runCollapsed foldShapeModule of
                    Err e ->
                        Expect.fail e

                    Ok g ->
                        let
                            members =
                                closureMembers g
                        in
                        if List.length members < 2 then
                            Expect.fail
                                ("fixture broken: expected >= 2 closure instances, got "
                                    ++ String.fromInt (List.length members)
                                )

                        else if List.length (distinct members) < List.length members then
                            Expect.pass

                        else
                            Expect.fail
                                ("expected a SHARED member id across instances, got all-distinct "
                                    ++ describeInts members
                                )
        , Test.test "2. the shared pair splits — one more DISTINCT member id" <|
            \() ->
                -- Counts, not ids: the integers depend on interning order and
                -- may differ between the two runs.
                case ( runCollapsed foldShapeModule, runWith foldShapeModule ) of
                    ( Ok offG, Ok onG ) ->
                        let
                            off =
                                List.length (distinct (closureMembers offG))

                            on =
                                List.length (distinct (closureMembers onG))
                        in
                        if on > off then
                            Expect.pass

                        else
                            Expect.fail
                                ("expected the instances to split, got distinct members off="
                                    ++ String.fromInt off
                                    ++ " on="
                                    ++ String.fromInt on
                                    ++ " (off ids "
                                    ++ describeInts (List.sort (closureMembers offG))
                                    ++ ", on ids "
                                    ++ describeInts (List.sort (closureMembers onG))
                                    ++ ")"
                                )

                    ( Err e, _ ) ->
                        Expect.fail e

                    ( _, Err e ) ->
                        Expect.fail e
        , Test.test "3. THE PAYOFF: distinct ids split the HOF's keyed specializations" <|
            \() ->
                -- Distinct member ids give `apply`'s function argument
                -- different lambda sets, and the spec key tells lambda sets
                -- apart, so `apply` can gain specializations.
                case ( runCollapsed foldShapeModule, runWith foldShapeModule ) of
                    ( Ok offG, Ok onG ) ->
                        let
                            off =
                                specCount "apply" offG

                            on =
                                specCount "apply" onG
                        in
                        if on > off then
                            Expect.pass

                        else
                            Expect.fail
                                ("expected the consumer to gain specializations, got off="
                                    ++ String.fromInt off
                                    ++ " on="
                                    ++ String.fromInt on
                                )

                    ( Err e, _ ) ->
                        Expect.fail e

                    ( _, Err e ) ->
                        Expect.fail e
        , Test.test "4. NO LOCAL-MULTI, NO CHANGE: a plain module is cap-identical" <|
            \() ->
                case ( runCollapsed plainModule, runWith plainModule ) of
                    ( Ok offG, Ok onG ) ->
                        Expect.equal (List.sort (closureMembers offG)) (List.sort (closureMembers onG))

                    ( Err e, _ ) ->
                        Expect.fail e

                    ( _, Err e ) ->
                        Expect.fail e
        , Test.test "5. THE FUNCTIONS PASSED DO NOT SPLIT: one instance for two uses" <|
            \() ->
                case runWith foldPassedModule of
                    Ok g ->
                        let
                            members : List Int
                            members =
                                closureMembers g
                        in
                        Expect.equal ( 1, List.length members )
                            ( specCount "apply" g, List.length (distinct members) )

                    Err e ->
                        Expect.fail e
        , Test.test "6. mixTag composes rather than overwrites" <|
            \() ->
                let
                    -- The tags the engine gives the enclosing instances 0, 1
                    -- and 2: ordinal 0 keeps the top-level tag 0.
                    outerTags =
                        [ 0, Engine.mixTag 0 1, Engine.mixTag 0 2 ]

                    innerTags =
                        List.map (\outer -> Engine.mixTag outer 1) outerTags
                in
                Expect.equal 3 (List.length (distinct innerTags))
        , Test.test "8. nested instances — outer 0/inner 1 and outer 1/inner 0 must not share a member id" <|
            -- Guards `Compiler.Monomorphize.Solver.Engine.localInstanceTagFor`: if
            -- ordinal 0 kept the enclosing tag under a tagged instance,
            -- (outer 0, inner 1) and (outer 1, inner 0) would both run under
            -- `mixTag 0 1` and mint the same member for one source lambda.
            \() ->
                case runWith nestedShapeModule of
                    Err e ->
                        Expect.fail e

                    Ok g ->
                        case sharedMembersWithDifferentCaptures g of
                            [] ->
                                Expect.pass

                            clashes ->
                                Expect.fail
                                    ("member ids naming closures with different captures (two distinct instances under one id): "
                                        ++ String.join "; " clashes
                                    )
        , Test.test "7. mixTag never returns the no-instance sentinel" <|
            \() ->
                Expect.equal [] (List.filter (\o -> Engine.mixTag 0 o == 0) (List.range 0 64))
        ]



-- ====== FIXTURES ======


{-| The type `Int -> Int`, of the two hash functions and of `apply`'s function
parameter.
-}
hInt : Src.Type
hInt =
    tLambda (tType "Int" []) (tType "Int" [])


{-| Returns the source of `let r = int in if r > 0 then fn else fn`, for the
local variable `fn`: it evaluates `int` and returns the function `fn`.
-}
returning : String -> Src.Expr -> Src.Expr
returning fn int =
    letExpr [ define "r" [] int ]
        (ifExpr (binopsExpr [ ( varExpr "r", ">" ) ] (intExpr 0)) (varExpr fn) (varExpr fn))


{-| A module holding one source lambda inside a let-bound function that is
used at two instances.

Its `testValue` is `fold hashA 1 + fold hashB 1`, where the unannotated
`fold hashOf = let r = apply (\t -> hashOf t) 3 in if r > 0 then hashOf else hashOf`
is let-bound, `hashA` and `hashB` are two different `Int -> Int` functions, and
`apply f n = f n`. Both uses of `fold` have the type
`(Int -> Int) -> Int -> Int`, and differ in the lambda set of the function it
returns, so `fold` has two local-multi instances, and each of them passes its
own copy of the lambda to `apply`.

-}
foldShapeModule : Src.Module
foldShapeModule =
    makeModuleWithTypedDefs "Test"
        [ { name = "hashA"
          , args = [ pVar "x" ]
          , tipe = hInt
          , body = binopsExpr [ ( varExpr "x", "+" ) ] (varExpr "x")
          }
        , { name = "hashB"
          , args = [ pVar "x" ]
          , tipe = hInt
          , body = binopsExpr [ ( varExpr "x", "+" ) ] (intExpr 1)
          }
        , { name = "apply"
          , args = [ pVar "f", pVar "n" ]
          , tipe = tLambda hInt hInt
          , body = callExpr (varExpr "f") [ varExpr "n" ]
          }
        , { name = "testValue"
          , args = []
          , tipe = tType "Int" []
          , body =
                letExpr
                    [ define "fold"
                        [ pVar "hashOf" ]
                        (returning "hashOf"
                            (callExpr (varExpr "apply")
                                [ lambdaExpr [ pVar "t" ] (callExpr (varExpr "hashOf") [ varExpr "t" ])
                                , intExpr 3
                                ]
                            )
                        )
                    ]
                    (binopsExpr
                        [ ( callExpr (varExpr "fold") [ varExpr "hashA", intExpr 1 ], "+" ) ]
                        (callExpr (varExpr "fold") [ varExpr "hashB", intExpr 1 ])
                    )
          }
        ]


{-| A module holding one source lambda inside a let-bound function that is
used twice, at types that differ only in the function passed.

It is `foldShapeModule` with `fold hashOf = apply (\t -> hashOf t) 3`, which
returns an `Int`: both uses share one instance, whose `hashOf` is unknown.

-}
foldPassedModule : Src.Module
foldPassedModule =
    makeModuleWithTypedDefs "Test"
        [ { name = "hashA"
          , args = [ pVar "x" ]
          , tipe = hInt
          , body = binopsExpr [ ( varExpr "x", "+" ) ] (varExpr "x")
          }
        , { name = "hashB"
          , args = [ pVar "x" ]
          , tipe = hInt
          , body = binopsExpr [ ( varExpr "x", "+" ) ] (intExpr 1)
          }
        , { name = "apply"
          , args = [ pVar "f", pVar "n" ]
          , tipe = tLambda hInt hInt
          , body = callExpr (varExpr "f") [ varExpr "n" ]
          }
        , { name = "testValue"
          , args = []
          , tipe = tType "Int" []
          , body =
                letExpr
                    [ define "fold"
                        [ pVar "hashOf" ]
                        (callExpr (varExpr "apply")
                            [ lambdaExpr [ pVar "t" ] (callExpr (varExpr "hashOf") [ varExpr "t" ])
                            , intExpr 3
                            ]
                        )
                    ]
                    (binopsExpr
                        [ ( callExpr (varExpr "fold") [ varExpr "hashA" ], "+" ) ]
                        (callExpr (varExpr "fold") [ varExpr "hashB" ])
                    )
          }
        ]


{-| A module with two NESTED let-bound functions, each used at two instances:

    testValue =
        let
            outer hashOf =
                let
                    inner g =
                        returning g (apply (\t -> g (hashOf t)) 3)
                in
                returning hashOf (inner hashA 1 + inner hashB 1)
        in
        outer hashA 1 + outer hashB 1

where `returning fn int` is what the helper of that name writes, so that each
use has its own type.

`outer` splits into `outer` and `outer$1`, and inside each `inner` is
re-translated per instance. The lambda `\t -> g (hashOf t)` therefore exists
in several instances, and those inside different instances of `outer` use the
`hashOf` of different instances. Each instance should get its own member id.

-}
nestedShapeModule : Src.Module
nestedShapeModule =
    makeModuleWithTypedDefs "Test"
        [ { name = "hashA"
          , args = [ pVar "x" ]
          , tipe = hInt
          , body = binopsExpr [ ( varExpr "x", "+" ) ] (varExpr "x")
          }
        , { name = "hashB"
          , args = [ pVar "x" ]
          , tipe = hInt
          , body = binopsExpr [ ( varExpr "x", "+" ) ] (intExpr 1)
          }
        , { name = "apply"
          , args = [ pVar "f", pVar "n" ]
          , tipe = tLambda hInt hInt
          , body = callExpr (varExpr "f") [ varExpr "n" ]
          }
        , { name = "testValue"
          , args = []
          , tipe = tType "Int" []
          , body =
                letExpr
                    [ define "outer"
                        [ pVar "hashOf" ]
                        (letExpr
                            [ define "inner"
                                [ pVar "g" ]
                                (returning "g"
                                    (callExpr (varExpr "apply")
                                        [ lambdaExpr [ pVar "t" ] (callExpr (varExpr "g") [ callExpr (varExpr "hashOf") [ varExpr "t" ] ])
                                        , intExpr 3
                                        ]
                                    )
                                )
                            ]
                            (returning "hashOf"
                                (binopsExpr
                                    [ ( callExpr (varExpr "inner") [ varExpr "hashA", intExpr 1 ], "+" ) ]
                                    (callExpr (varExpr "inner") [ varExpr "hashB", intExpr 1 ])
                                )
                            )
                        )
                    ]
                    (binopsExpr
                        [ ( callExpr (varExpr "outer") [ varExpr "hashA", intExpr 1 ], "+" ) ]
                        (callExpr (varExpr "outer") [ varExpr "hashB", intExpr 1 ])
                    )
          }
        ]


{-| A module that passes a lambda to `apply` with no let-bound function, so it
has no local-multi instance and nothing for an instance tag to split.
-}
plainModule : Src.Module
plainModule =
    makeModuleWithTypedDefs "Test"
        [ { name = "apply"
          , args = [ pVar "f", pVar "n" ]
          , tipe = tLambda hInt hInt
          , body = callExpr (varExpr "f") [ varExpr "n" ]
          }
        , { name = "testValue"
          , args = []
          , tipe = tType "Int" []
          , body =
                callExpr (varExpr "apply")
                    [ lambdaExpr [ pVar "t" ] (binopsExpr [ ( varExpr "t", "+" ) ] (intExpr 1))
                    , intExpr 3
                    ]
          }
        ]



-- ====== HARNESS ======


{-| Monomorphizes `srcModule` as `runWithMax` does, at the default instance
cap.
-}
runWith : Src.Module -> Result String Mono.MonoGraph
runWith srcModule =
    runWithMax Config.defaultLss.stamp.maxInstances srcModule


{-| Monomorphizes `srcModule` as `runWithMax` does, at an instance cap of 1,
under which no local-multi instance is tagged.
-}
runCollapsed : Src.Module -> Result String Mono.MonoGraph
runCollapsed srcModule =
    runWithMax 1 srcModule


{-| Monomorphizes `srcModule` with the solver engine, the default limits and
the default LSS settings except for the instance cap `maxInstances`, and
returns the graph without global optimization, or the pipeline's error.
-}
runWithMax : Int -> Src.Module -> Result String Mono.MonoGraph
runWithMax maxInstances srcModule =
    let
        defaults =
            Config.defaultLss

        stampDefaults =
            Config.defaultLss.stamp
    in
    Pipeline.runSolverMonoWithLimits Config.defaultLimits
        { defaults
            | enabled = True
            , stamp =
                { stampDefaults | maxInstances = maxInstances }
        }
        srcModule



-- ====== READERS ======


{-| Returns the member id of every closure in the graph that carries one,
nested closures included, with repeats and in no particular order.
-}
closureMembers : Mono.MonoGraph -> List Int
closureMembers (Mono.MonoGraph g) =
    Array.foldl
        (\maybeNode acc ->
            case maybeNode of
                Just node ->
                    List.foldl collectMembers acc (nodeExprsOf node)

                Nothing ->
                    acc
        )
        []
        g.nodes


{-| Returns the expression a node holds: the body of a definition or a tail
function, or the expression of a port. Other kinds of node give none.
-}
nodeExprsOf : Mono.MonoNode -> List Mono.MonoExpr
nodeExprsOf node =
    case node of
        Mono.MonoDefine e _ ->
            [ e ]

        Mono.MonoTailFunc _ e _ ->
            [ e ]

        Mono.MonoPortIncoming e _ ->
            [ e ]

        Mono.MonoPortOutgoing e _ ->
            [ e ]

        _ ->
            []


{-| Returns `acc` with the member id of every closure in `expr` that carries
one added to the front, nested closures included.
-}
collectMembers : Mono.MonoExpr -> List Int -> List Int
collectMembers expr acc =
    MonoTraverse.foldExpr
        (\e a ->
            case e of
                Mono.MonoClosure info _ _ ->
                    case info.lssMember of
                        Just m ->
                            m :: a

                        Nothing ->
                            a

                _ ->
                    a
        )
        acc
        expr


{-| Returns one description for each member id that two closures in the graph
carry although the names they capture differ: two distinct instances of
a lambda sharing one id. Each description is the id and the different
capture-name lists of the closures that carry it.
-}
sharedMembersWithDifferentCaptures : Mono.MonoGraph -> List String
sharedMembersWithDifferentCaptures (Mono.MonoGraph g) =
    let
        closures =
            Array.foldl
                (\maybeNode acc ->
                    case maybeNode of
                        Just node ->
                            List.foldl
                                (\expr acc2 ->
                                    MonoTraverse.foldExpr
                                        (\e a ->
                                            case e of
                                                Mono.MonoClosure info _ _ ->
                                                    case info.lssMember of
                                                        Just m ->
                                                            ( m, List.map (\( name, _, _ ) -> name) info.captures ) :: a

                                                        Nothing ->
                                                            a

                                                _ ->
                                                    a
                                        )
                                        acc2
                                        expr
                                )
                                acc
                                (nodeExprsOf node)

                        Nothing ->
                            acc
                )
                []
                g.nodes
    in
    List.filterMap
        (\m ->
            let
                captureLists =
                    List.foldl
                        (\( m2, caps ) acc ->
                            if m2 == m && not (List.member caps acc) then
                                caps :: acc

                            else
                                acc
                        )
                        []
                        closures
            in
            if List.length captureLists > 1 then
                Just
                    (String.fromInt m
                        ++ " captures "
                        ++ String.join " vs " (List.map (\caps -> "[" ++ String.join "," caps ++ "]") captureLists)
                    )

            else
                Nothing
        )
        (distinct (List.map Tuple.first closures))


{-| Counts the registry entries still present whose global is named `target`,
in any module. Accessor entries are never counted.
-}
specCount : String -> Mono.MonoGraph -> Int
specCount target (Mono.MonoGraph g) =
    Array.foldl
        (\entry acc ->
            case entry of
                Just ( Mono.Global _ name, _ ) ->
                    if name == target then
                        acc + 1

                    else
                        acc

                _ ->
                    acc
        )
        0
        g.registry.reverseMapping


{-| Returns the list with repeats removed, in no particular order.
-}
distinct : List Int -> List Int
distinct =
    List.foldl
        (\x acc ->
            if List.member x acc then
                acc

            else
                x :: acc
        )
        []


{-| Renders `xs` as a bracketed, comma-separated list for a failure message.
-}
describeInts : List Int -> String
describeInts xs =
    "[" ++ String.join "," (List.map String.fromInt xs) ++ "]"
