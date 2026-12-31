module Compiler.MonoOpt.NotLoadedFixturesTest exposing (suite)

{-| The checks of `TestLogic.MonoOpt.NotLoadedReads` on a program for the two questions that the SourceIR catalogue
does not reach, and small nodes with what exactly is asked for them.

    type Work = WorkA Int | WorkB Int Int

    direct x =
        let a = WorkA x ; b = WorkB x x in
        (case a of WorkA n -> n ; _ -> 0) + (case b of WorkB n _ -> n ; _ -> 0)

    wrapped x =
        the same, with a = (let c = x + 1 in WorkA c) and b = (let d = x + 2 in WorkB d d)

The folding of known constructors first looks for one `let` that binds a known constructor's value, and walks
the function only when there is one. So what the walk asks is alone in noting a miss only in a function with two
constructors, one of them loaded. The check hides each in turn.

  - "known constructors": no result is given out that the missing constructor would have changed. In `direct`
    that is the question of what a local is bound to, in `wrapped` that of what a chain of `let`s ends in.
  - "the fixture": with everything loaded all four `case`s are folded. Without that the first test shows nothing.
  - "a callee": a call of a specialization that the program has no node for is a staged call of unknown arity. That
    is also legal code for a callee that is only not loaded, and slower. So the second must be asked for.
  - "a member's global": the hint for a call of a parameter comes from all specializations of the global that its
    lambda set names. A global without any gives no hint, and one that is not loaded must be asked for.
  - "a constructor in a constant": `C [ 1, 2 ]` is hoisted whole when `C` is a constructor. Otherwise only the list is, which
    is also legal code when `C` is only not loaded.
  - "a constant for elm/bytes": the list in `f [ 1, 2 ]` stays where it is when `f` is a function of `elm/bytes`.
  - "an alias of an alias": the arity of `h` in `h = g`, `g = f` is that of `f`. It is not unknown when `f` is not loaded.
  - "a name on a list": whether the inliner may copy a function can depend on its name alone, which must be asked for.
  - "the module of a copy": a call with too few arguments becomes a closure of the callee's module.
  - "two callees": equal calls are merged when all they call allows it. Both are asked for when neither is loaded.
  - "a template": the callback of `List.map` is what its stamp says, or else what the first function says that it is passed
    to. When one of these is not loaded there is no template, not one without a callback or with that of a later function.
  - "too small": of an expression that is too small to be hoisted nothing is asked.

-}

