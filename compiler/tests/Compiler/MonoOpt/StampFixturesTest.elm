module Compiler.MonoOpt.StampFixturesTest exposing (suite)

{-| The checks of `TestLogic.MonoOpt.NotLoadedReads` for the stamps of calls (`Compiler.MonoOpt.AbiCloning`) and for what a
node says of its closures (`Compiler.MonoOpt.Instances`), on a graph made by hand that has a node for each question they ask.

A node often asks the same thing twice, and a program from source more so. A lost note does not show then, since the other
question notes the same. Here each question is alone in its node:

  - `JsArray.map` with a global whose type alone says nothing: the parameters of that global (`direct`), and of one applied to an
    argument (`directPartial`).
  - The same with a local function that stands for a global: all the specializations of the global, and then the
    parameters of the one that fits (`byType`).
  - `JsArray.map` through the global that stands for the kernel function (`alias`).
  - A call of a local function that stands for a closure (`ofClosure`), for a global (`ofGlobal`), for a record accessor (`ofAccessor`)
    and for a partial application of a global (`ofPartial`), and one that stands for nothing (`ofNothing`).
  - A call of a local function with two members (`ofTwo`), which is only counted. Its argument is a function of one member, since
    a node without any is not looked at.
  - Two closures of one member that call different functions (`holder`), two that differ only in the source lambda of the
    closure they return (`nested`), which has no member, since its type would show the member too, and a copy of a closure in another node (`copy`).

"the fixture" says what the whole tables make of each node. Without it, a node that is not what it is meant for would show nothing.

"a second specialization" shows the reason for the rows about a global. A call can be stamped with a partial application of a global when one
specialization fits. With two that fit, and only one of them loaded, the pass must not find "exactly one". The row has both, and
"its node is not loaded" is for one that has a row in the registry and whose node is not loaded: its signature must be asked for.

"a copy elsewhere" is the same for a member: a node anywhere whose copy of the closure captures something else takes the stamp away.

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Core.Id as Id
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Reads as Reads
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.MonoOpt.AbiCloningRun as AbiCloningRun
import Compiler.MonoOpt.LambdaHomeRun as LambdaHomeRun
import Data.BitSet as BitSet
import Dict exposing (Dict)
import Expect
import Kv
import Test exposing (Test, describe, test)
import TestLogic.MonoOpt.NotLoadedReads as NotLoadedReads


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "What the stamping of calls asks for and is not loaded, fixtures"
        [ test "stamps" <| \_ -> Expect.equal [] (NotLoadedReads.noGuess (NotLoadedReads.stamps graph))
        , test "homes that calls name" <| \_ -> Expect.equal [] (NotLoadedReads.noGuess (NotLoadedReads.calledHomes graph))
        , test "closures" <| \_ -> Expect.equal [] (NotLoadedReads.noGuess (NotLoadedReads.closures graph))
        , test "the fixture" <|
            \_ ->
                Expect.equal
                    [ ( "direct", "callback spec 1" )
                    , ( "directPartial", "callback pap 2" )
                    , ( "byType", "callback spec 1" )
                    , ( "alias", "callback spec 1" )
                    , ( "ofClosure", "stamped" )
                    , ( "ofGlobal", "global 1" )
                    , ( "ofAccessor", "global 4" )
                    , ( "ofPartial", "stamped" )
                    , ( "ofNothing", "as it was" )
                    , ( "ofTwo", "as it was" )
                    ]
                    (outcomes graph)
        , test "a second specialization" <|
            \_ ->
                Expect.equal (Just "as it was")
                    (outcomes (withNode ( Mono.Global home "add", function2 ) (functionNode 9 [ Mono.MInt, Mono.MInt ]) graph)
                        |> Dict.fromList
                        |> Dict.get "ofPartial"
                    )
        , test "its node is not loaded" <|
            \_ ->
                let
                    ((Mono.MonoGraph g) as given) =
                        withNode ( Mono.Global home "add", function2 ) (functionNode 9 [ Mono.MInt, Mono.MInt ]) graph

                    whole : AbiCloning.Tables
                    whole =
                        AbiCloningRun.tablesOf (Reads.loadedOf given) given

                    added : Int
                    added =
                        Array.length g.nodes - 1

                    -- What the maker gives when the node of the second is taken out.
                    part : AbiCloning.Tables
                    part =
                        AbiCloningRun.tablesOf
                            (Reads.onlySpecs (Array.length g.nodes) (List.foldl BitSet.insertGrowing BitSet.empty (List.range 0 (added - 1))))
                            (Mono.MonoGraph { g | nodes = Array.set added Nothing g.nodes })

                    stamp : Mono.MonoNode -> Result (List Reads.Asked) Mono.MonoNode
                    stamp node =
                        AbiCloning.startState { census = False, report = False, stableKinds = True }
                            { whole | signatures = part.signatures }
                            { nextSpec = 100, nextLambda = 1000, kept = Dict.empty }
                            AbiCloning.emptyStats
                            |> AbiCloning.stampNode { specId = 0, hostGlobal = "" } node
                            |> Reads.map Tuple.first
                            |> settled
                in
                List.map (Tuple.second >> (\call -> stamp (Mono.MonoDefine call Mono.MInt))) (List.filter (\( name, _ ) -> name == "ofPartial") calls)
                    |> Expect.equal [ Err [ Reads.OfSpec "signature" added ] ]
        , test "the type of a node is not loaded" <|
            \_ ->
                let
                    (Mono.MonoGraph g) =
                        graph

                    homeTypesOf : Dict Int Mono.HomeType -> Reads.Loaded -> Reads.SpecTable Mono.HomeType
                    homeTypesOf homeTypes loaded =
                        let
                            facts : Mono.LambdaFacts
                            facts =
                                g.lambdaFacts
                        in
                        (LambdaHomeRun.keysOf loaded (Mono.MonoGraph { g | lambdaFacts = { facts | homeTypes = homeTypes } })).homeTypes
                in
                [ Reads.ofSpec 5 (homeTypesOf (Dict.singleton 5 Mono.Unfixed) (Reads.loadedOf graph))
                , Reads.ofSpec 5 (homeTypesOf Dict.empty (Reads.loadedOf graph))
                , Reads.ofSpec 5 (homeTypesOf Dict.empty (Reads.onlySpecs (Array.length g.nodes) (BitSet.insertGrowing 4 BitSet.empty)))
                ]
                    |> List.map isLoaded
                    |> Expect.equal [ True, True, False ]
        , test "a copy elsewhere" <|
            \_ ->
                Expect.equal (Just "as it was")
                    (outcomes (withNode ( Mono.Global home "other", listInt ) (holding [ closure lone 91 [ ( "extra", Mono.MInt ) ] 1 ]) graph)
                        |> Dict.fromList
                        |> Dict.get "ofClosure"
                    )
        ]



-- ====== WHAT BECOMES OF A CALL ======


{-| Returns what the pass does with the call in each node of `calls`.
-}
outcomes : Mono.MonoGraph -> List ( String, String )
outcomes given =
    let
        (Mono.MonoGraph g) =
            Tuple.first (AbiCloningRun.abiCloningPass Nothing { reverseWalk = False, census = False, report = False, stableKinds = True } given)

        outcomeAt : Int -> String
        outcomeAt specId =
            case Array.get specId g.nodes |> Maybe.andThen identity of
                Just (Mono.MonoDefine (Mono.MonoCall _ callee _ _ info) _) ->
                    outcomeOf callee info

                _ ->
                    "no call"
    in
    List.indexedMap (\i ( name, _ ) -> ( name, outcomeAt (firstCall + i) )) calls


outcomeOf : Mono.MonoExpr -> Mono.CallInfo -> String
outcomeOf callee info =
    case ( info.callbackStamp, info.fastEvaluator, callee ) of
        ( Just (Mono.CallbackSpec specId), _, _ ) ->
            "callback spec " ++ String.fromInt specId

        ( Just (Mono.CallbackPap specId _), _, _ ) ->
            "callback pap " ++ String.fromInt specId

        ( Just (Mono.CallbackLambda _ _ _), _, _ ) ->
            "callback lambda"

        ( Nothing, Just _, _ ) ->
            "stamped"

        ( Nothing, Nothing, Mono.MonoVarGlobal _ specId _ ) ->
            "global " ++ String.fromInt specId

        _ ->
            "as it was"



-- ====== THE GRAPH ======


{-| The members: a closure alone in its home, two closures of one member in their home, a global, an accessor, a partial application of
a global, and one with no origin whose key says that it is a lambda.
-}
lone : Int
lone =
    20


twins : Int
twins =
    21


ofInc : Int
ofInc =
    22


ofField : Int
ofField =
    23


ofAdd1 : Int
ofAdd1 =
    24


unknown : Int
unknown =
    25


{-| Two closures of one member, in their home, and the source lambdas of the closures that they return.
-}
outer : Int
outer =
    26


innerA : Int
innerA =
    27


innerB : Int
innerB =
    28


{-| The nodes with a call, by name. The first has SpecId `firstCall`.
-}
calls : List ( String, Mono.MonoExpr )
calls =
    [ ( "direct", mapArray kernelMap (Mono.MonoVarGlobal A.zero 1 (withMembers [ unknown ] function1)) )
    , ( "directPartial", mapArray kernelMap (applied (Mono.MonoVarGlobal A.zero 2 (open function2)) (withMembers [ unknown ] function1)) )
    , ( "byType", mapArray kernelMap (local ofInc) )
    , ( "alias", mapArray (Mono.MonoVarGlobal A.zero 3 mapType) (Mono.MonoVarGlobal A.zero 1 (withMembers [ unknown ] function1)) )
    , ( "ofClosure", applied (local lone) Mono.MInt )
    , ( "ofGlobal", applied (local ofInc) Mono.MInt )
    , ( "ofAccessor", Mono.MonoCall A.zero (Mono.MonoVarLocal "f" (withMembers [ ofField ] accessor)) [ Mono.MonoVarLocal "r" record ] Mono.MInt Mono.defaultCallInfo )
    , ( "ofPartial", applied (local ofAdd1) Mono.MInt )
    , ( "ofNothing", applied (local unknown) Mono.MInt )
    , ( "ofTwo", Mono.MonoCall A.zero (Mono.MonoVarLocal "f" (withMembers [ lone, unknown ] function1)) [ local unknown ] Mono.MInt Mono.defaultCallInfo )
    ]


firstCall : Int
firstCall =
    9


graph : Mono.MonoGraph
graph =
    let
        entries : List ( ( Mono.Global, Mono.MonoType ), Mono.MonoNode )
        entries =
            [ ( ( Mono.Global home "main", Mono.MInt ), Mono.MonoDefine one Mono.MInt )
            , ( ( Mono.Global home "inc", function1 ), functionNode 1 [ Mono.MInt ] )
            , ( ( Mono.Global home "add", function2 ), functionNode 2 [ Mono.MInt, Mono.MInt ] )
            , ( ( Mono.Global (ModuleName.Canonical Pkg.core "Elm.JsArray") "map", mapType ), Mono.MonoExtern mapType )
            , ( ( Mono.Accessor "field", accessor ), functionNode 4 [ record ] )
            , ( ( Mono.Global home "loneHome", listInt ), holding [ closure lone 50 [] 1 ] )
            , ( ( Mono.Global home "holder", listInt ), holding [ closure twins 51 [] 1, closure twins 52 [] 2 ] )
            , ( ( Mono.Global home "copy", listInt ), holding [ closure lone 53 [] 1 ] )
            , ( ( Mono.Global home "nested", listInt ), holding [ returning outer 54 (unnumbered innerA 55), returning outer 56 (unnumbered innerB 57) ] )
            ]
                ++ List.map (\( name, call ) -> ( ( Mono.Global home name, Mono.MInt ), Mono.MonoDefine call Mono.MInt )) calls
    in
    Mono.MonoGraph
        { nodes = Array.fromList (List.map (Tuple.second >> Just) entries)
        , main = Mono.StaticMain 0
        , registry =
            { nextId = List.length entries
            , mapping = Mono.specKeyMapEmpty
            , reverseMapping = Array.fromList (List.map (Tuple.first >> Just) entries)
            , countByGlobal = Kv.empty
            , lambdaPlaces = Dict.empty
            , unfiled = Array.empty
            , unitModules = Dict.empty
            , symbols = Array.fromList (List.indexedMap (\specId _ -> "M_s_$_" ++ String.fromInt specId) entries)
            }
        , ctorShapes = Mono.layoutMapEmpty
        , nextLambdaIndex = 100
        , callEdges = Array.empty
        , specHasEffects = BitSet.empty
        , specValueUsed = BitSet.empty
        , ports = []
        , flagsDecoder = Nothing
        , flagsType = Nothing
        , lssMemberOrigins =
            Dict.fromList
                [ ( ofInc, Mono.OriginGlobal home "inc" )
                , ( ofField, Mono.OriginAccessor "field" )
                , ( ofAdd1, Mono.OriginPap home "add" 1 True )
                ]
        , lssMemberKinds = Dict.singleton unknown ("l|" ++ String.fromInt lone)
        , lssBlockedMembers = Dict.empty
        , lssMemberHashes = Dict.fromList (List.map (\m -> ( m, 1000 + m )) [ lone, twins, ofInc, ofField, ofAdd1, unknown, outer, innerA, innerB ])
        , nameCensus = Dict.empty
        , listCallbacks = Dict.empty
        , memberHomes = Dict.fromList [ ( lone, 5 ), ( twins, 6 ), ( outer, 8 ) ]
        , lambdaFacts = Mono.noLambdaFacts
        , loaded = Loaded.everything
        , repr = Mono.emptyReprInfo
        }


{-| Returns the graph with one more specialization after the others.
-}
withNode : ( Mono.Global, Mono.MonoType ) -> Mono.MonoNode -> Mono.MonoGraph -> Mono.MonoGraph
withNode entry node (Mono.MonoGraph g) =
    let
        registry : Mono.SpecializationRegistry
        registry =
            g.registry
    in
    Mono.MonoGraph
        { g
            | nodes = Array.push (Just node) g.nodes
            , registry =
                { registry
                    | nextId = registry.nextId + 1
                    , reverseMapping = Array.push (Just entry) registry.reverseMapping
                    , symbols = Array.push ("M_s_$_" ++ String.fromInt registry.nextId) registry.symbols
                }
        }



-- ====== PARTS ======


home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "project" ) "M"


