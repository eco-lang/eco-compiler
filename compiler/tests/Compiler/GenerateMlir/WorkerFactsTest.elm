module Compiler.GenerateMlir.WorkerFactsTest exposing (suite)

{-| Which functions get a `$sret` or a `$psplit` worker is decided from facts found one
node at a time (`Compiler.GenerateMlir.StructReturn`, `Compiler.GenerateMlir.ParamSplit`).
A fact that left out what the node asks of another function would give a worker to a
function whose body then cannot be generated, or none where it should.

The programs are written by hand. `pair` is `( Int, Int )`, and a call always gives all
the arguments. The tests establish:

  - `f p = g p`, `g q = q.0`, and a call of each with `( 1, 1 )`: both functions get a
    `$psplit` worker, `f` because `g` has one.
  - The same with `g q = q`, which needs the whole value: neither gets one.
  - The same with no call of `g` but `f`'s: neither gets one. `g`'s worker would be
    justified only by `f`'s, and `f`'s is possible only with `g`'s, and the table is built
    up from an empty one.
  - `even x = if c then ( x, x ) else odd x`, `odd x = even x`, and a `let` for a call of
    each: with `sretFresh` both get a `$sret` worker, and without it only a function
    all of whose results are literals would, so neither does.
  - The same with a variable in place of the literal: neither gets one.

Among what is not tested: custom types, tail-recursive functions, a tuple held in a `let`
or returned by a `$sret` worker at a call, and that the code generated with these tables
is right, which the end-to-end tests check.

-}

import Array exposing (Array)
import Compiler.Config as Config
import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.ParamSplit as ParamSplit
import Compiler.GenerateMlir.StructReturn as StructReturn
import Compiler.IR.Mono as Mono
import Dict
import Expect
import Kv
import Test exposing (Test)


{-| The tests the module docstring lists.
-}
suite : Test
suite =
    Test.describe "Worker decisions from facts"
        [ Test.test "psplit: a parameter passed on whole is split if the callee splits it" <|
            \_ -> splitSpecs [ passOn, firstOf, callWithLiteral 0, callWithLiteral 1 ] |> Expect.equal [ 0, 1 ]
        , Test.test "psplit: nothing is split if the callee needs the whole value" <|
            \_ -> splitSpecs [ passOn, identityOf, callWithLiteral 0, callWithLiteral 1 ] |> Expect.equal []
        , Test.test "psplit: two workers that only justify each other are not made" <|
            \_ -> splitSpecs [ passOn, firstOf, callWithLiteral 0 ] |> Expect.equal []
        , Test.test "sret: two functions that return each other's results get workers with sretFresh" <|
            \_ ->
                ( returnSpecs True (evenOdd literalPair), returnSpecs False (evenOdd literalPair) )
                    |> Expect.equal ( [ 0, 1 ], [] )
        , Test.test "sret: neither gets one if a result is a variable" <|
            \_ -> returnSpecs True (evenOdd (Mono.MonoVarLocal "t" pair)) |> Expect.equal []
        ]


{-| Returns the specs that get a `$psplit` worker in a program with these nodes.
-}
splitSpecs : List Mono.MonoNode -> List Int
splitSpecs nodes =
    let
        default =
            Config.default
    in
    ParamSplit.promoted Kv.empty Kv.empty (table (ParamSplit.factsOf { default | psplitParams = True } Mono.layoutMapEmpty) nodes)
        |> Dict.keys


{-| Returns the specs that get a `$sret` worker in a program with these nodes, with
`sretFresh` as given.
-}
returnSpecs : Bool -> List Mono.MonoNode -> List Int
returnSpecs fresh nodes =
    let
        default =
            Config.default

        config =
            { default | sretResults = True, sretFresh = fresh }
    in
    StructReturn.promoted config Kv.empty (table (StructReturn.factsOf config Mono.layoutMapEmpty) nodes)
        |> Kv.foldUnordered (\specId _ acc -> specId :: acc) []
        |> List.sort


