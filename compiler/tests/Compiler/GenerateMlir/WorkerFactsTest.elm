module Compiler.GenerateMlir.WorkerFactsTest exposing (suite)

{-| Which functions get a `$sret` or a `$psplit` worker is decided from facts found one
node at a time (`Compiler.GenerateMlir.StructReturn`, `Compiler.GenerateMlir.ParamSplit`).
A fact that left out what the node asks of another function would give a worker to a
function whose body then cannot be generated, or none where it should.

The programs are written by hand. `pair` is `( Int, Int )`, and a call always gives all
the arguments. The tests establish:

  - `f p = g p`, `g q = q.0`: both functions get a `$psplit` worker, `f` because `g` has
    one.
  - The same with `g q = q`, which needs the whole value: neither gets one.
  - `f p = g p`, `g q = f q`: neither gets one. Each would be possible only with the
    other's, and the table is built up from an empty one.
  - `even x = if c then ( x, x ) else odd x`, `odd x = even x`: with `sretFresh` both get a
    `$sret` worker, and without it only a function all of whose results are literals would,
    so neither does.
  - The same with a variable in place of the literal: neither gets one.
  - Callers do not matter: another function that calls each with a literal tuple and takes
    each result apart in a `let` changes none of these answers. A function that got or lost
    a worker by what a caller does would be generated again, with its other callers, when
    an unrelated module is edited.
  - A function that takes a tuple apart and builds one gets both workers.

Among what is not tested: custom types, tail-recursive functions, a tuple held in a `let`
or returned by a `$sret` worker at a call, and that the code generated with these tables
is right, which the end-to-end tests check.

-}

import Array
import Compiler.Config as Config
import Compiler.Core.Annotation as A
import Compiler.Elm.ModuleName as ModuleName
import Compiler.GenerateMlir.ParamSplit as ParamSplit
import Compiler.GenerateMlir.ParamSplitRun as ParamSplitRun
import Compiler.GenerateMlir.StructReturn as StructReturn
import Compiler.GenerateMlir.StructReturnRun as StructReturnRun
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Dict
import Expect
import Test exposing (Test)


{-| The tests the module docstring lists.
-}
suite : Test
suite =
    Test.describe "Worker decisions from facts"
        [ Test.test "psplit: a parameter passed on whole is split if the callee splits it" <|
            \_ -> splitWithAndWithoutCallers [ passOn 1, firstOf ] |> Expect.equal ( [ 0, 1 ], [ 0, 1 ] )
        , Test.test "psplit: nothing is split if the callee needs the whole value" <|
            \_ -> splitWithAndWithoutCallers [ passOn 1, identityOf ] |> Expect.equal ( [], [] )
        , Test.test "psplit: two workers that are only possible with each other are not made" <|
            \_ -> splitWithAndWithoutCallers [ passOn 1, passOn 0 ] |> Expect.equal ( [], [] )
        , Test.test "sret: two functions that return each other's results get workers with sretFresh" <|
            \_ ->
                ( returnWithAndWithoutCallers True (evenOdd literalPair), returnWithAndWithoutCallers False (evenOdd literalPair) )
                    |> Expect.equal ( ( [ 0, 1 ], [ 0, 1 ] ), ( [], [] ) )
        , Test.test "sret: neither gets one if a result is a variable" <|
            \_ -> returnWithAndWithoutCallers True (evenOdd (Mono.MonoVarLocal "t" pair)) |> Expect.equal ( [], [] )
        , Test.test "a function can get both" <|
            \_ -> ( splitSpecs [ double ], returnSpecs True [ double ] ) |> Expect.equal ( [ 0 ], [ 0 ] )
        ]


{-| Returns the answers of `splitSpecs` for the two functions of a program as they are, and
with a third that calls each with the literal `( 1, 1 )`.
-}
splitWithAndWithoutCallers : List Mono.MonoNode -> ( List Int, List Int )
splitWithAndWithoutCallers nodes =
    ( splitSpecs nodes, splitSpecs (nodes ++ [ callWithLiteral 0, callWithLiteral 1 ]) )


{-| Returns the answers of `returnSpecs` for the two functions of a program as they are, and
with a third that binds a result of each in a `let`.
-}
returnWithAndWithoutCallers : Bool -> List Mono.MonoNode -> ( List Int, List Int )
returnWithAndWithoutCallers fresh nodes =
    ( returnSpecs fresh nodes, returnSpecs fresh (nodes ++ [ bindsBoth ]) )


{-| Returns the specs that get a `$psplit` worker in a program with these nodes.
-}
splitSpecs : List Mono.MonoNode -> List Int
splitSpecs nodes =
    let
        default =
            Config.default
    in
    ParamSplitRun.promoted (table (ParamSplit.rowOf { default | psplitParams = True } Mono.layoutMapEmpty) nodes)
        |> Reads.wholeRows
        |> List.map Tuple.first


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
    StructReturnRun.promoted config (table (\_ -> Nothing) nodes) (table (StructReturn.rowOf config Mono.layoutMapEmpty) nodes)
        |> Reads.wholeRows
        |> List.map Tuple.first


{-| Returns the table of the rows of the nodes, by SpecId.
-}
table : (Mono.MonoNode -> Maybe row) -> List Mono.MonoNode -> Reads.SpecTable row
table rowOf nodes =
    Reads.fromAll (Reads.everything 0) "row" (Array.fromList (List.map rowOf nodes))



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


{-| `f p = callee p`, `callee` being a spec.
-}
passOn : Int -> Mono.MonoNode
passOn callee =
    function "p" pair (call callee (Mono.MonoVarLocal "p" pair) Mono.MInt)


{-| `g q = q.0`.
-}
firstOf : Mono.MonoNode
firstOf =
    function "q" pair (withFirst (Mono.MonoVarLocal "a" Mono.MInt))


{-| `s q = ( q.0, q.0 )`.
-}
double : Mono.MonoNode
double =
    let
        a =
            Mono.MonoVarLocal "a" Mono.MInt
    in
    function "q" pair (withFirst (Mono.MonoTupleCreate A.zero (Mono.T2 a a) pair))


{-| Returns `body` with `a` bound to the first element of the tuple `q`.
-}
withFirst : Mono.MonoExpr -> Mono.MonoExpr
withFirst body =
    Mono.MonoDestruct
        (Mono.MonoDestructor "a"
            (Mono.MonoIndex 0 Mono.Tuple2Container Mono.MInt (Mono.MonoRoot "q" pair))
            Mono.MInt
        )
        body
        (Mono.typeOf body)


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


{-| The program of `even` (spec 0), whose result is `result` or that of `odd`, and `odd`
(spec 1).
-}
evenOdd : Mono.MonoExpr -> List Mono.MonoNode
evenOdd result =
    let
        x =
            Mono.MonoVarLocal "x" Mono.MInt
    in
    [ function "x" Mono.MInt (Mono.MonoIf [ ( Mono.MonoLiteral (Mono.LBool True) Mono.MBool, result ) ] (call 1 x pair) pair)
    , function "x" Mono.MInt (call 0 x pair)
    ]


{-| A function that binds a result of spec 0 and one of spec 1.
-}
bindsBoth : Mono.MonoNode
bindsBoth =
    let
        bind name callee body =
            Mono.MonoLet (Mono.MonoDef name (call callee one pair)) body Mono.MInt
    in
    function "x" Mono.MInt (bind "a" 0 (bind "b" 1 (Mono.MonoVarLocal "x" Mono.MInt)))