one : Mono.MonoExpr
one =
    Mono.MonoLiteral (Mono.LInt 1) Mono.MInt


listInt : Mono.MonoType
listInt =
    Mono.mList Mono.MInt


record : Mono.MonoType
record =
    Mono.mRecord (Dict.singleton "field" Mono.MInt)


{-| `Int -> Int`, `Int -> Int -> Int` with both parameters in one stage, the type of the accessor, and that of `JsArray.map`.
-}
function1 : Mono.MonoType
function1 =
    Mono.mFunction (Mono.LSet []) [ Mono.MInt ] Mono.MInt


function2 : Mono.MonoType
function2 =
    Mono.mFunction (Mono.LSet []) [ Mono.MInt, Mono.MInt ] Mono.MInt


accessor : Mono.MonoType
accessor =
    Mono.mFunction (Mono.LSet []) [ record ] Mono.MInt


mapType : Mono.MonoType
mapType =
    open (Mono.mFunction (Mono.LSet []) [ open function1, listInt ] listInt)


{-| Returns a function type with this lambda set, or with none that is known.
-}
withMembers : List Int -> Mono.MonoType -> Mono.MonoType
withMembers members =
    withAnnotation (Mono.LSet members)


open : Mono.MonoType -> Mono.MonoType
open =
    withAnnotation Mono.topLegacy