{-| Returns the facts of the nodes, by SpecId.
-}
table : (Mono.MonoNode -> facts) -> List Mono.MonoNode -> Array (Maybe facts)
table factsOf nodes =
    Array.fromList (List.map (\node -> Just (factsOf node)) nodes)



-- ====== PROGRAMS ======


{-| The type `( Int, Int )`.
-}
pair : Mono.MonoType
pair =
    Mono.mTuple (Mono.T2 Mono.MInt Mono.MInt)


{-| Builds the definition of a function of one parameter.
-}
function : String -> Mono.MonoType -> Mono.MonoExpr -> Mono.MonoNode
function param paramType body =
    let
        tipe =
            Mono.mFunction Mono.topLegacy [ paramType ] (Mono.typeOf body)
    in
    Mono.MonoDefine
        (Mono.MonoClosure
            { lambdaId = Mono.AnonymousLambda (ModuleName.Canonical ( "author", "proj" ) "M") 0
            , srcLambda = Nothing
            , lssMember = Nothing
            , captures = []
            , params = [ ( param, paramType ) ]
            , closureKind = Nothing
            , captureAbi = Nothing
            }
            body
            tipe
        )
        tipe


{-| Builds a call of the spec `callee` with one argument.
-}
call : Int -> Mono.MonoExpr -> Mono.MonoType -> Mono.MonoExpr
call callee arg result =
    Mono.MonoCall A.zero
        (Mono.MonoVarGlobal A.zero callee (Mono.mFunction Mono.topLegacy [ Mono.typeOf arg ] result))
        [ arg ]
        result
        Mono.defaultCallInfo


{-| The literal 1.
-}
one : Mono.MonoExpr
one =
    Mono.MonoLiteral (Mono.LInt 1) Mono.MInt


{-| The literal `( 1, 1 )`.
-}
literalPair : Mono.MonoExpr
literalPair =
    Mono.MonoTupleCreate A.zero (Mono.T2 one one) pair


{-| `f p = g p`, `g` being spec 1.
-}
passOn : Mono.MonoNode
passOn =
    function "p" pair (call 1 (Mono.MonoVarLocal "p" pair) Mono.MInt)


{-| `g q = q.0`.
-}
firstOf : Mono.MonoNode
firstOf =
    function "q"
        pair
        (Mono.MonoDestruct
            (Mono.MonoDestructor "a"
                (Mono.MonoIndex 0 Mono.Tuple2Container Mono.MInt (Mono.MonoRoot "q" pair))
                Mono.MInt
            )
            (Mono.MonoVarLocal "a" Mono.MInt)
            Mono.MInt
        )


{-| `g q = q`.
-}
identityOf : Mono.MonoNode
identityOf =
    function "q" pair (Mono.MonoVarLocal "q" pair)


{-| `h x = callee ( 1, 1 )`, `callee` being a spec.
-}
callWithLiteral : Int -> Mono.MonoNode
callWithLiteral callee =
    function "x" Mono.MInt (call callee literalPair Mono.MInt)


{-| The program of `even` (spec 0), whose result is `result` or that of `odd`, `odd`
(spec 1), and a function that binds a result of each.
-}
evenOdd : Mono.MonoExpr -> List Mono.MonoNode
evenOdd result =
    let
        x =
            Mono.MonoVarLocal "x" Mono.MInt

        bind name callee body =
            Mono.MonoLet (Mono.MonoDef name (call callee one pair)) body Mono.MInt
    in
    [ function "x" Mono.MInt (Mono.MonoIf [ ( Mono.MonoLiteral (Mono.LBool True) Mono.MBool, result ) ] (call 1 x pair) pair)
    , function "x" Mono.MInt (call 0 x pair)
    , function "x" Mono.MInt (bind "a" 0 (bind "b" 1 x))
    ]
