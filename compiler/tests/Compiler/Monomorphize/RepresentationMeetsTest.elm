module Compiler.Monomorphize.RepresentationMeetsTest exposing (suite)

{-| Tests of `Compiler.Monomorphize.RepresentationMeets`, which finds the _meets_ of
a program, the places where one value has two types. The choice of the forms relies on
it to find a value that would be held in two: with a meet missed, one place could build
a value in a form that another does not expect.

  - `slotKindOf` gives `Int`, `Float` and `Char` raw kinds of their own, and `Bool`,
    `String` and a type variable the boxed kind.
  - Two meets that share a type put their three types in one component, and a
    type in no meet is a component by itself.
  - In a tail-recursive function, a value of type `Maybe a` passed to a parameter of type
    `Maybe String` in a tail call is a meet, in a definition of the program and in one of
    a `let`. So is such a value put into a field of that type by a record update, and
    the type of the function itself where it is recorded with `Maybe a`. With equal
    types there is none.
  - `movesOnly` holds for every meet through an alias of a kernel that
    `Visibility.kernelUse` lists, such as `JsArray.push`, `List.append` and
    `Debug.toString`, whatever its two types are. It does not hold for a kernel that is
    not listed, or for a meet with no kernel alias.
  - When a node is added that passes a value recorded as `a` where the wrapper `P Int` is
    expected, `Steps.representation` fails and names the two types, with all checks off.
    It does so too for a `List a` and a `List P`. With `P` on both sides it succeeds.
  - A program that joins two lists of the wrapper `P Int` with `++` compiles with
    `repr.validate` on, which makes a representation fault that the passes introduce a
    compile error, and its MLIR names no constructor `P`.

The test of `++` does not show that `movesOnly` has an effect, and would pass without
it: the program has no meet with a type variable here. The dependencies of a test
program are mocks, of which only `List.cons` and `List.map2` are kernel aliases. The
program `test/elm/src/EraseWrapperMoveOnlyTest.elm` covers that effect.

Among what is not tested: the other meets that `collect` finds in a graph, and two
forms of one value other than an erased one and an ordinary one.

-}

import Array
import Compiler.AST.SourceBuilder
    exposing
        ( TypedDef
        , binopsExpr
        , callExpr
        , ctorExpr
        , intExpr
        , listExpr
        , makeModuleWithTypedDefsUnionsAliases
        , qualVarExpr
        , tType
        )
import Compiler.Config as Config
import Compiler.Core.TypeIds as TypeIds
import Compiler.Elm.ModuleName as ModuleName
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Source as Src
import Compiler.Monomorphize.RepresentationMeets as RM
import Compiler.Pipeline.Steps as Steps
import Dict
import Expect
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| A type variable that stands for a boxed value.
-}
var : Mono.MonoType
var =
    Mono.MVar TypeIds.firstMVarId Mono.CEcoValue


