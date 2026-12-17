module Compiler.GenerateMlir.HashedSpineTest exposing (suite)

{-| Tests `Compiler.GenerateMlir.HashedSpine` on hand-built monomorphized expressions
(plans/hashed-result-workers.md).

  - `push` puts the `Hash.hashed` call on both branches of an `if` and gives the `if` the type
    `Hashed T`, leaving its condition alone; on a `case`'s inline leaf and on its shared branches,
    leaving a jump; and leaves a self tail call as it is.
  - `worthPushing` holds for an `if` of a custom type with a constructor branch, and not for one
    whose branches are only variables, nor for an `if` of type `Int`.
  - `promote` gives a worker to a function whose result is hashed and that builds a constructor, but
    not to one hashed alike whose result is only a variable (demanded, not kept); not to one
    `excluded` names; and to nothing while `hashedSpine` is off.

Among what is not tested: the generated MLIR (the E2E tests `test/eco-system/src/HashedSpineTest.elm`
and `HashedWorkerTest.elm` check it, with the values), and `census`.

-}

import Array
import Compiler.Config as Config
import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.HashedSpine as HashedSpine
import Compiler.IR.Mono as Mono
import Expect
import Kv
import Test exposing (Test)


suite : Test
suite =
    Test.describe "Compiler.GenerateMlir.HashedSpine"
        [ Test.test "push puts Hash.hashed on each branch of an if, not on its condition" <|
            \_ ->
                case HashedSpine.push template ifExpr of
                    Mono.MonoIf [ ( c, thenBranch ) ] elseBranch ty ->
                        Expect.equal ( ( c, thenBranch ), ( elseBranch, ty ) )
                            ( ( cond, hashedOf (ctorCall 1) ), ( hashedOf tVar, hashedT ) )

                    other ->
                        Expect.fail ("not an if: " ++ Debug.toString other)
        , Test.test "push puts Hash.hashed on a case's inline leaf and on its shared branch" <|
            \_ ->
                HashedSpine.push template caseExpr
                    |> Expect.equal
                        (Mono.MonoCase "x"
                            "x"
                            (Mono.Leaf (Mono.Inline (hashedOf (ctorCall 1))))
                            [ ( 0, hashedOf (ctorCall 2) ) ]
                            hashedT
                        )
        , Test.test "push leaves a case's jump as it is and pushes into the branch it names" <|
            \_ ->
                HashedSpine.push template (Mono.MonoCase "x" "x" (Mono.Leaf (Mono.Jump 0)) [ ( 0, ctorCall 2 ) ] tT)
                    |> Expect.equal (Mono.MonoCase "x" "x" (Mono.Leaf (Mono.Jump 0)) [ ( 0, hashedOf (ctorCall 2) ) ] hashedT)
        , Test.test "push leaves a self tail call as it is" <|
            \_ ->
                HashedSpine.push template (Mono.MonoTailCall "f" [] tT)
                    |> Expect.equal (Mono.MonoTailCall "f" [] tT)
        , Test.test "worthPushing: a custom if with a constructor branch, but not variables only or an Int if" <|
            \_ ->
                [ HashedSpine.worthPushing ctorBySpec Kv.empty ifExpr
                , HashedSpine.worthPushing ctorBySpec Kv.empty (Mono.MonoIf [ ( cond, tVar ) ] tVar tT)
                , HashedSpine.worthPushing ctorBySpec Kv.empty (Mono.MonoIf [ ( cond, Mono.MonoLiteral (Mono.LInt 1) Mono.MInt ) ] (Mono.MonoLiteral (Mono.LInt 2) Mono.MInt) Mono.MInt)
                ]
                    |> Expect.equal [ True, False, False ]
        , Test.test "promote: a builder gets a worker, a pass-through is demanded but not kept" <|
            \_ ->
                HashedSpine.promote Config.default nodes ctorBySpec (\_ -> False)
                    |> (\p -> ( keys p.promoted, p.demanded ))
                    |> Expect.equal ( [ builderSpec ], 2 )
        , Test.test "promote: an excluded spec gets no worker" <|
            \_ ->
                HashedSpine.promote Config.default nodes ctorBySpec (\specId -> specId == builderSpec)
                    |> (\p -> keys p.promoted)
                    |> Expect.equal []
        , Test.test "promote: nothing while hashedSpine is off" <|
            \_ ->
                let
                    default =
                        Config.default
                in
                HashedSpine.promote { default | hashedSpine = False } nodes ctorBySpec (\_ -> False)
                    |> (\p -> ( keys p.promoted, p.demanded ))
                    |> Expect.equal ( [], 0 )
        ]



-- ====== FIXTURES ======


