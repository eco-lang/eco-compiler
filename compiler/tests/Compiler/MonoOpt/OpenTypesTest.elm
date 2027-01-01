module Compiler.MonoOpt.OpenTypesTest exposing (suite)

{-| Checks what a call may be matched with when its type has open type variables. A variable's id is
a number that one run gave, so a match must not depend on it (`Mono.eqLayout`). Where that makes more things fit a
call, the call must get none of them, not the first.

There is a group of tests for each kind of match. In each, `open n` is a boxed type variable with the id `n`, and the call
passes one argument to a local variable whose type has the variable `open 9`, which nothing else has.

  - The closures of a lambda-set member (`Compiler.MonoOpt.Instances`, `Compiler.MonoOpt.AbiCloning`), which are all in the
    member's home. One that fits is taken. One that takes a list of numbers does not fit. Two whose
    signatures differ in ids are taken for the same function only if their code and captures are the same.
  - A partial application of such a closure. Two closures that differ in the argument that is already there both fit,
    and none is taken. That is so for known types too.
  - The specializations of a global (`matchSpec`). The one whose lambda sets are the call's is taken, whatever
    the ids. Without one, two that fit are ambiguous.
  - The specializations of a global that is partially applied (`papResolve`).
  - The specializations of a global for a borrow signature (`Compiler.MonoOpt.Borrow.LssFacts`).

-}

import Array
import Compiler.Core.Annotation as A
import Compiler.Core.Id as Id
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Loaded as Loaded
import Compiler.MonoOpt.AbiCloningRun as AbiCloningRun
import Compiler.MonoOpt.Borrow.LssFacts as LssFacts
import Compiler.MonoOpt.Borrow.Sig as Sig
import Data.BitSet as BitSet
import Dict
import Expect
import Kv
import Test exposing (Test)


{-| The tests described in the module docstring.
-}
suite : Test
suite =
    Test.describe "Matches of a call that has open type variables"
        [ Test.test "a closure of a lambda-set member" <|
            \() ->
                [ closures [ closure 1 [ list 1 ] (int 1) ]
                , closures [ closure 1 [ Mono.mList Mono.MInt ] (int 1) ]
                , closures [ closure 1 [ list 1 ] (int 1), closure 2 [ list 2 ] (int 1) ]
                , closures [ closure 1 [ list 1 ] (int 1), closure 2 [ list 2 ] (int 2) ]
                , closures [ capturing (int 1) (closure 1 [ list 1 ] (int 1)), capturing (Mono.MonoLiteral (Mono.LStr "s") Mono.MString) (closure 2 [ list 2 ] (int 1)) ]
                ]
                    |> Expect.equal [ "closure 1", "none", "closure 1", "none", "none" ]
        , Test.test "a partial application of a closure of a member" <|
            \() ->
                [ closures [ closure 1 [ Mono.MInt, list 1 ] (int 1) ]
                , closures [ closure 1 [ Mono.MInt, list 1 ] (int 1), closure 2 [ Mono.MString, list 2 ] (int 1) ]
                , run Dict.empty [] (closure 1 [ Mono.MInt, Mono.MInt ] (int 1) :: [ closure 2 [ Mono.MString, Mono.MInt ] (int 1) ]) Mono.MInt
                ]
                    |> Expect.equal [ "closure 1", "none", "none" ]
        , Test.test "a specialization of a global" <|
            \() ->
                [ ofGlobal [ fn [ list 1 ] ]
                , ofGlobal [ fn [ Mono.mList Mono.MInt ] ]
                , ofGlobal [ fn [ list 1 ], ofMember [ list 2 ] ]
                , ofGlobal [ fn [ list 1 ], fn [ list 2 ] ]
                ]
                    |> Expect.equal [ "spec 1", "none", "spec 2", "none" ]
        , Test.test "a specialization of a global that is partially applied" <|
            \() ->
                [ ofPap [ [ Mono.MInt, list 1 ] ]
                , ofPap [ [ Mono.MInt, Mono.mList Mono.MInt ] ]
                , ofPap [ [ Mono.MInt, list 1 ], [ Mono.MFloat, list 2 ] ]
                ]
                    |> Expect.equal [ "stamped 1", "none", "none" ]
        , Test.test "a borrow signature of a global" <|
            \() ->
                [ borrowed [ fn [ list 1 ] ]
                , borrowed [ fn [ Mono.mList Mono.MInt ] ]
                , borrowed [ fn [ list 1 ], ofMember [ list 2 ] ]
                ]
                    |> Expect.equal [ True, False, False ]
        ]



-- ====== FIXTURE MACHINERY ======


{-| The lambda-set member that the call names.
-}
member : Int
member =
    77007


{-| The module of the closures and of the global.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "author", "project" ) "M"


{-| The type of a list of `open n`.
-}
list : Int -> Mono.MonoType
list n =
    Mono.mList (open n)


{-| A boxed type variable with this id.
-}
open : Int -> Mono.MonoType
open n =
    Mono.MVar (Id.fromComparable n) Mono.CEcoValue


{-| A literal number.
-}
int : Int -> Mono.MonoExpr
int n =
    Mono.MonoLiteral (Mono.LInt n) Mono.MInt


{-| A function type that returns `Int` and has no lambda set.
-}
fn : List Mono.MonoType -> Mono.MonoType
fn params =
    Mono.mFunction Mono.topLegacy params Mono.MInt