{-| The tests that the module docstring lists.
-}
suite : Test
suite =
    describe "Compiler.Monomorphize.RepresentationMeets"
        [ test "slot kinds" <|
            \_ ->
                List.map RM.slotKindOf [ Mono.MInt, Mono.MFloat, Mono.MChar, Mono.MBool, Mono.MString, var ]
                    |> Expect.equal [ RM.KInt, RM.KFloat, RM.KChar, RM.KBoxed, RM.KBoxed, RM.KBoxed ]
        , test "components join meets transitively" <|
            \_ ->
                let
                    comps =
                        RM.components (\_ -> True)
                            [ { a = Mono.mList Mono.MInt, b = Mono.mList var, root = True, spec = 0, site = "", via = RM.ViaOther }
                            , { a = Mono.mList var, b = Mono.mList Mono.MString, root = True, spec = 0, site = "", via = RM.ViaOther }
                            ]
                in
                RM.componentOf comps (Mono.mList Mono.MInt)
                    |> List.length
                    |> Expect.equal 3
        , test "a tail call's argument, a record update's value and the function's own type are meets" <|
            \_ ->
                let
                    maybeOf t =
                        Mono.mCustom ModuleName.maybe "Maybe" [ t ]

                    local name t =
                        Mono.MonoVarLocal name t

                    loop argument =
                        Mono.MonoTailCall "loop" [ ( "m", local "x" argument ) ] Mono.MString

                    function parameter argument =
                        Mono.MonoTailFunc [ ( "m", maybeOf Mono.MString ), ( "x", argument ) ]
                            (loop argument)
                            (Mono.mFunction Mono.topLegacy [ parameter, argument ] Mono.MString)

                    inLet argument =
                        Mono.MonoDefine
                            (Mono.MonoLet (Mono.MonoTailDef "loop" [ ( "m", maybeOf Mono.MString ), ( "x", argument ) ] (loop argument)) (Mono.MonoUnit) Mono.MUnit)
                            Mono.MUnit

                    recordType =
                        Mono.mRecord (Dict.singleton "f" (maybeOf Mono.MString))

                    update argument =
                        Mono.MonoTailFunc [ ( "r", recordType ), ( "x", argument ) ]
                            (Mono.MonoRecordUpdate (local "r" recordType) [ ( "f", local "x" argument ) ] recordType)
                            (Mono.mFunction Mono.topLegacy [ recordType, argument ] recordType)

                    wholeMeets node =
                        (RM.factsOfNode node).meets
                            |> List.filter .root
                            |> List.map (\m -> ( m.a, m.b ))
                in
                List.map wholeMeets
                    [ function (maybeOf Mono.MString) (maybeOf var)
                    , inLet (maybeOf var)
                    , update (maybeOf var)
                    , function (maybeOf Mono.MString) (maybeOf Mono.MString)
                    , inLet (maybeOf Mono.MString)
                    , update (maybeOf Mono.MString)
                    ]
                    |> Expect.equal
                        [ [ ( maybeOf var, maybeOf Mono.MString ) ]
                        , [ ( maybeOf var, maybeOf Mono.MString ) ]
                        , [ ( maybeOf var, maybeOf Mono.MString ) ]
                        , []
                        , []
                        , []
                        ]
        , test "a tail-recursive function recorded with another type is a meet" <|
            \_ ->
                (RM.factsOfNode
                    (Mono.MonoTailFunc [ ( "m", Mono.mList Mono.MString ) ]
                        (Mono.MonoVarLocal "m" (Mono.mList Mono.MString))
                        (Mono.mFunction Mono.topLegacy [ Mono.mList var ] (Mono.mList Mono.MString))
                    )
                ).meets
                    |> List.isEmpty
                    |> Expect.equal False
        , test "movesOnly: any types, through an alias of a listed kernel" <|
            \_ ->
                let
                    meet via b =
                        { a = Mono.MInt, b = b, root = False, spec = 0, site = "global->1", via = via }
                in
                List.map RM.movesOnly
                    [ meet (RM.ViaKernelAlias "JsArray" "push") var
                    , meet (RM.ViaKernelAlias "List" "append") var
                    , meet (RM.ViaKernelAlias "Debug" "toString") var
                    , meet (RM.ViaKernelAlias "Debugger" "unsafeCoerce") var
                    , meet RM.ViaOther var
                    , meet (RM.ViaKernelAlias "JsArray" "push") (Mono.mList var)
                    , { a = var, b = Mono.MInt, root = False, spec = 0, site = "global->1", via = RM.ViaKernelAlias "JsArray" "push" }
                    ]
                    |> Expect.equal [ True, True, True, False, False, True, True ]
        , test "a wrapper joined with ++ passes repr.validate and is erased" <|
            \_ ->
                case Pipeline.runToMlirWith validating movedThroughAppend of
                    Err msg ->
                        Expect.fail ("Compilation failed: " ++ msg)

                    Ok { mlirOutput } ->
                        String.contains "constructor = \"P\"" mlirOutput |> Expect.equal False
        , test "a value with an erased and an ordinary form is an error in every build (MONO_052)" <|
            \_ ->
                Expect.all
                    [ \_ -> Expect.equal (withCall wrapperP wrapperP) (Ok ())
                    , \_ -> withCall wrapperP var |> expectTwoForms
                    , \_ -> withCall (Mono.mList wrapperP) (Mono.mList var) |> expectTwoForms
                    ]
                    ()
        , test "a type in no meet is its own component" <|
            \_ ->
                RM.componentOf (RM.components (\_ -> True) []) Mono.MInt
                    |> Expect.equal [ Mono.MInt ]
        ]