import Array
import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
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
import Compiler.Config as Config
import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Source as Src
import Compiler.MonoOpt.CafHoist as CafHoist
import Compiler.MonoOpt.CallStaging as CallStaging
import Compiler.MonoOpt.CsePurity as CsePurity
import Compiler.MonoOpt.InlineRun as InlineRun
import Compiler.MonoOpt.InlineSimplify as InlineSimplify
import Compiler.MonoOpt.KnownCtorRun as KnownCtorRun
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Compiler.MonoOpt.MemberArity as MemberArity
import Data.BitSet as BitSet
import Dict
import Expect
import Set
import Test exposing (Test, describe, test)
import TestLogic.MonoOpt.NotLoadedReads as NotLoadedReads
import TestLogic.TestPipeline as Pipeline


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "What a late pass asks for and is not loaded, fixtures"
        [ test "known constructors" <|
            \_ ->
                Result.map (NotLoadedReads.knownConstructors >> NotLoadedReads.noGuess) (graph ())
                    |> Expect.equal (Ok [])
        , test "the fixture" <|
            \_ ->
                Result.map (KnownCtorRun.run Nothing { fold = True } >> Tuple.second >> .folded) (graph ())
                    |> Expect.equal (Ok 4)
        , test "a callee" <|
            \_ ->
                let
                    noNodes : Reads.SpecTable CallStaging.Callee
                    noNodes =
                        Reads.fromAll (Reads.everything 0) "callee" Array.empty

                    callOf7 : Mono.MonoNode
                    callOf7 =
                        Mono.MonoDefine (call (Mono.MonoVarGlobal A.zero 7 (function []))) Mono.MInt
                in
                [ noNodes, Reads.loadedOnly BitSet.empty noNodes ]
                    |> List.map (\callees -> hintOf callees (Reads.globalsFromAll (Reads.everything 0) "globals" Dict.empty) callOf7)
                    |> Expect.equal [ Ok ( Mono.CallSegmentationUnknown, Nothing ), Err [ Reads.OfSpec "callee" 7 ] ]
        , test "a member's global" <|
            \_ ->
                let
                    one : Reads.GlobalTable (List (Result String Int))
                    one =
                        Reads.globalsFromAll (Reads.everything 0) "globals" (Dict.singleton globalKey [ Ok 1 ])

                    callOfParameter : Mono.MonoNode
                    callOfParameter =
                        Mono.MonoTailFunc [ ( "f", function [ 8 ] ) ] (call (Mono.MonoVarLocal "f" (function [ 8 ]))) Mono.MInt
                in
                [ one, Reads.globalsFromAll (Reads.everything 0) "globals" Dict.empty, Reads.globalsLoadedOnly "globals" Set.empty one ]
                    |> List.map (\globals -> hintOf (Reads.fromAll (Reads.everything 0) "callee" Array.empty) globals callOfParameter)
                    |> Expect.equal
                        [ Ok ( Mono.CallGenericApply, Just 1 )
                        , Ok ( Mono.CallGenericApply, Nothing )
                        , Err [ Reads.OfGlobal "globals" globalKey ]
                        ]
        , test "a constructor in a constant" <|
            \_ ->
                [ hoistedFrom 3 { constructors = constructor7, bytesFunctions = noSpecs }
                , hoistedFrom 3 { constructors = Reads.fromAll (Reads.everything 0) "constructor" Array.empty, bytesFunctions = noSpecs }
                , hoistedFrom 3 { constructors = Reads.loadedOnly BitSet.empty constructor7, bytesFunctions = noSpecs }
                ]
                    |> Expect.equal [ Ok [ callWithList ], Ok [ list ], Err [ Reads.OfSpec "constructor" 7 ] ]
        , test "a constant for elm/bytes" <|
            \_ ->
                let
                    noConstructors : Reads.SpecTable String
                    noConstructors =
                        Reads.fromAll (Reads.everything 0) "constructor" Array.empty

                    only7 : Reads.SpecSet
                    only7 =
                        Reads.setFromAll (Reads.everything 0) "of elm/bytes" (BitSet.insertGrowing 7 BitSet.empty)
                in
                [ hoistedFrom 3 { constructors = noConstructors, bytesFunctions = only7 }
                , hoistedFrom 3 { constructors = noConstructors, bytesFunctions = Reads.setLoadedOnly BitSet.empty only7 }
                ]
                    |> Expect.equal [ Ok [], Err [ Reads.OfSpec "of elm/bytes" 7 ] ]
        , test "an alias of an alias" <|
            \_ ->
                [ inlinerTables, { inlinerTables | summaries = Reads.loadedOnly (bits [ 1, 2 ]) inlinerTables.summaries } ]
                    |> List.map (\tables -> answer (Reads.ofSpec 2 (inlinerWith identity tables).specArities))
                    |> Expect.equal [ Ok (Just 2), Err [ Reads.OfSpec "inline summary" 0 ] ]
        , test "a name on a list" <|
            \_ ->
                let
                    isCandidate : (Config.InlineConfig -> Config.InlineConfig) -> InlineRun.Tables -> Result (List Reads.Asked) Bool
                    isCandidate change tables =
                        answer (Reads.ofSpec 0 (inlinerWith change tables).inlineCandidates) |> Result.map ((/=) Nothing)

                    noNames : InlineRun.Tables
                    noNames =
                        { inlinerTables | names = Reads.loadedOnly BitSet.empty inlinerTables.names }

                    never : Config.InlineConfig -> Config.InlineConfig
                    never config =
                        { config | blacklist = [ "M.f" ] }

                    whateverSize : Config.InlineConfig -> Config.InlineConfig
                    whateverSize config =
                        { config | postMonoThreshold = 0, whitelist = [ "M.f" ] }
                in
                [ isCandidate never inlinerTables, isCandidate never noNames, isCandidate whateverSize inlinerTables, isCandidate whateverSize noNames ]
                    |> Expect.equal [ Ok False, Err [ Reads.OfSpec "name" 0 ], Ok True, Err [ Reads.OfSpec "name" 0 ] ]
        , test "the module of a copy" <|
            \_ ->
                let
                    whole : InlineSimplify.RewriteCtx
                    whole =
                        inlinerWith (\config -> { config | preserveSets = False }) inlinerTables

                    changed : InlineSimplify.RewriteCtx -> Result (List Reads.Asked) Bool
                    changed ctx =
                        InlineSimplify.optimizeNode 5 partialCall ctx |> Reads.map (\( node, _ ) -> node /= partialCall) |> settle
                in
                [ changed whole, changed { whole | names = Reads.loadedOnly BitSet.empty whole.names } ]
                    |> Expect.equal [ Ok True, Err [ Reads.OfSpec "name" 0 ] ]
        , test "two callees" <|
            \_ ->
                let
                    callOf : Int -> Mono.MonoExpr -> Mono.MonoExpr
                    callOf specId arg =
                        Mono.MonoCall A.zero (Mono.MonoVarGlobal A.zero specId (function [])) [ arg ] Mono.MInt Mono.defaultCallInfo
                in
                answer (CsePurity.isSafeExpr (Reads.setNoneLoaded "mergeable") (callOf 7 (callOf 8 (Mono.MonoLiteral (Mono.LInt 1) Mono.MInt))))
                    |> Result.mapError (List.map Reads.askedText >> List.sort)
                    |> Expect.equal (Err [ "mergeable of specialization 7", "mergeable of specialization 8" ])
        , test "a template" <|
            \_ ->
                let
                    callee : ListTemplate.Tables -> Result (List String) (Maybe (Maybe Mono.CallbackStamp))
                    callee tables =
                        answer (Reads.ofSpec 0 (ListTemplate.templates tables))
                            |> Result.map (Maybe.map .callee)
                            |> Result.mapError (List.map Reads.askedText >> List.sort)

                    whole : ListTemplate.Tables
                    whole =
                        listMap [ ListTemplate.Into 1 [ 0 ], ListTemplate.Into 2 [ 0 ] ]

                    onlyRows : List Int -> ListTemplate.Tables
                    onlyRows loaded =
                        { whole | rows = Reads.loadedOnly (bits loaded) whole.rows }
                in
                [ whole
                , { whole | globals = Reads.loadedOnly BitSet.empty whole.globals }
                , { whole | stamps = Reads.loadedOnly BitSet.empty whole.stamps }
                , onlyRows [ 0, 2 ]
                , onlyRows [ 0, 1 ]
                , onlyRows [ 0 ]
                ]
                    |> List.map callee
                    |> Expect.equal
                        [ Ok (Just (Just (Mono.CallbackSpec 2)))
                        , Err [ "global of specialization 0" ]
                        , Err [ "callback stamp of specialization 0" ]
                        , Err [ "list template of specialization 1" ]
                        , Err [ "list template of specialization 2" ]
                        , Err [ "list template of specialization 1", "list template of specialization 2" ]
                        ]
        , test "too small" <|
            \_ ->
                hoistedFrom 6 { constructors = Reads.loadedOnly BitSet.empty constructor7, bytesFunctions = noSpecs }
                    |> Expect.equal (Ok [])
        ]