keys : Kv.Kv Int a -> List Int
keys kv =
    List.sort (Kv.foldUnordered (\k _ acc -> k :: acc) [] kv)


home : ModuleName.Canonical
home =
    ModuleName.Canonical Pkg.dummyName "Main"


tT : Mono.MonoType
tT =
    Mono.mCustom home "T" []


hashedT : Mono.MonoType
hashedT =
    Mono.mCustom (ModuleName.Canonical Pkg.dummyName "Hash") "Hashed" [ tT ]


template : HashedSpine.Template
template =
    let
        info =
            Mono.defaultCallInfo
    in
    { region = A.zero
    , func = Mono.MonoVarKernel A.zero "Eco" "FNV" "hashed" (Mono.mFunction Mono.topPoison [ tT ] hashedT)
    , resultType = hashedT
    , callInfo = { info | callModel = Mono.FlattenedExternal, callKind = Mono.CallDirectFlat, evaluatorReturnType = hashedT }
    }


hashedOf : Mono.MonoExpr -> Mono.MonoExpr
hashedOf arg =
    Mono.MonoCall template.region template.func [ arg ] template.resultType template.callInfo


directInfo : Mono.CallInfo
directInfo =
    let
        info =
            Mono.defaultCallInfo
    in
    { info | callKind = Mono.CallDirectKnownSegmentation, isSingleStageSaturated = True }


ctorSpec : Int
ctorSpec =
    2


ctorBySpec : Kv.Kv Int Mono.CtorShape
ctorBySpec =
    Kv.insert ctorSpec { name = "A", tag = 0, fieldTypes = [ Mono.MInt ] } Kv.empty


ctorCall : Int -> Mono.MonoExpr
ctorCall n =
    Mono.MonoCall A.zero
        (Mono.MonoVarGlobal A.zero ctorSpec (Mono.mFunction Mono.topPoison [ Mono.MInt ] tT))
        [ Mono.MonoLiteral (Mono.LInt n) Mono.MInt ]
        tT
        directInfo


cond : Mono.MonoExpr
cond =
    Mono.MonoVarLocal "c" Mono.MBool


tVar : Mono.MonoExpr
tVar =
    Mono.MonoVarLocal "t" tT


ifExpr : Mono.MonoExpr
ifExpr =
    Mono.MonoIf [ ( cond, ctorCall 1 ) ] tVar tT


caseExpr : Mono.MonoExpr
caseExpr =
    Mono.MonoCase "x"
        "x"
        (Mono.Leaf (Mono.Inline (ctorCall 1)))
        [ ( 0, ctorCall 2 ) ]
        tT


builderSpec : Int
builderSpec =
    1


passThroughSpec : Int
passThroughSpec =
    3


callOf : Int -> Mono.MonoExpr
callOf specId =
    Mono.MonoCall A.zero
        (Mono.MonoVarGlobal A.zero specId (Mono.mFunction Mono.topPoison [ Mono.MInt ] tT))
        [ Mono.MonoLiteral (Mono.LInt 0) Mono.MInt ]
        tT
        directInfo


closureOf : Int -> Mono.MonoExpr -> Mono.MonoNode
closureOf uid body =
    Mono.MonoDefine
        (Mono.MonoClosure
            { lambdaId = Mono.AnonymousLambda home uid
            , srcLambda = Nothing
            , lssMember = Nothing
            , captures = []
            , params = [ ( "n", Mono.MInt ) ]
            , closureKind = Nothing
            , captureAbi = Nothing
            }
            body
            (Mono.mFunction Mono.topPoison [ Mono.MInt ] tT)
        )
        (Mono.mFunction Mono.topPoison [ Mono.MInt ] tT)


{-| 0: main, hashing a call of each function; 1: a builder whose `if` builds a constructor; 2: the
constructor; 3: a pass-through whose result is only its variable.
-}
nodes : Array.Array (Maybe Mono.MonoNode)
nodes =
    Array.fromList
        [ Just
            (Mono.MonoDefine
                (Mono.MonoTupleCreate A.zero (Mono.T2 (hashedOf (callOf builderSpec)) (hashedOf (callOf passThroughSpec))) (Mono.mTuple (Mono.T2 hashedT hashedT)))
                (Mono.mTuple (Mono.T2 hashedT hashedT))
            )
        , Just (closureOf 1 ifExpr)
        , Just (Mono.MonoCtor home { name = "A", tag = 0, fieldTypes = [ Mono.MInt ] } (Mono.mFunction Mono.topPoison [ Mono.MInt ] tT))
        , Just (closureOf 3 (Mono.MonoIf [ ( cond, tVar ) ] tVar tT))
        ]
