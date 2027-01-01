module Compiler.MonoOpt.CafHoistTest exposing (suite)

{-| Tests for `Compiler.MonoOpt.CafHoistRun.run`, without which a change to
which subexpressions the pass moves, to how it shares one new definition
between equal ones, or to how it adds that definition to the graph would go
unnoticed.

The pass looks inside function bodies for closed subexpressions, ones that
read no local variable bound outside themselves. To hoist one is to append a
new spec to the graph, a nullary `MonoDefine` whose body is the subexpression,
and to replace the subexpression with a `MonoVarGlobal` naming that spec. A
spec is one node of the `MonoGraph`, numbered by its position. The counters
the tests read are the fields of `CafHoist.Stats`.

The first fixture is `testGraph`, built by hand so that the tests control exactly
which subexpressions are closed. It has three specs, numbered 0 to 2, each a
function of one `String` parameter whose body is a `String.append` kernel call
of a closed subexpression and the parameter. That call reads the parameter, so
it is never closed itself. Specs 0 and 1 both use `closedCall`, a call with
result type `String` that counts four expression nodes; spec 2 uses
`closedScalarCall`, a call with result type `Int` that counts three.

The tests establish:

  - With a minimum size of 3 and room for 100 hoists, one spec is minted
    (`hoisted` 1) and two sites are replaced (`sites` 2), the second by reusing
    the first's spec (`deduped` 1), and the `Int` call is counted in
    `skippedScalar`. The graph then has four nodes,
    `registry.nextId` is 4 and `registry.reverseMapping` has four entries. Node
    3 is a `MonoDefine` of a call, of type `String`, and spec 0's body call
    has `MonoVarGlobal` spec 3 as its first argument and a local variable as
    its second (its name is not checked). Spec 1's body is not inspected.
  - Running the pass again, with the same settings, on the graph the first run
    produced mints nothing and replaces nothing.
  - With a minimum size of 10, larger than either closed call, nothing is
    minted and nothing is replaced.
  - With room for no hoists, nothing is minted and `skippedBudget` is at
    least 1.
  - With room for one hoist, in a graph whose spec 1 holds another closed call
    than specs 0 and 2, that spec's node is left exactly as it was
    (`skippedBudget` 1), and spec 2 still shares the spec minted for spec 0.
  - Calls that log are left where they are, since moving one could change when
    and how often it logs. On a second fixture, `debugGraph`, with a minimum
    size of 3 and room for 100 hoists, a closed call of a global function that
    calls `Debug.log` is not hoisted, nor is one of a global that calls such a
    global, nor one of the `Debug.log` kernel itself. All three are counted
    in `skippedDebug`, and their bodies are left exactly as they were.
    A closed call of a global function that does not log, in the same graph,
    is hoisted, so the exclusion is not simply rejecting every global call.
  - Data-only mode (`dataOnly`, minimum size 3), on a third fixture,
    `dataGraph`, whose specs 0 and 1 are the constructors `Word String` and
    `Gap`: the closed list `[ Word "a", Gap ]` in a function body is hoisted
    (`hoisted` 1) and the body then names the new spec; so is the tuple
    `( "a", "b" )`. The closed call `closedCall`, the constructor application
    `Word "a"` alone (it holds no list, tuple or record), and a list holding a
    call are left where they are.
  - In data-only mode with stable symbols in the registry, the hoisted list's
    symbol starts with the module's name and `_hoist_$_`. It is the same when a
    fourth spec of the module, whose symbol sorts first, contains the list too, so
    it is not taken from the least symbol among the specs that share the list. It
    differs for a list of the same two items in the other order.
  - When the fourth spec is of another module, each module gets the list, with its
    own name, and the name in the first module is what it is without the other.
  - In data-only mode the number of hoists has no limit: with room for none the list
    is hoisted all the same.

A call that specs of two modules share belongs to the module of the spec with the least symbol, which names it.

Among what is not tested: candidates that contain a closure, which are minted
once per site rather than shared; the exclusions for function-typed and
`elm/bytes` candidates; tail-function bodies and closure capture expressions;
an eligible subexpression inside a closed one that an exclusion rejects; the crash on a registry whose
size does not match the node count; and the `origNodes` counter.

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.MonoOpt.CafHoistRun as CafHoistRun
import Data.BitSet as BitSet
import Dict
import Expect
import Kv
import Test exposing (Test)


{-| The `CafHoist` tests, as the module docstring lists them.
-}
suite : Test
suite =
    Test.describe "CafHoist"
        [ dataOnlyTests
        , Test.test "closed call is hoisted; duplicate site dedupes; scalar site excluded" <|
            \_ ->
                let
                    ( Mono.MonoGraph g1, stats ) =
                        CafHoistRun.run { minNodes = 3, maxHoists = 100, dataOnly = False } testGraph
                in
                Expect.all
                    [ \_ -> Expect.equal 1 stats.hoisted
                    , \_ -> Expect.equal 2 stats.sites
                    , \_ -> Expect.equal 1 stats.deduped
                    , \_ -> Expect.equal 1 stats.skippedScalar
                    , \_ -> Expect.equal 4 (Array.length g1.nodes)
                    , \_ -> Expect.equal 4 g1.registry.nextId
                    , \_ -> Expect.equal 4 (Array.length g1.registry.reverseMapping)
                    , \_ ->
                        case Array.get 3 g1.nodes of
                            Just (Just (Mono.MonoDefine (Mono.MonoCall _ _ _ _ _) ty)) ->
                                Expect.equal Mono.MString ty

                            _ ->
                                Expect.fail "expected appended MonoDefine call spec at id 3"
                    , \_ ->
                        case Array.get 0 g1.nodes of
                            Just (Just (Mono.MonoDefine (Mono.MonoClosure _ (Mono.MonoCall _ _ [ Mono.MonoVarGlobal _ 3 _, Mono.MonoVarLocal _ _ ] _ _) _) _)) ->
                                Expect.pass

                            _ ->
                                Expect.fail "expected node 0 body arg replaced by MonoVarGlobal 3"
                    ]
                    ()
        , Test.test "a call that two modules share belongs to the module of the spec that names it" <|
            \_ ->
                let
                    other : ModuleName.Canonical
                    other =
                        ModuleName.Canonical ( "author", "proj" ) "Other"

                    -- The hoist of `closedCall` when these are the symbols of spec 0, in `home`, and spec 1, in `other`.
                    hoistWith : String -> String -> ( Maybe Mono.Global, Maybe String )
                    hoistWith first second =
                        let
                            (Mono.MonoGraph g) =
                                withSymbols [ first, second, "M_n_$_7" ] testGraph

                            reg =
                                g.registry

                            shared : Mono.MonoGraph
                            shared =
                                Mono.MonoGraph { g | registry = { reg | reverseMapping = Array.set 1 (Just ( Mono.Global other "h", fnTy )) reg.reverseMapping } }

                            ( Mono.MonoGraph g1, _ ) =
                                CafHoistRun.run { minNodes = 3, maxHoists = 100, dataOnly = False } shared
                        in
                        ( Array.get 3 g1.registry.reverseMapping |> Maybe.andThen identity |> Maybe.map Tuple.first, Array.get 3 g1.registry.symbols )
                in
                ( hoistWith "A_f_$_1" "B_h_$_2", hoistWith "C_f_$_1" "B_h_$_2" )
                    |> Expect.equal
                        ( ( Just (Mono.Global home "hoist$0"), Just "A_f_$_1_hoist_0" )
                        , ( Just (Mono.Global other "hoist$0"), Just "B_h_$_2_hoist_0" )
                        )
        , Test.test "re-running on the hoisted graph mints nothing (stability)" <|
            \_ ->
                let
                    ( g1, _ ) =
                        CafHoistRun.run { minNodes = 3, maxHoists = 100, dataOnly = False } testGraph

                    ( _, stats2 ) =
                        CafHoistRun.run { minNodes = 3, maxHoists = 100, dataOnly = False } g1
                in
                Expect.equal ( 0, 0 ) ( stats2.hoisted, stats2.sites )
        , Test.test "minNodes floor excludes small candidates" <|
            \_ ->
                let
                    ( _, stats ) =
                        CafHoistRun.run { minNodes = 10, maxHoists = 100, dataOnly = False } testGraph
                in
                Expect.equal ( 0, 0 ) ( stats.hoisted, stats.sites )
        , Test.test "maxHoists budget stops minting and counts overflow" <|
            \_ ->
                let
                    ( _, stats ) =
                        CafHoistRun.run { minNodes = 3, maxHoists = 0, dataOnly = False } testGraph
                in
                Expect.all
                    [ \_ -> Expect.equal 0 stats.hoisted
                    , \_ -> Expect.atLeast 1 stats.skippedBudget
                    ]
                    ()
        , Test.test "a body over the budget is put back, and a later equal of a minted one is still shared" <|
            \_ ->
                let
                    (Mono.MonoGraph g) =
                        testGraph

                    over =
                        Just (funcNode 1 "y" (repeated "cd"))

                    ( Mono.MonoGraph g1, stats ) =
                        CafHoistRun.run { minNodes = 3, maxHoists = 1, dataOnly = False }
                            (Mono.MonoGraph
                                { g
                                    | nodes =
                                        Array.fromList
                                            [ Just (funcNode 0 "x" closedCall), over, Just (funcNode 2 "z" closedCall) ]
                                }
                            )
                in
                Expect.all
                    [ \_ -> Expect.equal { hoisted = 1, sites = 2, deduped = 1, skippedBudget = 1 } { hoisted = stats.hoisted, sites = stats.sites, deduped = stats.deduped, skippedBudget = stats.skippedBudget }
                    , \_ -> Expect.equal (Just over) (Array.get 1 g1.nodes)
                    , \_ -> Expect.equal (Just (Just (funcNode 2 "z" (Mono.MonoVarGlobal A.zero 3 strTy)))) (Array.get 2 g1.nodes)
                    ]
                    ()
        , Test.test "OPT_DEBUG_ORDER_001: closed call reaching Debug.log through a global is not hoisted" <|
            \_ ->
                let
                    ( Mono.MonoGraph g1, stats ) =
                        CafHoistRun.run { minNodes = 3, maxHoists = 100, dataOnly = False } debugGraph

                    unchanged sid =
                        \_ ->
                            Expect.equal (Array.get sid debugGraphNodes) (Array.get sid g1.nodes)
                in
                Expect.all
                    [ \_ -> Expect.equal 3 stats.skippedDebug
                    , \_ -> Expect.equal 1 stats.hoisted
                    , \_ -> Expect.equal 1 stats.sites
                    , unchanged 0
                    , unchanged 1
                    , unchanged 3
                    , \_ ->
                        case Array.get 2 g1.nodes of
                            Just (Just (Mono.MonoDefine (Mono.MonoClosure _ (Mono.MonoCall _ _ [ Mono.MonoVarGlobal _ 7 _, Mono.MonoVarLocal _ _ ] _ _) _) _)) ->
                                Expect.pass

                            _ ->
                                Expect.fail "expected node 2's closed call of the non-logging global to be hoisted into spec 7"
                    ]
                    ()
        ]



-- ====== SYNTHETIC GRAPH ======


{-| The module the fixtures' globals and lambdas are named in.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "proj" ) "M"


{-| The `String` type, used for the fixtures' parameters, string literals and
`String` results.
-}
strTy : Mono.MonoType
strTy =
    Mono.MString


{-| The type `String -> String`, given to the function specs, their closures and
the references to the three `String` kernels.

That is not the real type of any of the three kernels. It does not matter
here, because `CafHoistRun.run` judges a call by the result type recorded on the
call itself, not by the type of the function it calls.

-}
fnTy : Mono.MonoType
fnTy =
    Mono.mFunction Mono.topLegacy [ strTy ] strTy


{-| The closed call `String.repeat 3 "ab"`, with result type `String`, which
the pass hoists when the minimum size and the hoist budget allow.

It counts four expression nodes: the call, the kernel reference and the two
literals. That reaches a minimum size of 3 but not one of 10.

-}
closedCall : Mono.MonoExpr
closedCall =
    repeated "ab"


{-| Builds the closed call `String.repeat 3 text`.
-}
repeated : String -> Mono.MonoExpr
repeated text =
    Mono.MonoCall A.zero
        (Mono.MonoVarKernel A.zero "Elm" "String" "repeat" fnTy)
        [ Mono.MonoLiteral (Mono.LInt 3) Mono.MInt
        , Mono.MonoLiteral (Mono.LStr text) strTy
        ]
        strTy
        Mono.defaultCallInfo


{-| The closed call `String.length "ab"`, with result type `Int`, which the pass
does not hoist because an `Int` result is a scalar.

It counts three expression nodes. At a minimum size of 3 it passes the size
check and is then counted in `skippedScalar`; at a minimum size of 10 the size
check rejects it first and no counter changes.

-}
closedScalarCall : Mono.MonoExpr
closedScalarCall =
    Mono.MonoCall A.zero
        (Mono.MonoVarKernel A.zero "Elm" "String" "length" fnTy)
        [ Mono.MonoLiteral (Mono.LStr "ab") strTy ]
        Mono.MInt
        Mono.defaultCallInfo


{-| Builds a function body that calls `String.append` on `closed` and the local
variable `param`. Because the call reads `param`, the call itself is never
closed.
-}
bodyUsing : String -> Mono.MonoExpr -> Mono.MonoExpr
bodyUsing param closed =
    Mono.MonoCall A.zero
        (Mono.MonoVarKernel A.zero "Elm" "String" "append" fnTy)
        [ closed
        , Mono.MonoVarLocal param strTy
        ]
        strTy
        Mono.defaultCallInfo


{-| Builds a spec defining a function of one `String` parameter, `param`, whose
body is `bodyUsing param closed`. The function captures nothing, and `uid`
numbers its anonymous lambda.
-}
funcNode : Int -> String -> Mono.MonoExpr -> Mono.MonoNode
funcNode uid param closed =
    Mono.MonoDefine
        (Mono.MonoClosure
            { lambdaId = Mono.AnonymousLambda home uid
            , srcLambda = Nothing
            , lssMember = Nothing
            , captures = []
            , params = [ ( param, strTy ) ]
            , closureKind = Nothing
            , captureAbi = Nothing
            }
            (bodyUsing param closed)
            fnTy
        )
        fnTy


{-| The three-spec graph of the tests on hoisting calls, sharing them, the size
floor and the hoist budget. The other fixtures are updates of it. Spec 0 (`f`) and spec 1 (`h`)
both contain `closedCall`, and spec 2 (`n`) contains `closedScalarCall`.

`registry.nextId` is 3 and `registry.reverseMapping` has three entries, one
per node. `CafHoistRun.run` crashes unless both match the node count.

-}
testGraph : Mono.MonoGraph
testGraph =
    Mono.MonoGraph
        { nodes =
            Array.fromList
                [ Just (funcNode 0 "x" closedCall)
                , Just (funcNode 1 "y" closedCall)
                , Just (funcNode 2 "z" closedScalarCall)
                ]
        , main = Mono.StaticMain 0
        , registry =
            { nextId = 3
            , mapping = Mono.specKeyMapEmpty
            , reverseMapping =
                Array.fromList
                    [ Just ( Mono.Global home "f", fnTy )
                    , Just ( Mono.Global home "h", fnTy )
                    , Just ( Mono.Global home "n", fnTy )
                    ]
            , countByGlobal = Kv.empty
            , lambdaPlaces = Dict.empty
            , unfiled = Array.empty
            , unitModules = Dict.empty
            , symbols = Array.empty
            }
        , ctorShapes = Mono.layoutMapEmpty
        , nextLambdaIndex = 3
        , callEdges = Array.empty
        , specHasEffects = BitSet.empty
        , specValueUsed = BitSet.empty
        , ports = []
        , flagsDecoder = Nothing
        , flagsType = Nothing
        , lssMemberOrigins = Dict.empty
        , lssMemberKinds = Dict.empty
        , lssBlockedMembers = Dict.empty
        , lssMemberHashes = Dict.empty
        , nameCensus = Dict.empty
        , listCallbacks = Dict.empty
        , memberHomes = Dict.empty
        , lambdaFacts = Mono.noLambdaFacts
        , loaded = Loaded.everything
        , repr = Mono.emptyReprInfo
        }



-- ====== DEBUG FIXTURE (OPT_DEBUG_ORDER_001) ======


{-| The `Debug.log` kernel reference, given the type `String -> String -> String`.
-}
debugLogKernel : Mono.MonoExpr
debugLogKernel =
    Mono.MonoVarKernel A.zero
        "Elm"
        "Debug"
        "log"
        (Mono.mFunction Mono.topLegacy [ strTy, strTy ] strTy)


{-| Builds a spec defining a function of one `String` parameter `s` whose body
is `body s`, with its closure numbered `uid`.
-}
helperNode : Int -> (Mono.MonoExpr -> Mono.MonoExpr) -> Mono.MonoNode
helperNode uid body =
    Mono.MonoDefine
        (Mono.MonoClosure
            { lambdaId = Mono.AnonymousLambda home uid
            , srcLambda = Nothing
            , lssMember = Nothing
            , captures = []
            , params = [ ( "s", strTy ) ]
            , closureKind = Nothing
            , captureAbi = Nothing
            }
            (body (Mono.MonoVarLocal "s" strTy))
            fnTy
        )
        fnTy


{-| Builds the closed call of spec `sid` on `"ab"`, with result type `String`.
It counts three nodes: the call, the global reference and the literal.
-}
closedGlobalCall : Int -> Mono.MonoExpr
closedGlobalCall sid =
    Mono.MonoCall A.zero
        (Mono.MonoVarGlobal A.zero sid fnTy)
        [ Mono.MonoLiteral (Mono.LStr "ab") strTy ]
        strTy
        Mono.defaultCallInfo


{-| The nodes of `debugGraph`.

  - 0: `bodyUsing "x"` of a closed call of spec 4, which calls `Debug.log`.
  - 1: `bodyUsing "y"` of a closed call of spec 5, which calls spec 4.
  - 2: `bodyUsing "z"` of a closed call of spec 6, which does not log.
  - 3: `bodyUsing "w"` of the closed call `Debug.log "ab" "cd"`.
  - 4: `logger s = Debug.log "lbl" s`.
  - 5: `viaLogger s = logger s`.
  - 6: `clean s = String.append s s`.

-}
debugGraphNodes : Array.Array (Maybe Mono.MonoNode)
debugGraphNodes =
    Array.fromList
        [ Just (funcNode 10 "x" (closedGlobalCall 4))
        , Just (funcNode 11 "y" (closedGlobalCall 5))
        , Just (funcNode 12 "z" (closedGlobalCall 6))
        , Just
            (funcNode 13
                "w"
                (Mono.MonoCall A.zero
                    debugLogKernel
                    [ Mono.MonoLiteral (Mono.LStr "ab") strTy
                    , Mono.MonoLiteral (Mono.LStr "cd") strTy
                    ]
                    strTy
                    Mono.defaultCallInfo
                )
            )
        , Just
            (helperNode 14
                (\s ->
                    Mono.MonoCall A.zero
                        debugLogKernel
                        [ Mono.MonoLiteral (Mono.LStr "lbl") strTy, s ]
                        strTy
                        Mono.defaultCallInfo
                )
            )
        , Just
            (helperNode 15
                (\s -> Mono.MonoCall A.zero (Mono.MonoVarGlobal A.zero 4 fnTy) [ s ] strTy Mono.defaultCallInfo)
            )
        , Just (helperNode 16 (\s -> bodyUsing "s" s))
        ]


{-| The seven-spec graph of the `Debug` test, `debugGraphNodes` with a
registry whose size matches.
-}
debugGraph : Mono.MonoGraph
debugGraph =
    let
        (Mono.MonoGraph base) =
            testGraph

        names =
            [ "f", "h", "n", "d", "logger", "viaLogger", "clean" ]
    in
    Mono.MonoGraph
        { base
            | nodes = debugGraphNodes
            , registry =
                { nextId = List.length names
                , mapping = Mono.specKeyMapEmpty
                , reverseMapping =
                    Array.fromList (List.map (\n -> Just ( Mono.Global home n, fnTy )) names)
                , countByGlobal = Kv.empty
                , lambdaPlaces = Dict.empty
                , unfiled = Array.empty
                , unitModules = Dict.empty
                , symbols = Array.empty
                }
            , nextLambdaIndex = 17
        }



-- ====== DATA-ONLY FIXTURE ======


{-| The data-only tests: what the mode moves, what it leaves, and the content
names.
-}
dataOnlyTests : Test
dataOnlyTests =
    let
        runData closed =
            CafHoistRun.run { minNodes = 3, maxHoists = 100, dataOnly = True } (dataGraph closed)

        bodyOf (Mono.MonoGraph g) =
            case Array.get 2 g.nodes of
                Just (Just (Mono.MonoDefine (Mono.MonoClosure _ body _) _)) ->
                    Just body

                _ ->
                    Nothing

        hoistedInto closed =
            \_ ->
                let
                    ( g1, stats ) =
                        runData closed
                in
                case ( stats.hoisted, bodyOf g1 ) of
                    ( 1, Just (Mono.MonoCall _ _ [ Mono.MonoVarGlobal _ 3 _, Mono.MonoVarLocal _ _ ] _ _) ) ->
                        Expect.pass

                    _ ->
                        Expect.fail "expected the constant data to be hoisted into spec 3"

        leftAlone closed =
            \_ ->
                let
                    ( g1, stats ) =
                        runData closed
                in
                Expect.all
                    [ \_ -> Expect.equal 0 stats.hoisted
                    , \_ -> Expect.equal 0 stats.sites
                    , \_ -> Expect.equal (bodyOf (dataGraph closed)) (bodyOf g1)
                    ]
                    ()
    in
    Test.describe "data-only mode"
        [ Test.test "a list of constructors of literals is hoisted" <| hoistedInto wordGapList
        , Test.test "a tuple of literals is hoisted" <|
            hoistedInto
                (Mono.MonoTupleCreate A.zero
                    (Mono.T2 (Mono.MonoLiteral (Mono.LStr "a") strTy) (Mono.MonoLiteral (Mono.LStr "b") strTy))
                    (Mono.mTuple (Mono.T2 strTy strTy))
                )
        , Test.test "a closed call is not hoisted" <| leftAlone closedCall
        , Test.test "a constructor of literals alone is not hoisted" <| leftAlone wordA
        , Test.test "a list holding a call is not hoisted" <|
            leftAlone (Mono.MonoList A.zero [ closedCall ] (Mono.mList strTy))
        , contentNameTests
        ]


{-| The tests of the symbols given to specs hoisted in data-only mode.
-}
contentNameTests : Test
contentNameTests =
    let
        hoistSymbol graph =
            case CafHoistRun.run { minNodes = 3, maxHoists = 100, dataOnly = True } graph of
                ( Mono.MonoGraph g1, _ ) ->
                    Array.get (Array.length g1.nodes - 1) g1.registry.symbols

        named closed =
            withSymbols [ "T_Word_$_1", "T_Gap_$_2", "T_f_$_3" ] (dataGraph closed)

        withSharer closed =
            withSharerOf home "A_a_$_0" closed

        withSharerOf sharerHome sharerSymbol closed =
            let
                (Mono.MonoGraph g) =
                    dataGraph closed

                reg =
                    g.registry
            in
            withSymbols [ "T_Word_$_1", "T_Gap_$_2", "T_f_$_3", sharerSymbol ]
                (Mono.MonoGraph
                    { g
                        | nodes = Array.push (Just (funcNode 3 "y" closed)) g.nodes
                        , registry =
                            { reg
                                | nextId = 4
                                , reverseMapping = Array.push (Just ( Mono.Global sharerHome "a", fnTy )) reg.reverseMapping
                            }
                    }
                )

        hoistSymbols specs graph =
            case CafHoistRun.run { minNodes = 3, maxHoists = 100, dataOnly = True } graph of
                ( Mono.MonoGraph g1, _ ) ->
                    List.drop specs (Array.toList g1.registry.symbols)

        otherHome =
            ModuleName.Canonical ( "author", "proj" ) "Aaa"

        otherList =
            Mono.MonoList A.zero [ Mono.MonoVarGlobal A.zero 1 tokenTy, wordA ] (Mono.mList tokenTy)
    in
    Test.describe "content names"
        [ Test.test "the hoist is named by its content" <|
            \_ ->
                case hoistSymbol (named wordGapList) of
                    Just sym ->
                        Expect.equal True (String.startsWith (moduleNameOf home ++ "_hoist_$_") sym)

                    Nothing ->
                        Expect.fail "no symbol for the hoisted spec"
        , Test.test "a sharer with a smaller symbol renames nothing" <|
            \_ -> Expect.equal (hoistSymbol (named wordGapList)) (hoistSymbol (withSharer wordGapList))
        , Test.test "different data, different name" <|
            \_ -> Expect.notEqual (hoistSymbol (named wordGapList)) (hoistSymbol (named otherList))
        , Test.test "another module with the same data has its own, and renames nothing" <|
            \_ ->
                case ( hoistSymbols 3 (named wordGapList), hoistSymbols 4 (withSharerOf otherHome "Aaa_a_$_0" wordGapList) ) of
                    ( [ alone ], [ first, second ] ) ->
                        Expect.equal ( alone, True ) ( first, String.startsWith "Aaa_hoist_$_" second )

                    other ->
                        Expect.fail ("not one hoist and two: " ++ Debug.toString other)
        , Test.test "constant data is hoisted without a limit" <|
            \_ ->
                CafHoistRun.run { minNodes = 3, maxHoists = 0, dataOnly = True } (dataGraph wordGapList)
                    |> Tuple.second
                    |> (\stats -> ( stats.hoisted, stats.skippedBudget ))
                    |> Expect.equal ( 1, 0 )
        ]


{-| Returns the name of a module without its package.
-}
moduleNameOf : ModuleName.Canonical -> String
moduleNameOf (ModuleName.Canonical _ name) =
    name


{-| Returns the graph with `syms` as its registry's symbols.
-}
withSymbols : List String -> Mono.MonoGraph -> Mono.MonoGraph
withSymbols syms (Mono.MonoGraph g) =
    let
        reg =
            g.registry
    in
    Mono.MonoGraph { g | registry = { reg | symbols = Array.fromList syms } }


{-| The custom type `Token` of the data fixture.
-}
tokenTy : Mono.MonoType
tokenTy =
    Mono.mCustom home "Token" []


{-| `Word "a"`: a call of spec 0, the constructor `Word`.
-}
wordA : Mono.MonoExpr
wordA =
    Mono.MonoCall A.zero
        (Mono.MonoVarGlobal A.zero 0 (Mono.mFunction Mono.topLegacy [ strTy ] tokenTy))
        [ Mono.MonoLiteral (Mono.LStr "a") strTy ]
        tokenTy
        Mono.defaultCallInfo


{-| `[ Word "a", Gap ]`, `Gap` being spec 1.
-}
wordGapList : Mono.MonoExpr
wordGapList =
    Mono.MonoList A.zero [ wordA, Mono.MonoVarGlobal A.zero 1 tokenTy ] (Mono.mList tokenTy)


{-| Builds a graph of the constructors `Word String` (spec 0) and `Gap` (spec 1)
and a function (spec 2) whose body is `bodyUsing "x" closed`.
-}
dataGraph : Mono.MonoExpr -> Mono.MonoGraph
dataGraph closed =
    let
        (Mono.MonoGraph g) =
            testGraph
    in
    Mono.MonoGraph
        { g
            | nodes =
                Array.fromList
                    [ Just (Mono.MonoCtor home { name = "Word", tag = 0, fieldTypes = [ strTy ] } (Mono.mFunction Mono.topLegacy [ strTy ] tokenTy))
                    , Just (Mono.MonoEnum home "Gap" 1 tokenTy)
                    , Just (funcNode 2 "x" closed)
                    ]
            , registry =
                { nextId = 3
                , mapping = Mono.specKeyMapEmpty
                , reverseMapping =
                    Array.fromList
                        [ Just ( Mono.Global home "Word", tokenTy )
                        , Just ( Mono.Global home "Gap", tokenTy )
                        , Just ( Mono.Global home "f", fnTy )
                        ]
                , countByGlobal = Kv.empty
                , lambdaPlaces = Dict.empty
                , unfiled = Array.empty
                , unitModules = Dict.empty
                , symbols = Array.empty
                }
        }
