module Compiler.MonoOpt.AbiCloningCallbackTest exposing (suite)

{-| Code generation can replace a call of some kernel functions, such as `JsArray.map`, by code that
calls the function argument directly. `Compiler.MonoOpt.AbiCloning` names the code that argument
must be, in the `callbackStamp` of the kernel call. A stamp is trusted without a check at run time,
so a wrong one would run the wrong function, and a missing one would only make the program slower.

Each test runs `AbiCloningRun.abiCloningPass` over a graph whose one node is a list of expressions:
one or two closures of the lambda-set member `member`, each taking an `Int` called `x`, and a
kernel call. Where the call has a callback, it is a local `f` whose type names that member alone.
The graph is not a runnable program: the list is typed `List Int` whatever it holds, and nothing
binds `f`, `arr` or `s`. The tests establish:

  - `JsArray.map` with two closures that have the same body: the call is stamped with the first, as
    a `CallbackLambda` with no captures, and `callbackStamped` is 1.
  - `JsArray.map` with two closures whose bodies differ only in the lambda set of an inner type:
    there is no stamp, and `callbackDeclined` is 1.
  - `JsArray.map` with a closure that captures a `Char`: the call is stamped, and the stamp lists
    the `Char`. The rule that a closure with a `Char` capture is not stamped at an ordinary call
    does not hold for callbacks. A stamped call loads such a capture as a 64-bit integer
    (`emitFastClosureCall` in the runtime), which is not how a `Char` is passed, while the code
    that replaces a kernel call reads it with `eco.project.closure`, which gives a `Char`.
  - `JsArray.length`, which takes no callback: the three callback counts are 0.
  - `String.map` with two closures that have the same body: stamped as `JsArray.map` is.
  - `JsArray.map` given only its callback: the three callback counts are 0.

Among what is not tested: callbacks that are globals, kernel functions or partial applications,
and the `List` functions whose stamps go in the graph's `listCallbacks`.

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.MonoOpt.AbiCloningRun as AbiCloningRun
import Data.BitSet as BitSet
import Dict
import Expect
import Kv
import Test exposing (Test)


{-| The six tests the module docstring lists.
-}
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


{-| The lambda-set member that the closures carry and the callback's type names.
-}
member : Int
member =
    77001


{-| The module named in the closures' lambda ids.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "proj" ) "M"


{-| Returns the type `Int -> Int` with `anno` on its arrow.
-}
intFn : Mono.LambdaSetAnno -> Mono.MonoType
intFn anno =
    Mono.mFunction anno [ Mono.MInt ] Mono.MInt


{-| A closure body that returns the parameter `x`.
-}
plainBody : Mono.MonoExpr
plainBody =
    Mono.MonoVarLocal "x" Mono.MInt


{-| Returns the closure body `k x`, where the arrow of `k : Int -> Int` carries the singleton set
{`mid`}. The body has type `Int`, so the closure's return layout matches the callback's.
-}
annoBody : Int -> Mono.MonoExpr
annoBody mid =
    Mono.MonoCall A.zero (Mono.MonoVarLocal "k" (intFn (Mono.LSet [ mid ]))) [ Mono.MonoVarLocal "x" Mono.MInt ] Mono.MInt Mono.defaultCallInfo


{-| Builds a closure of `member` with lambda id `uid`, one `Int` parameter `x`, and the given
captures and body.
-}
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


{-| The type `JsArray Int`.
-}
arrType : Mono.MonoType
arrType =
    Mono.mCustom (ModuleName.Canonical ( "elm", "core" ) "Elm.JsArray") "JsArray" [ Mono.MInt ]


{-| A local `arr` of type `JsArray Int`.
-}
arrRef : Mono.MonoExpr
arrRef =
    Mono.MonoVarLocal "arr" arrType


{-| The callback: a local `f` of type `Int -> Int`, whose arrow carries the singleton set
{`member`}.
-}
callbackRef : Mono.MonoExpr
callbackRef =
    Mono.MonoVarLocal "f" (intFn (Mono.LSet [ member ]))


{-| Builds a call of a `JsArray` kernel function, as `kernelCallIn` does.
-}
kernelCall : String -> List Mono.MonoExpr -> Mono.MonoType -> Mono.MonoExpr
kernelCall =
    kernelCallIn "JsArray"


{-| Builds a call of the function `name` of the kernel module `kernelHome`, with the default
`CallInfo`, which holds no stamp.
-}
kernelCallIn : String -> String -> List Mono.MonoExpr -> Mono.MonoType -> Mono.MonoExpr
kernelCallIn kernelHome name args resultType =
    Mono.MonoCall A.zero
        (Mono.MonoVarKernel A.zero "Elm" kernelHome name (Mono.mFunction Mono.topLegacy (List.map Mono.typeOf args) resultType))
        args
        resultType
        Mono.defaultCallInfo


{-| The call `String.map f s`. Its callback is `Int -> Int` where a real one is `Char -> Char`; the
pass does not compare the callback's type with the kernel's.
-}
stringMapCall : Mono.MonoExpr
stringMapCall =
    kernelCallIn "String" "map" [ callbackRef, Mono.MonoVarLocal "s" Mono.MString ] Mono.MString


{-| The call `JsArray.map f arr`.
-}
mapCall : Mono.MonoExpr
mapCall =
    kernelCall "map" [ callbackRef, arrRef ] arrType


{-| Returns the `callbackStamp` of each call that is an item of the graph's list, in order.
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


{-| Runs the pass, with its census and report switches off, over a graph whose one node is a list of
`exprs`.
-}
run : List Mono.MonoExpr -> ( Mono.MonoGraph, AbiCloning.AbiCloningStats )
run exprs =
    AbiCloningRun.abiCloningPass
        Nothing
        { reverseWalk = False, census = False, report = False, stableKinds = False }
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
                , countByGlobal = Kv.empty
                , lambdaPlaces = Dict.empty
                , unfiled = Array.empty
                , unitModules = Dict.empty
                , symbols = Array.empty
                }
            , ctorShapes = Mono.layoutMapEmpty
            , nextLambdaIndex = 100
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
            , memberHomes = Dict.singleton member 0
            , lambdaFacts = Mono.noLambdaFacts
            , loaded = Loaded.everything
            , repr = Mono.emptyReprInfo
            }
        )
