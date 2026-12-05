module Compiler.MonoOpt.AbiCloningCallbackTest exposing (suite)

{-| Tests for the callback stamp of `Compiler.MonoOpt.AbiCloning`
(plans/eco-span-03-jsarray.md D3): a saturated call of a JsArray kernel that
calls back into Elm gets `callbackStamp`, the code its callback argument can
only be, under the same rules that make the pass decline at a call site.

Each test runs `AbiCloning.abiCloningPass` over a graph of one `MonoDefine`
node whose body is a list of expressions: closures carrying member 77001 with
distinct lambda ids, each taking one `Int` parameter `x`, and a call of
`Elm.Kernel.JsArray.map` whose callback is a local `f` of type `Int -> Int`
with the singleton set {77001} on its arrow. The graph is not a runnable
program: the list is typed `List Int` whatever it holds, and `f` and `arr` are
bound nowhere. The tests establish:

  - Two verbatim closures: the call is stamped with the first one, a
    `CallbackLambda` with no captures, and `callbackStamped` is 1.
  - Two closures whose bodies differ only in an inner annotation: the
    fingerprints disagree, so nothing is stamped and `callbackDeclined` is 1.
  - A closure with a `Char` capture: stamped, with the `Char` capture type. A call site declines it
    (`emitFastClosureCall`'s capture load); a template projects captures with `eco.project.closure`,
    which reads a `Char` (plans/eco-span-06 D1.5).
  - A call of `JsArray.length`, which takes no callback: left alone, counted
    nowhere.
  - A `map` call with one argument (under-applied): left alone.

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Data.BitSet as BitSet
import Dict
import Expect
import Kv
import Test exposing (Test)


suite : Test
suite =
    Test.describe "Callback stamp (AbiCloning, plans/eco-span-03 D3)"
        [ Test.test "verbatim instances: the map call's callback is stamped with the representative" <|
            \() ->
                let
                    ( graph, stats ) =
                        run [ closure 1 [] plainBody, closure 2 [] plainBody, mapCall ]
                in
                Expect.all
                    [ \_ -> Expect.equal 1 stats.callbackStamped
                    , \_ -> Expect.equal 0 stats.callbackDeclined
                    , \_ -> Expect.equal [ Just (Mono.CallbackLambda (Mono.AnonymousLambda home 1) Nothing []) ] (callbackStamps graph)
                    ]
                    ()
        , Test.test "instances whose fingerprints disagree: declined" <|
            \() ->
                let
                    ( graph, stats ) =
                        run [ closure 1 [] (annoBody 5), closure 2 [] (annoBody 6), mapCall ]
                in
                Expect.all
                    [ \_ -> Expect.equal 0 stats.callbackStamped
                    , \_ -> Expect.equal 1 stats.callbackDeclined
                    , \_ -> Expect.equal [ Nothing ] (callbackStamps graph)
                    ]
                    ()
        , Test.test "an instance with a Char capture: stamped for a template (plans/eco-span-06 D1.5)" <|
            \() ->
                let
                    ( graph, stats ) =
                        run [ closure 1 [ ( "c", Mono.MonoLiteral (Mono.LChar "a") Mono.MChar, False ) ] plainBody, mapCall ]
                in
                Expect.all
                    [ \_ -> Expect.equal 1 stats.callbackStamped
                    , \_ -> Expect.equal 0 stats.callbackDeclined
                    , \_ -> Expect.equal [ Just (Mono.CallbackLambda (Mono.AnonymousLambda home 1) Nothing [ Mono.MChar ]) ] (callbackStamps graph)
                    ]
                    ()
        , Test.test "a kernel that takes no callback is left alone" <|
            \() ->
                let
                    ( _, stats ) =
                        run [ closure 1 [] plainBody, kernelCall "length" [ arrRef ] Mono.MInt ]
                in
                Expect.equal ( 0, 0, 0 ) ( stats.callbackStamped, stats.callbackSpec, stats.callbackDeclined )
        , Test.test "String.map's callback is stamped as JsArray.map's is (plans/eco-span-04 P4)" <|
            \() ->
                let
                    ( graph, stats ) =
                        run [ closure 1 [] plainBody, closure 2 [] plainBody, stringMapCall ]
                in
                Expect.all
                    [ \_ -> Expect.equal 1 stats.callbackStamped
                    , \_ -> Expect.equal [ Just (Mono.CallbackLambda (Mono.AnonymousLambda home 1) Nothing []) ] (callbackStamps graph)
                    ]
                    ()
        , Test.test "an under-applied map is left alone" <|
            \() ->
                let
                    ( _, stats ) =
                        run [ closure 1 [] plainBody, kernelCall "map" [ callbackRef ] arrType ]
                in
                Expect.equal ( 0, 0, 0 ) ( stats.callbackStamped, stats.callbackSpec, stats.callbackDeclined )
        ]



-- ====== FIXTURE MACHINERY ======


member : Int
member =
    77001


home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "proj" ) "M"


intFn : Mono.LambdaSetAnno -> Mono.MonoType
intFn anno =
    Mono.mFunction anno [ Mono.MInt ] Mono.MInt


plainBody : Mono.MonoExpr
plainBody =
    Mono.MonoVarLocal "x" Mono.MInt


{-| A body that is a variable `k` of type `Int -> Int` whose arrow carries the
singleton set {`mid`}, typed `Int` for the closure's return layout check.
-}
annoBody : Int -> Mono.MonoExpr
annoBody mid =
    Mono.MonoCall A.zero (Mono.MonoVarLocal "k" (intFn (Mono.LSet [ mid ]))) [ Mono.MonoVarLocal "x" Mono.MInt ] Mono.MInt Mono.defaultCallInfo


closure : Int -> List ( String, Mono.MonoExpr, Bool ) -> Mono.MonoExpr -> Mono.MonoExpr
closure uid captures body =
    Mono.MonoClosure
        { lambdaId = Mono.AnonymousLambda home uid
        , srcLambda = Nothing
        , lssMember = Just member
        , captures = captures
        , params = [ ( "x", Mono.MInt ) ]
        , closureKind = Nothing
        , captureAbi = Nothing
        }
        body
        (intFn (Mono.LSet [ member ]))


arrType : Mono.MonoType
arrType =
    Mono.mCustom (ModuleName.Canonical ( "elm", "core" ) "Elm.JsArray") "JsArray" [ Mono.MInt ]


arrRef : Mono.MonoExpr
arrRef =
    Mono.MonoVarLocal "arr" arrType


callbackRef : Mono.MonoExpr
callbackRef =
    Mono.MonoVarLocal "f" (intFn (Mono.LSet [ member ]))


kernelCall : String -> List Mono.MonoExpr -> Mono.MonoType -> Mono.MonoExpr
kernelCall =
    kernelCallIn "JsArray"


kernelCallIn : String -> String -> List Mono.MonoExpr -> Mono.MonoType -> Mono.MonoExpr
kernelCallIn kernelHome name args resultType =
    Mono.MonoCall A.zero
        (Mono.MonoVarKernel A.zero "Elm" kernelHome name (Mono.mFunction Mono.topLegacy (List.map Mono.typeOf args) resultType))
        args
        resultType
        Mono.defaultCallInfo


{-| `String.map f s`, with `f : Int -> Int` standing in for a Char function: the stamp reads only
the callback's set and its instances.
-}
stringMapCall : Mono.MonoExpr
stringMapCall =
    kernelCallIn "String" "map" [ callbackRef, Mono.MonoVarLocal "s" Mono.MString ] Mono.MString


mapCall : Mono.MonoExpr
mapCall =
    kernelCall "map" [ callbackRef, arrRef ] arrType


{-| The `callbackStamp` of every call in the graph's one node, in order.
-}
callbackStamps : Mono.MonoGraph -> List (Maybe Mono.CallbackStamp)
callbackStamps (Mono.MonoGraph g) =
    case Array.get 0 g.nodes of
        Just (Just (Mono.MonoDefine (Mono.MonoList _ items _) _)) ->
            List.filterMap
                (\e ->
                    case e of
                        Mono.MonoCall _ _ _ _ ci ->
                            Just ci.callbackStamp

                        _ ->
                            Nothing
                )
                items

        _ ->
            []


run : List Mono.MonoExpr -> ( Mono.MonoGraph, AbiCloning.AbiCloningStats )
run exprs =
    AbiCloning.abiCloningPass
        False
        False
        (Mono.MonoGraph
            { nodes =
                Array.fromList
                    [ Just
                        (Mono.MonoDefine
                            (Mono.MonoList A.zero exprs (Mono.mList Mono.MInt))
                            (Mono.mList Mono.MInt)
                        )
                    ]
            , main = Mono.StaticMain 0
            , registry =
                { nextId = 0
                , mapping = Mono.specKeyMapEmpty
                , reverseMapping = Array.empty
                , creationKeys = Array.empty
                , identityTables = { sources = Dict.empty, members = Dict.empty, families = Dict.empty, instances = Dict.empty, lambdas = Kv.empty }
                , countByGlobal = Kv.empty
                }
            , ctorShapes = Mono.layoutMapEmpty
            , nextLambdaIndex = 100
            , callEdges = Array.empty
            , specHasEffects = BitSet.empty
            , specValueUsed = BitSet.empty
            , ports = []
            , flagsDecoder = Nothing
            , flagsSchema = ""
            , lssMemberOrigins = Dict.empty
            , lssMemberKinds = Dict.empty
            , lssBlockedMembers = Dict.empty
            , listCallbacks = Dict.empty
            , repr = Mono.emptyReprInfo
            }
        )