withAnnotation : Mono.LambdaSetAnno -> Mono.MonoType -> Mono.MonoType
withAnnotation annotation tipe =
    case tipe of
        Mono.MFunction _ params result ->
            Mono.MFunction annotation params result

        _ ->
            tipe


{-| A local function of type `Int -> Int` that only this member can be.
-}
local : Int -> Mono.MonoExpr
local member =
    Mono.MonoVarLocal "f" (withMembers [ member ] function1)


{-| The call of a function with 1.
-}
applied : Mono.MonoExpr -> Mono.MonoType -> Mono.MonoExpr
applied callee result =
    Mono.MonoCall A.zero callee [ one ] result Mono.defaultCallInfo


kernelMap : Mono.MonoExpr
kernelMap =
    Mono.MonoVarKernel A.zero "Elm" "JsArray" "map" mapType


mapArray : Mono.MonoExpr -> Mono.MonoExpr -> Mono.MonoExpr
mapArray callee callback =
    Mono.MonoCall A.zero callee [ callback, Mono.MonoVarLocal "array" listInt ] listInt Mono.defaultCallInfo


{-| A definition whose value is a function with these parameters. Its closure is of no member.
-}
functionNode : Int -> List Mono.MonoType -> Mono.MonoNode
functionNode uid params =
    let
        tipe : Mono.MonoType
        tipe =
            open (Mono.mFunction (Mono.LSet []) params Mono.MInt)
    in
    Mono.MonoDefine
        (Mono.MonoClosure
            { lambdaId = Mono.AnonymousLambda home uid
            , srcLambda = Nothing
            , lssMember = Nothing
            , captures = []
            , params = List.indexedMap (\i param -> ( "p" ++ String.fromInt i, param )) params
            , closureKind = Nothing
            , captureAbi = Nothing
            }
            one
            tipe
        )
        tipe


