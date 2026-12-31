module Compiler.GenerateMlir.HashedSpineTest exposing (suite)

{-| Tests `Compiler.GenerateMlir.HashedSpine`, which moves a `Hash.hashed` call to the
constructor calls that build its argument, on hand-built monomorphized expressions. A
value is the same with or without the move, so a program's results would not show
that the move had stopped happening.

The type is `T`, a custom type with a constructor `A Int`.

  - `push` puts the `Hash.hashed` call on both branches of an `if`, gives the `if` the
    type `Hashed T` and leaves its condition alone. On a `case` it puts the call on the
    inline leaf and on the shared branch, and leaves a jump as it is. It leaves a self tail
    call as it is.
  - `worthPushing` holds for an `if` of type `T` with a constructor call in a branch, and
    not for one whose branches are variables, nor for an `if` of type `Int`.
  - `promote` gives a worker to a function whose result is hashed and that builds a
    constructor. A function whose result is hashed but is only a variable is counted in
    `demanded` and gets no worker. Nothing is promoted or counted while `hashedSpine` is
    off.

Among what is not tested: `push` through a `let` or a destructuring, promotion through
a chain of calls, and `census`; nor the generated MLIR and the values, which
`test/eco-system/src/HashedSpineTest.elm` and `HashedWorkerTest.elm` check.

-}

import Array
import Compiler.Config as Config
import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.HashedSpine as HashedSpine
import Compiler.GenerateMlir.HashedSpineRun as HashedSpineRun
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Expect
import Kv
import Test exposing (Test)


{-| The tests of `push`, `worthPushing` and `promote`.
-}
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
                [ HashedSpine.worthPushing (Reads.fromSome (Reads.everything 8) "constructor" (\specId -> Kv.get specId ctorBySpec)) (Reads.fromAll (Reads.everything 0) "hashed worker" Array.empty) ifExpr
                , HashedSpine.worthPushing (Reads.fromSome (Reads.everything 8) "constructor" (\specId -> Kv.get specId ctorBySpec)) (Reads.fromAll (Reads.everything 0) "hashed worker" Array.empty) (Mono.MonoIf [ ( cond, tVar ) ] tVar tT)
                , HashedSpine.worthPushing (Reads.fromSome (Reads.everything 8) "constructor" (\specId -> Kv.get specId ctorBySpec)) (Reads.fromAll (Reads.everything 0) "hashed worker" Array.empty) (Mono.MonoIf [ ( cond, Mono.MonoLiteral (Mono.LInt 1) Mono.MInt ) ] (Mono.MonoLiteral (Mono.LInt 2) Mono.MInt) Mono.MInt)
                ]
                    |> Expect.equal [ True, False, False ]
        , Test.test "promote: a builder gets a worker, a pass-through is demanded but not kept" <|
            \_ ->
                HashedSpineRun.promote Config.default constructors (rows Config.default)
                    |> (\p -> ( List.map Tuple.first (Reads.wholeRows p.promoted), p.demanded ))
                    |> Expect.equal ( [ builderSpec ], 2 )
        , Test.test "promote: nothing while hashedSpine is off" <|
            \_ ->
                let
                    default =
                        Config.default
                in
                HashedSpineRun.promote { default | hashedSpine = False } constructors (rows default)
                    |> (\p -> ( List.map Tuple.first (Reads.wholeRows p.promoted), p.demanded ))
                    |> Expect.equal ( [], 0 )
        ]



-- ====== FIXTURES ======