{-| Returns what a table has, or what is not loaded.
-}
answer : Reads.Read a -> Result (List Reads.Asked) (Maybe a)
answer read =
    case read of
        Reads.Known a ->
            Ok (Just a)

        Reads.Absent ->
            Ok Nothing

        Reads.NotLoaded miss ->
            Err (Reads.missed miss)


{-| Returns the set of these numbers.
-}
bits : List Int -> BitSet.BitSet
bits =
    List.foldl BitSet.insertGrowing BitSet.empty


{-| The inliner's tables of `f x y = x`, `g = f` and `h = g`, which have the SpecIds 0, 1 and 2.
-}
inlinerTables : InlineRun.Tables
inlinerTables =
    let
        info : Mono.ClosureInfo
        info =
            { lambdaId = Mono.AnonymousLambda home 1
            , srcLambda = Nothing
            , lssMember = Nothing
            , captures = []
            , params = [ ( "x", Mono.MInt ), ( "y", Mono.MInt ) ]
            , closureKind = Nothing
            , captureAbi = Nothing
            }

        nodes : Array.Array (Maybe Mono.MonoNode)
        nodes =
            Array.fromList
                [ Just (Mono.MonoDefine (Mono.MonoClosure info (Mono.MonoVarLocal "x" Mono.MInt) function2) function2)
                , Just (Mono.MonoDefine (Mono.MonoVarGlobal A.zero 0 function2) function2)
                , Just (Mono.MonoDefine (Mono.MonoVarGlobal A.zero 1 function2) function2)
                ]
    in
    { summaries = Reads.fromAll (Reads.everything 0) "inline summary" (Array.indexedMap (\specId -> Maybe.map (InlineSimplify.summaryOf Config.default.inline specId)) nodes)
    , recursive = Reads.setFromAll (Reads.everything 0) "recursive" BitSet.empty
    , names = Reads.fromAll (Reads.everything 0) "name" (Array.fromList (List.map (\name -> Just ( Mono.Global home name, function2 )) [ "f", "g", "h" ]))
    }