{-| A closure of this member that takes an `Int` and calls specialization `callee` with it.
-}
closure : Int -> Int -> List ( String, Mono.MonoType ) -> Mono.SpecId -> Mono.MonoExpr
closure member uid captured callee =
    Mono.MonoClosure
        { lambdaId = Mono.AnonymousLambda home uid
        , srcLambda = Just (Id.fromComparable member)
        , lssMember = Just member
        , captures = List.map (\( name, tipe ) -> ( name, Mono.MonoVarLocal name tipe, False )) captured
        , params = [ ( "x", Mono.MInt ) ]
        , closureKind = Nothing
        , captureAbi = Nothing
        }
        (Mono.MonoCall A.zero (Mono.MonoVarGlobal A.zero callee (open function1)) [ Mono.MonoVarLocal "x" Mono.MInt ] Mono.MInt Mono.defaultCallInfo)
        (withMembers [ member ] function1)


{-| A closure of this member that takes an `Int` and returns another closure.
-}
returning : Int -> Int -> Mono.MonoExpr -> Mono.MonoExpr
returning member uid inner =
    Mono.MonoClosure
        { lambdaId = Mono.AnonymousLambda home uid
        , srcLambda = Just (Id.fromComparable member)
        , lssMember = Just member
        , captures = []
        , params = [ ( "y", Mono.MInt ) ]
        , closureKind = Nothing
        , captureAbi = Nothing
        }
        inner
        (Mono.mFunction (Mono.LSet [ member ]) [ Mono.MInt ] (open function1))


