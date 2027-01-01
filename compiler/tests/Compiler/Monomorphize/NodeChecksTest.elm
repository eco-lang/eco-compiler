module Compiler.Monomorphize.NodeChecksTest exposing (suite)

{-| Tests of `Compiler.Monomorphize.NodeChecks.concern`, which says of a node whether one of the checks that
every build runs over all nodes has something to say about it or changes it. A build leaves a node in the
state file, unread, only when `concern` says no, so an answer that is wrong lets a build skip a check.

What the tests establish, on nodes made by hand:

  - "the nodes that a check concerns": a closure over the stage arity limit, at the top of a node or inside
    another expression, a call of the Dynamic kernels `from` and `witnessFor`, a kernel function that no
    table lists and an effect manager that no table lists are each a concern. A closure at the limit, a call of another Dynamic kernel, a listed kernel function, a
    listed effect manager, a constructor and a node without code are none.
  - "the checks say nothing of a node that is no concern": for each of these nodes, the three checks pass a
    graph with the node alone and leave the node as it is exactly when the node is no concern. So a check
    that finds something in a node, or rewrites it, has that node read.

Not tested here: a reference to `from` or `witnessFor` that is no call, which is a concern and on which the
check of the Dynamic types crashes, and that a step between the work loop and the checks does not make a concern of a node that
was none. Those steps change types and the numbers of specializations, and the answer rests on neither.

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Runtime.HeapLimits as HeapLimits
import Compiler.Monomorphize.NodeChecks as NodeChecks
import Compiler.Pipeline.Steps as Steps
import Data.BitSet as BitSet
import Dict
import Expect
import Test exposing (Test, describe, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.Monomorphize.NodeChecks"
        [ test "the nodes that a check concerns" <|
            \_ ->
                List.filter (\( _, expected, node ) -> NodeChecks.concern node /= expected) nodes
                    |> List.map (\( what, _, _ ) -> what)
                    |> Expect.equal []
        , test "the checks say nothing of a node that is no concern" <|
            \_ ->
                List.filter (\( _, _, node ) -> NodeChecks.concern node == untouched node) nodes
                    |> List.map (\( what, _, _ ) -> what)
                    |> Expect.equal []
        , test "there are nodes of both kinds" <|
            \_ ->
                ( List.length (List.filter (\( _, expected, _ ) -> expected) nodes) > 4
                , List.length (List.filter (\( _, expected, _ ) -> not expected) nodes) > 4
                )
                    |> Expect.equal ( True, True )
        ]


{-| Tells whether the checks of every build pass a graph that has this node alone, and return the node as
it is.
-}
untouched : Mono.MonoNode -> Bool
untouched node =
    let
        graph : Mono.MonoGraph
        graph =
            graphOf node
    in
    case Steps.checkStageArity graph |> Result.andThen Steps.checkDynamic |> Result.andThen Steps.checkPortTypes |> Result.andThen Steps.checkNatives of
        Ok (Mono.MonoGraph g) ->
            Array.get 0 g.nodes == Just (Just node)

        Err _ ->
            False


{-| The nodes, each with what it is and whether a check concerns it.
-}
nodes : List ( String, Bool, Mono.MonoNode )
nodes =
    [ ( "a closure over the limit", True, define (closure (HeapLimits.maxStageArity + 1) 0) )
    , ( "a closure over the limit by its captures", True, define (closure 3 (HeapLimits.maxStageArity - 2)) )
    , ( "a closure at the limit", False, define (closure HeapLimits.maxStageArity 0) )
    , ( "a closure at the limit with captures", False, define (closure 3 (HeapLimits.maxStageArity - 3)) )
    , ( "a closure over the limit in a list", True, define (Mono.MonoList A.zero [ unit, closure (HeapLimits.maxStageArity + 1) 0 ] Mono.MUnit) )
    , ( "a closure over the limit in the body of a closure", True, define (closureOver (closure (HeapLimits.maxStageArity + 1) 0)) )
    , ( "a closure over the limit in a tail function", True, Mono.MonoTailFunc [ ( "x", Mono.MInt ) ] (closure (HeapLimits.maxStageArity + 1) 0) Mono.MUnit )
    , ( "a closure over the limit in an incoming port", True, Mono.MonoPortIncoming (closure (HeapLimits.maxStageArity + 1) 0) Mono.MUnit )
    , ( "a closure over the limit in an outgoing port", True, Mono.MonoPortOutgoing (closure (HeapLimits.maxStageArity + 1) 0) Mono.MUnit )
    , ( "a call of Dynamic.from", True, define (kernelCall "Eco" "Dynamic" "from" [ Mono.MInt ] Mono.MUnit) )
    , ( "a call of Dynamic.witnessFor", True, define (kernelCall "Eco" "Dynamic" "witnessFor" [ Mono.MUnit ] (Mono.mCustom dynamicHome "Witness" [ Mono.MInt ])) )
    , ( "a call of Dynamic.witnessFor in a list", True, define (Mono.MonoList A.zero [ kernelCall "Eco" "Dynamic" "witnessFor" [ Mono.MUnit ] (Mono.mCustom dynamicHome "Witness" [ Mono.MInt ]) ] Mono.MUnit) )
    , ( "a call of another Dynamic kernel", False, define (kernelCall "Eco" "Dynamic" "typeName" [ Mono.MUnit ] Mono.MString) )
    , ( "a listed kernel function", False, define (kernelCall "Elm" "Url" "percentDecode" [ Mono.MString ] Mono.MString) )
    , ( "a kernel function that no table lists", True, define (kernelCall "Elm" "Url" "newFunction" [ Mono.MString ] Mono.MString) )
    , ( "a kernel function that no table lists, in the body of a closure", True, define (closureOver (kernelCall "Elm" "Url" "newFunction" [ Mono.MString ] Mono.MString)) )
    , ( "a listed effect manager", False, Mono.MonoManagerLeaf (ModuleName.Canonical ( "elm", "random" ) "Random") Mono.MInt )
    , ( "an effect manager that no table lists", True, Mono.MonoManagerLeaf (ModuleName.Canonical ( "elm", "random" ) "Random.New") Mono.MInt )
    , ( "a value", False, define unit )
    , ( "a global whose code is not in the graph", False, Mono.MonoExtern Mono.MInt )
    , ( "an enumeration's constructor", False, Mono.MonoEnum home "Red" 0 (Mono.mCustom home "Colour" []) )
    ]


home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "eco", "example" ) "Main"


dynamicHome : ModuleName.Canonical
dynamicHome =
    ModuleName.Canonical ( "eco", "experimental" ) "Dynamic.Internal"


unit : Mono.MonoExpr
unit =
    Mono.MonoVarLocal "u" Mono.MUnit


define : Mono.MonoExpr -> Mono.MonoNode
define expr =
    Mono.MonoDefine expr (Mono.typeOf expr)


{-| A closure with this many parameters and captured variables, which returns a local.
-}
closure : Int -> Int -> Mono.MonoExpr
closure params captures =
    closureWith params captures unit


{-| A closure of one parameter with this body.
-}
closureOver : Mono.MonoExpr -> Mono.MonoExpr
closureOver body =
    closureWith 1 0 body


closureWith : Int -> Int -> Mono.MonoExpr -> Mono.MonoExpr
closureWith params captures body =
    Mono.MonoClosure
        { lambdaId = Mono.AnonymousLambda home 0
        , srcLambda = Nothing
        , lssMember = Nothing
        , captures = List.map (\i -> ( "c" ++ String.fromInt i, Mono.MonoVarLocal ("c" ++ String.fromInt i) Mono.MInt, False )) (List.range 1 captures)
        , params = List.map (\i -> ( "p" ++ String.fromInt i, Mono.MInt )) (List.range 1 params)
        , closureKind = Nothing
        , captureAbi = Nothing
        }
        body
        (Mono.mFunction Mono.topSynth (List.repeat params Mono.MInt) (Mono.typeOf body))


{-| A call of a kernel function with one local for each parameter.
-}
kernelCall : String -> String -> String -> List Mono.MonoType -> Mono.MonoType -> Mono.MonoExpr
kernelCall prefix module_ name params result =
    Mono.MonoCall A.zero
        (Mono.MonoVarKernel A.zero prefix module_ name (Mono.mFunction Mono.topSynth params result))
        (List.indexedMap (\i t -> Mono.MonoVarLocal ("a" ++ String.fromInt i) t) params)
        result
        Mono.defaultCallInfo


{-| A graph with one specialization, which has this node.
-}
graphOf : Mono.MonoNode -> Mono.MonoGraph
graphOf node =
    Mono.MonoGraph
        { nodes = Array.fromList [ Just node ]
        , main = Mono.StaticMain 0
        , registry = Tuple.second (Registry.getOrCreateSpecId (Mono.Global home "value") (Mono.nodeType node) Registry.emptyRegistry)
        , ctorShapes = Mono.layoutMapEmpty
        , nextLambdaIndex = 1
        , callEdges = Array.fromList [ Just [] ]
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