{-| The type `P` of `movedThroughAppend`, which the passes erase to an `Int`.
-}
wrapperP : Mono.MonoType
wrapperP =
    Mono.mCustom (ModuleName.Canonical ( "eco", "example" ) "TestMod") "P" []


{-| Chooses the forms for `movedThroughAppend` with one node added, a loop that passes its argument of
type `argument` to its parameter of type `parameter`. No check is on.
-}
withCall : Mono.MonoType -> Mono.MonoType -> Result String ()
withCall parameter argument =
    Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) movedThroughAppend
        |> Result.andThen
            (\{ globalTypeEnv, monoGraph } ->
                let
                    (Mono.MonoGraph g) =
                        monoGraph

                    loop : Mono.MonoNode
                    loop =
                        Mono.MonoTailFunc [ ( "m", parameter ), ( "x", argument ) ]
                            (Mono.MonoTailCall "loop" [ ( "m", Mono.MonoVarLocal "x" argument ) ] Mono.MInt)
                            loopType

                    loopType : Mono.MonoType
                    loopType =
                        Mono.mFunction Mono.topLegacy [ parameter, argument ] Mono.MInt

                    -- Every node has an entry in the registry (MONO_005). The new one gets the next SpecId, its place in `nodes`.
                    ( _, registry ) =
                        Registry.getOrCreateSpecId (Mono.Global (ModuleName.Canonical ( "eco", "example" ) "TestMod") "loop") loopType g.registry
                in
                Steps.representation Pipeline.productionConfig globalTypeEnv (Mono.MonoGraph { g | nodes = Array.push (Just loop) g.nodes, registry = registry })
            )
        |> Result.map (\_ -> ())


{-| Passes if the result is the error for a value with two forms, and it names `P` in readable text.
-}
expectTwoForms : Result String () -> Expect.Expectation
expectTwoForms result =
    case result of
        Ok () ->
            Expect.fail "expected an error"

        Err message ->
            ( String.contains "one value in two forms in" message, String.contains "TestMod.P" message, String.contains "\u{0000}" message )
                |> Expect.equal ( True, True, False )


{-| The production configuration with `repr.validate` on.
-}
validating : Config.EcoConfig
validating =
    let
        cfg =
            Pipeline.productionConfig

        repr =
            cfg.repr
    in
    { cfg | repr = { repr | validate = True } }


{-| A module with `type P = P Int` and
`testValue = List.length ([ P 4 ] ++ [ P 5 ])`.
-}
movedThroughAppend : Src.Module
movedThroughAppend =
    let
        testValue : TypedDef
        testValue =
            { name = "testValue"
            , args = []
            , tipe = tType "Int" []
            , body =
                callExpr (qualVarExpr "List" "length")
                    [ binopsExpr [ ( listExpr [ callExpr (ctorExpr "P") [ intExpr 4 ] ], "++" ) ] (listExpr [ callExpr (ctorExpr "P") [ intExpr 5 ] ]) ]
            }
    in
    makeModuleWithTypedDefsUnionsAliases "TestMod"
        [ testValue ]
        [ { name = "P", args = [], ctors = [ { name = "P", args = [ tType "Int" [] ] } ] } ]
        []