{-| A function type that returns `Int` and has the set of `member`, as the call's has.
-}
ofMember : List Mono.MonoType -> Mono.MonoType
ofMember params =
    Mono.mFunction (Mono.LSet [ member ]) params Mono.MInt


{-| A closure of `member` with this number, these parameters and this body.
-}
closure : Int -> List Mono.MonoType -> Mono.MonoExpr -> Mono.MonoExpr
closure uid params body =
    Mono.MonoClosure
        { lambdaId = Mono.AnonymousLambda home uid
        , srcLambda = Nothing
        , lssMember = Just member
        , captures = []
        , params = List.indexedMap (\i t -> ( "p" ++ String.fromInt i, t )) params
        , closureKind = Nothing
        , captureAbi = Nothing
        }
        body
        (ofMember params)


{-| Gives a closure a capture.
-}
capturing : Mono.MonoExpr -> Mono.MonoExpr -> Mono.MonoExpr
capturing value expr =
    case expr of
        Mono.MonoClosure info body tipe ->
            Mono.MonoClosure { info | captures = [ ( "c", value, False ) ] } body tipe

        _ ->
            expr


{-| What the call is matched with when the member's home holds these closures.
-}
closures : List Mono.MonoExpr -> String
closures exprs =
    run Dict.empty [] exprs (list 9)


{-| What the call is matched with when the member is a global with specializations of these types, from 1 on.
-}
ofGlobal : List Mono.MonoType -> String
ofGlobal types =
    run (Dict.singleton member (Mono.OriginGlobal home "target")) (List.map (\t -> ( t, Mono.MonoDefine (int 0) t )) types) [] (list 9)


{-| What the call is matched with when the member is a global that has one argument, with specializations that take these parameters.
-}
ofPap : List (List Mono.MonoType) -> String
ofPap specs =
    run (Dict.singleton member (Mono.OriginPap home "target" 1 True))
        (List.map
            (\params ->
                ( fn params
                , Mono.MonoTailFunc (List.indexedMap (\i t -> ( "p" ++ String.fromInt i, t )) params) (int 0) (fn params)
                )
            )
            specs
        )
        []
        (list 9)


{-| Whether the call's borrow signature is looked up in one of the specializations of these types of a global.
-}
borrowed : List Mono.MonoType -> Bool
borrowed types =
    let
        facts : LssFacts.Facts
        facts =
            { members = Dict.singleton member (LssFacts.MemberStandalone (Mono.OriginGlobal home "target"))
            , lambdaSigsByMember = Dict.empty
            , globalIndex = Dict.singleton (Mono.toComparableGlobal (Mono.Global home "target")) (List.indexedMap (\i t -> ( t, i )) types)
            , sigs = \_ -> Just (Sig.allOwnedSig [ list 9 ] Mono.MInt)
            }
    in
    case LssFacts.query facts (ofMember [ list 9 ]) of
        LssFacts.Routed _ ->
            True

        LssFacts.Poison _ ->
            False


{-| Runs the pass on a call that passes one argument of the type to `h`. Node 0 holds the call after `exprs` and is the home of
`member`. The specializations of the global `target` follow. Returns what the call is matched with.
-}
run : Dict.Dict Int Mono.MemberOrigin -> List ( Mono.MonoType, Mono.MonoNode ) -> List Mono.MonoExpr -> Mono.MonoType -> String
run memberOrigins specs exprs argument =
    let
        call : Mono.MonoExpr
        call =
            Mono.MonoCall A.zero (Mono.MonoVarLocal "h" (ofMember [ argument ])) [ Mono.MonoVarLocal "x" argument ] Mono.MInt Mono.defaultCallInfo

        tipe : Mono.MonoType
        tipe =
            Mono.mList Mono.MInt
    in
    AbiCloningRun.abiCloningPass Nothing
        { reverseWalk = False, census = True, report = False, stableKinds = False }
        (Mono.MonoGraph
            { nodes = Array.fromList (Just (Mono.MonoDefine (Mono.MonoList A.zero (exprs ++ [ call ]) tipe) tipe) :: List.map (Tuple.second >> Just) specs)
            , main = Mono.StaticMain 0
            , registry =
                { nextId = 1 + List.length specs
                , mapping = Mono.specKeyMapEmpty
                , reverseMapping = Array.fromList (Nothing :: List.map (\( t, _ ) -> Just ( Mono.Global home "target", t )) specs)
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
            , lssMemberOrigins = memberOrigins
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
        |> Tuple.first
        |> matchedWith


{-| Returns what the last expression of node 0, a call, is matched with.
-}
matchedWith : Mono.MonoGraph -> String
matchedWith (Mono.MonoGraph graph) =
    case Array.get 0 graph.nodes of
        Just (Just (Mono.MonoDefine (Mono.MonoList _ exprs _) _)) ->
            case List.reverse exprs of
                (Mono.MonoCall _ (Mono.MonoVarGlobal _ specId _) _ _ _) :: _ ->
                    "spec " ++ String.fromInt specId

                (Mono.MonoCall _ _ _ _ info) :: _ ->
                    case ( info.fastEvaluatorSpec, info.fastEvaluator ) of
                        ( Just specId, _ ) ->
                            "stamped " ++ String.fromInt specId

                        ( Nothing, Just (Mono.AnonymousLambda _ uid) ) ->
                            "closure " ++ String.fromInt uid

                        ( Nothing, Nothing ) ->
                            "none"

                _ ->
                    "no call"

        _ ->
            "no call"