{-| A closure of this source lambda that has no member. It returns its parameter.
-}
unnumbered : Int -> Int -> Mono.MonoExpr
unnumbered source uid =
    Mono.MonoClosure
        { lambdaId = Mono.AnonymousLambda home uid
        , srcLambda = Just (Id.fromComparable source)
        , lssMember = Nothing
        , captures = []
        , params = [ ( "x", Mono.MInt ) ]
        , closureKind = Nothing
        , captureAbi = Nothing
        }
        (Mono.MonoVarLocal "x" Mono.MInt)
        (open function1)


{-| A definition that holds these closures in a list. It is not a program that runs.
-}
holding : List Mono.MonoExpr -> Mono.MonoNode
holding exprs =
    Mono.MonoDefine (Mono.MonoList A.zero exprs listInt) listInt


{-| Returns the result, or, when something is not loaded, what to load.
-}
settled : Reads.Noted a -> Result (List Reads.Asked) a
settled result =
    case Reads.outcome result of
        Reads.Whole a ->
            Ok a

        Reads.ToLoad missing ->
            Err missing


isLoaded : Reads.Read a -> Bool
isLoaded answer =
    case answer of
        Reads.Known _ ->
            True

        Reads.Absent ->
            True

        Reads.NotLoaded _ ->
            False