{-| The inliner with these tables, and with `change` made to its default configuration.
-}
inlinerWith : (Config.InlineConfig -> Config.InlineConfig) -> InlineRun.Tables -> InlineSimplify.RewriteCtx
inlinerWith change tables =
    InlineSimplify.startCtx (change Config.default.inline) "author/project" tables 100


function2 : Mono.MonoType
function2 =
    Mono.mFunction (Mono.LSet []) [ Mono.MInt, Mono.MInt ] Mono.MInt


{-| A definition of the call of `f` with one argument.
-}
partialCall : Mono.MonoNode
partialCall =
    Mono.MonoDefine
        (Mono.MonoCall A.zero (Mono.MonoVarGlobal A.zero 0 function2) [ Mono.MonoLiteral (Mono.LInt 1) Mono.MInt ] (function []) Mono.defaultCallInfo)
        (function [])


{-| Returns what is hoisted from a function that returns `callWithList`, of what has at least `minNodes` nodes, or what is not
loaded.
-}
hoistedFrom : Int -> { constructors : Reads.SpecTable String, bytesFunctions : Reads.SpecSet } -> Result (List Reads.Asked) (List Mono.MonoExpr)
hoistedFrom minNodes tables =
    Mono.MonoTailFunc [ ( "n", Mono.MInt ) ] callWithList Mono.MUnit
        |> CafHoist.hoistNode { minNodes = minNodes, firstHoist = 100, mode = CafHoist.ConstantData tables }
        |> settle
        |> Result.map (.minted >> List.map .expr)


{-| The list `[ 1, 2 ]`, of three nodes.
-}
list : Mono.MonoExpr
list =
    Mono.MonoList A.zero [ Mono.MonoLiteral (Mono.LInt 1) Mono.MInt, Mono.MonoLiteral (Mono.LInt 2) Mono.MInt ] (Mono.mList Mono.MInt)


{-| The call of specialization 7 with `list`, of five nodes.
-}
callWithList : Mono.MonoExpr
callWithList =
    Mono.MonoCall A.zero (Mono.MonoVarGlobal A.zero 7 (Mono.mFunction (Mono.LSet []) [ Mono.mList Mono.MInt ] Mono.MUnit)) [ list ] Mono.MUnit Mono.defaultCallInfo


{-| The table in which only specialization 7 is a constructor.
-}
constructor7 : Reads.SpecTable String
constructor7 =
    Reads.fromAll (Reads.everything 0) "constructor" (Array.push (Just "M_C_$_1") (Array.repeat 7 Nothing))


noSpecs : Reads.SpecSet
noSpecs =
    Reads.setFromAll (Reads.everything 0) "of elm/bytes" BitSet.empty


{-| The tables of the templates for `List.map`, which has the SpecId 0 and these hints for its callback. Of the
specializations 1 and 2 the first says nothing of its parameter, and the second that it can only be the specialization 2.
-}
listMap : List ListTemplate.Hint -> ListTemplate.Tables
listMap hints =
    let
        row : List ListTemplate.Hint -> Maybe ListTemplate.Row
        row of_ =
            Just { params = [ function [], Mono.mList Mono.MInt ], resultElem = 1, hints = [ of_, [] ] }
    in
    { globals = Reads.fromAll (Reads.everything 0) "global" (Array.fromList [ Just (Mono.Global (ModuleName.Canonical Pkg.core "List") "map"), Nothing, Nothing ])
    , stamps = Reads.fromAll (Reads.everything 0) "callback stamp" (Array.repeat 3 Nothing)
    , rows = Reads.fromAll (Reads.everything 0) "list template" (Array.fromList [ row hints, row [], row [ ListTemplate.Passed (Mono.CallbackSpec 2) ] ])
    }


{-| Returns the type `Int -> Int` with these members in its lambda set.
-}
function : List Int -> Mono.MonoType
function members =
    Mono.mFunction (Mono.LSet members) [ Mono.MInt ] Mono.MInt


