module Compiler.Monomorphize.AnalysisTest exposing (suite)

{-| Tests that `Compiler.Monomorphize.Analysis.computeCtorShapes` gives
constructor shapes to the custom types a program reaches only through another
type's constructor fields.

The runtime handles a port's payload, a host's flags and a value of a Dynamic
witness's type by a description of the type, which is made from these shapes. If
`Point` had none, its description would have no constructors, so that nothing could
build a `Point` from it, and the search for a function inside a type
(`Compiler.Monomorphize.DynamicTypes.findFunction`) would miss one in a field of
`Point`. The fixture declares `type Shape = Circle Point` and
`type Point = Point Int`, so `Point` is reached only through `Shape`.

  - From `Shape` alone (a port payload or host flags type), the table has the shapes of
    `Shape` and of `Point`, and from no type it has neither.
  - A call whose `printType` is `Shape` (a Dynamic witness), in a node whose
    own types do not mention it, gives the shapes of both. The type is among the
    `printed` types of the node's part, and not among its `customs`.
  - A constructor field that is a type parameter has the type of its argument, also
    when the argument is the type variable with the first id. If the parameters
    were numbered from that id, the argument would be replaced by the type of the
    first parameter.
  - Through the whole pipeline, an incoming port of `Shape` whose tagger never
    takes the value apart registers `Shape` as its payload type, and the
    graph's table has the shapes of `Point`.

Among what is not tested: a recursive type reached only through fields, and a
field type whose declaration is missing (it is left out).

-}

import Compiler.Core.Annotation as A
import Compiler.Core.Id as Id
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Interface.Basic as Basic
import Compiler.IR.Canonical as Can
import Compiler.IR.Mono as Mono
import Compiler.IR.Source as Src
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Monomorphize.Analysis as Analysis
import Compiler.Monomorphize.Contribution as Contribution
import Compiler.Parse.Module as Parse
import Dict
import Expect
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| Returns the shapes for the custom types found in `types`.
-}
shapesOf : TypeEnv.GlobalTypeEnv -> List Mono.MonoType -> Mono.LayoutMap (List Mono.CtorShape)
shapesOf env types =
    Analysis.computeCtorShapes env (List.foldl Analysis.collectCustomTypesFromMonoType Analysis.noCustomTypes types)


{-| The tests that the module docstring lists.
-}
suite : Test
suite =
    Test.describe "Analysis.computeCtorShapes: types reached only through constructor fields"
        [ Test.test "a parameter's argument is not substituted into" <|
            \_ ->
                -- `type Step state a = Loop state | Done a`, at an argument that is the first type variable.
                Analysis.instantiateCtorField [ "state", "a" ] [ Mono.mList Mono.MInt, Mono.MVar Id.first Mono.CEcoValue ] (Can.TVar "a")
                    |> Expect.equal (Mono.MVar Id.first Mono.CEcoValue)
        , Test.test "a root's field types get their shapes too" <|
            withTypeEnv declarations <|
                \env ->
                    shapesOf env [ shape ]
                        |> ctorNames
                        |> Expect.equal [ "Circle", "Point" ]
        , Test.test "without the root, neither type has shapes" <|
            withTypeEnv declarations <|
                \env ->
                    shapesOf env []
                        |> ctorNames
                        |> Expect.equal []
        , Test.test "a call's printType is a root" <|
            withTypeEnv declarations <|
                \env ->
                    shapesOf env (Contribution.ofNode witnessNode).printed
                        |> ctorNames
                        |> Expect.equal [ "Circle", "Point" ]
        , Test.test "a printType is kept apart from the types of the node" <|
            \_ ->
                (Contribution.ofNode witnessNode).customs
                    |> Expect.equal []
        , Test.test "a port payload's nested-only type gets its shapes through the pipeline" <|
            \_ ->
                case parse portProgram of
                    Err message ->
                        Expect.fail message

                    Ok modul ->
                        case Pipeline.runToMonoWith (Pipeline.withoutReprPasses Pipeline.productionConfig) modul of
                            Err message ->
                                Expect.fail ("fixture does not compile: " ++ message)

                            Ok { monoGraph } ->
                                case monoGraph of
                                    Mono.MonoGraph g ->
                                        Expect.all
                                            [ \_ -> Expect.equal [ shape ] (List.map .payloadType g.ports)
                                            , \_ ->
                                                Expect.equal (Just [ "Point" ])
                                                    (Mono.layoutMapGet point g.ctorShapes |> Maybe.map (List.map .name))
                                            ]
                                            ()
        ]