{-| The module `Main`, which defines `T` and the functions.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical Pkg.dummyName "Main"


{-| The custom type `T`.
-}
tT : Mono.MonoType
tT =
    Mono.mCustom home "T" []


{-| The type `Hashed T`.
-}
hashedT : Mono.MonoType
hashedT =
    Mono.mCustom (ModuleName.Canonical Pkg.dummyName "Hash") "Hashed" [ tT ]


{-| The call of `Hash.hashed` at `T -> Hashed T`, without its argument.
-}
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


{-| Returns the call of `Hash.hashed` on `arg`, as `push template` makes it on a leaf.
-}
hashedOf : Mono.MonoExpr -> Mono.MonoExpr
hashedOf arg =
    Mono.MonoCall template.region template.func [ arg ] template.resultType template.callInfo


{-| The call information of a direct call with all the arguments.
-}
directInfo : Mono.CallInfo
directInfo =
    let
        info =
            Mono.defaultCallInfo
    in
    { info | callKind = Mono.CallDirectKnownSegmentation, isSingleStageSaturated = True }


{-| The SpecId of the constructor `A`, its index in `nodes`.
-}
ctorSpec : Int
ctorSpec =
    2


{-| The table of constructor shapes by SpecId, which holds only `A Int`.
-}
ctorBySpec : Kv.Kv Int Mono.CtorShape
ctorBySpec =
    Kv.insert ctorSpec { name = "A", tag = 0, fieldTypes = [ Mono.MInt ] } Kv.empty


{-| Returns the call `A n`.
-}
ctorCall : Int -> Mono.MonoExpr
ctorCall n =
    Mono.MonoCall A.zero
        (Mono.MonoVarGlobal A.zero ctorSpec (Mono.mFunction Mono.topPoison [ Mono.MInt ] tT))
        [ Mono.MonoLiteral (Mono.LInt n) Mono.MInt ]
        tT
        directInfo


{-| The Bool variable `c`, the condition of the `if`s.
-}
cond : Mono.MonoExpr
cond =
    Mono.MonoVarLocal "c" Mono.MBool


{-| The variable `t` of type `T`, a leaf that builds nothing.
-}
tVar : Mono.MonoExpr
tVar =
    Mono.MonoVarLocal "t" tT


{-| The expression `if c then A 1 else t`.
-}
ifExpr : Mono.MonoExpr
ifExpr =
    Mono.MonoIf [ ( cond, ctorCall 1 ) ] tVar tT


{-| A `case` on `x` whose decision tree is one leaf holding `A 1`, with `A 2` as a shared
branch that nothing jumps to.
-}
caseExpr : Mono.MonoExpr
caseExpr =
    Mono.MonoCase "x"
        "x"
        (Mono.Leaf (Mono.Inline (ctorCall 1)))
        [ ( 0, ctorCall 2 ) ]
        tT


{-| The SpecId of the function whose body is `ifExpr`, its index in `nodes`.
-}
builderSpec : Int
builderSpec =
    1


{-| The SpecId of the function whose result is only a variable, its index in `nodes`.
-}
passThroughSpec : Int
passThroughSpec =
    3


{-| Returns the call of the function `specId` on 0, with the result type `T`.
-}
callOf : Int -> Mono.MonoExpr
callOf specId =
    Mono.MonoCall A.zero
        (Mono.MonoVarGlobal A.zero specId (Mono.mFunction Mono.topPoison [ Mono.MInt ] tT))
        [ Mono.MonoLiteral (Mono.LInt 0) Mono.MInt ]
        tT
        directInfo


{-| Returns the definition of a function `Int -> T` with the given body, whose lambda has
the id `uid`.
-}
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


{-| Returns the rows of `nodes` under the settings `config`.
-}
rows : Config.EcoConfig -> Reads.SpecTable HashedSpine.Row
rows config =
    Reads.fromAll (Reads.everything 0) "row" (Array.map (Maybe.andThen (HashedSpine.rowOf config)) nodes)


{-| The constructors of the program, by SpecId.
-}
constructors : Reads.SpecTable Mono.CtorShape
constructors =
    Reads.fromSome (Reads.everything (Array.length nodes)) "constructor" (\specId -> Kv.get specId ctorBySpec)


{-| The nodes of the program that `promote` is tested on, by SpecId. Node 0 is a pair of
the `Hash.hashed` of a call of each function. Node 1 is the builder, node 2 the constructor
`A`, and node 3 the pass-through.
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