{-| Returns the call of `callee` with 1.
-}
call : Mono.MonoExpr -> Mono.MonoExpr
call callee =
    Mono.MonoCall A.zero callee [ Mono.MonoLiteral (Mono.LInt 1) Mono.MInt ] Mono.MInt Mono.defaultCallInfo


{-| The module of the global that member 8 stands for.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "project" ) "M"


{-| That global, as the tables name it.
-}
globalKey : ( String, String )
globalKey =
    ( ModuleName.toComparableCanonical home, "f" )


{-| Returns the kind of the call that the node is, and its arity hint, or what is not loaded.
-}
hintOf : Reads.SpecTable CallStaging.Callee -> Reads.GlobalTable (List (Result String Int)) -> Mono.MonoNode -> Result (List Reads.Asked) ( Mono.CallKind, Maybe Int )
hintOf callees globals node =
    let
        arities : Reads.MemberTable MemberArity.MemberArity
        arities =
            MemberArity.arities
                { closures = Reads.membersFromAll (Reads.everything 0) "closures" Dict.empty
                , origins = Reads.membersFromAll (Reads.everything 0) "origins" (Dict.singleton 8 (Mono.OriginGlobal home "f"))
                , globals = globals
                }

        ofCall : Mono.MonoExpr -> ( Mono.CallKind, Maybe Int )
        ofCall expr =
            case expr of
                Mono.MonoCall _ _ _ _ info ->
                    ( info.callKind, info.setArity )

                _ ->
                    ( Mono.CallDirectFlat, Nothing )
    in
    settle (CallStaging.annotateNode callees arities node)
        |> Result.map
            (\annotated ->
                case annotated of
                    Mono.MonoDefine body _ ->
                        ofCall body

                    Mono.MonoTailFunc _ body _ ->
                        ofCall body

                    _ ->
                        ( Mono.CallDirectFlat, Nothing )
            )


{-| Returns the monomorphized graph of the program, before any representation pass.
-}
graph : () -> Result String Mono.MonoGraph
graph _ =
    Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) program
        |> Result.map .monoGraph


{-| The program shown in the module docstring, with a `testValue` that calls both functions.
-}
program : Src.Module
program =
    let
        tInt : Src.Type
        tInt =
            tType "Int" []

        firstOf : String -> String -> List Src.Pattern -> Src.Expr
        firstOf local ctor rest =
            caseExpr (varExpr local) [ ( pCtor ctor (pVar "n" :: rest), varExpr "n" ), ( pAnything, intExpr 0 ) ]

        twoCases : String -> Src.Expr -> Src.Expr -> TypedDef
        twoCases name a b =
            { name = name
            , args = [ pVar "x" ]
            , tipe = tLambda tInt tInt
            , body =
                letExpr [ define "a" [] a, define "b" [] b ]
                    (binopsExpr [ ( firstOf "a" "WorkA" [], "+" ) ] (firstOf "b" "WorkB" [ pAnything ]))
            }

        plus : String -> Int -> Src.Expr -> Src.Expr
        plus local n =
            letExpr [ define local [] (binopsExpr [ ( varExpr "x", "+" ) ] (intExpr n)) ]

        testValue : TypedDef
        testValue =
            { name = "testValue"
            , args = []
            , tipe = tInt
            , body = binopsExpr [ ( callExpr (varExpr "direct") [ intExpr 1 ], "+" ) ] (callExpr (varExpr "wrapped") [ intExpr 2 ])
            }
    in
    makeModuleWithTypedDefsUnionsAliases "TestMod"
        [ twoCases "direct" (callExpr (ctorExpr "WorkA") [ varExpr "x" ]) (callExpr (ctorExpr "WorkB") [ varExpr "x", varExpr "x" ])
        , twoCases "wrapped"
            (plus "c" 1 (callExpr (ctorExpr "WorkA") [ varExpr "c" ]))
            (plus "d" 2 (callExpr (ctorExpr "WorkB") [ varExpr "d", varExpr "d" ]))
        , testValue
        ]
        [ { name = "Work", args = [], ctors = [ { name = "WorkA", args = [ tInt ] }, { name = "WorkB", args = [ tInt, tInt ] } ] } ]
        []


{-| Returns the result, or, when something is not loaded, what to load.
-}
settle : Reads.Noted a -> Result (List Reads.Asked) a
settle result =
    case Reads.outcome result of
        Reads.Whole a ->
            Ok a

        Reads.ToLoad missing ->
            Err missing