-- ====== FIXTURES ======


{-| The declarations every fixture program starts with.
-}
declarations : String
declarations =
    """
type Shape
    = Circle Point


type Point
    = Point Int
"""


{-| A program with an incoming port of `Shape`, subscribed to by a tagger that
ignores the value, so that no node takes a `Point` apart or builds one.
-}
portProgram : String
portProgram =
    """port module Test exposing (..)

"""
        ++ declarations
        ++ """

port inp : (Shape -> msg) -> Sub msg


testValue : Sub Int
testValue =
    inp (\\_ -> 0)
"""


{-| The module `Test` of the fixture programs, in `eco/example`, the package that the
test pipeline gives them.
-}
home : ModuleName.Canonical
home =
    ModuleName.Canonical ( "eco", "example" ) "Test"


{-| The type `Shape` of `declarations`.
-}
shape : Mono.MonoType
shape =
    Mono.mCustom home "Shape" []


{-| The type `Point` of `declarations`, which only a field of `Shape` mentions.
-}
point : Mono.MonoType
point =
    Mono.mCustom home "Point" []


{-| A node whose body calls a kernel with `printType` `Shape`, as
`DynamicTypes` records on a `Dynamic.witnessFor` call, while every type the
node's expressions have is `()`.
-}
witnessNode : Mono.MonoNode
witnessNode =
    let
        callInfo =
            Mono.defaultCallInfo
    in
    Mono.MonoDefine
        (Mono.MonoCall A.zero
            (Mono.MonoVarKernel A.zero "Eco" "Dynamic" "witnessFor" (Mono.mFunction Mono.topPoison [ Mono.MUnit ] Mono.MUnit))
            [ Mono.MonoUnit ]
            Mono.MUnit
            { callInfo | printType = Just shape }
        )
        Mono.MUnit


{-| The constructor names in a shape table, sorted.
-}
ctorNames : Mono.LayoutMap (List Mono.CtorShape) -> List String
ctorNames table =
    Mono.layoutMapValues table |> List.concat |> List.map .name |> List.sort


{-| Parses a fixture as an application module, keeping only the imports the
mock interfaces can resolve.
-}
parse : String -> Result String Src.Module
parse source =
    case Parse.fromByteString Parse.Application source of
        Ok (Src.Module m) ->
            Ok (Src.Module { m | imports = List.filter isMockImport m.imports })

        Err _ ->
            Err "fixture does not parse"


{-| Runs `k` on the global type environment of a program holding `decls` and a
`testValue`, as the pipeline builds it for monomorphization.
-}
withTypeEnv : String -> (TypeEnv.GlobalTypeEnv -> Expect.Expectation) -> () -> Expect.Expectation
withTypeEnv decls k _ =
    case parse ("module Test exposing (..)\n\n" ++ decls ++ "\n\ntestValue : Int\ntestValue =\n    1\n") of
        Err message ->
            Expect.fail message

        Ok modul ->
            case Pipeline.runToMono modul of
                Err message ->
                    Expect.fail ("fixture does not compile: " ++ message)

                Ok { globalTypeEnv } ->
                    k globalTypeEnv


{-| Whether an import names one of the mock interfaces.
-}
isMockImport : Src.Import -> Bool
isMockImport (Src.Import ( _, A.At _ name ) _ _) =
    Dict.member name Basic.testIfaces
