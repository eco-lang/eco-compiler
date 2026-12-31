module TestLogic.Generate.CodeGen.SliceAsksTest exposing (suite)

{-| Runs `TestLogic.Generate.CodeGen.SliceAsks` over the SourceIR catalogue, with the default configuration and without the
workers and constant thunks (CGEN\_124), and over programs for what the catalogue does not reach:

  - "a copied encoder names a function": the body of `item` is copied into the fused encoder of `testValue`, and `code`
    is named only there.
  - "a copied encoder with a closure": the body of `item` is copied in the same way, and the closure in it is named nowhere else.
  - "an encoder that maps itself": `nest` looks for its own body.
  - "a callback that is a parameter": the kernel function calls `add` directly, which `repeat` names nowhere
    else, and in the second program a partial application.
  - "a callback of a list template": the same for a `List` function. The test programs have no such function with a body, so
    the template is put into the table.
  - "the init of the flags": only the main entry names it. The test programs have no flags, so main stands in for it.

-}

import Array
import Compiler.Config as Config
import Compiler.Elm.Package as Pkg
import Compiler.GenerateMlir.Backend as Backend
import Compiler.GenerateMlir.Context as Ctx
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Reads as Reads
import Compiler.IR.Mono.Registry as Registry
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Compiler.Parse.Module as Parse
import Expect
import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.Generate.CodeGen.SliceAsks as SliceAsks
import TestLogic.TestPipeline as Pipeline


{-| The check over the catalogue and the programs.
-}
suite : Test
suite =
    Test.describe "Code generation reads only what the slice asked for"
        [ StandardTestSuites.expectSuite SliceAsks.expectSlicesAskForAll "code generation reads only what the slice asked for"
        , StandardTestSuites.expectSuite (SliceAsks.expectSlicesAskForAllWith workersOff) "without workers, it reads only what the slice asked for"
        , program "a copied encoder names a function" copiedEncoder
        , program "a copied encoder with a closure" encoderWithClosure
        , program "an encoder that maps itself" ownEncoder
        , program "a callback that is a parameter" (combined "add")
        , program "a callback that is a parameter, partly applied" (combined "(add3 1)")
        , Test.test "a callback of a list template" <|
            \_ -> withProgram mapped (\graph -> SliceAsks.expectAsksForAll (withTemplate graph (Backend.buildContext Pipeline.productionConfig graph)) graph)
        , Test.test "the init of the flags" <|
            \_ ->
                withProgram copiedEncoder
                    (\(Mono.MonoGraph g) ->
                        let
                            (Mono.StaticMain mainSpec) =
                                g.main

                            graph : Mono.MonoGraph
                            graph =
                                Mono.MonoGraph { g | flagsDecoder = Just mainSpec }
                        in
                        SliceAsks.expectAsksForAll (Backend.buildContext Pipeline.productionConfig graph) graph
                    )
        ]


workersOff : Config.EcoConfig
workersOff =
    let
        config : Config.EcoConfig
        config =
            Pipeline.productionConfig
    in
    { config | sretResults = False, psplitParams = False, constThunks = 0 }


{-| The check of one program.
-}
program : String -> String -> Test
program label source =
    Test.test label <|
        \_ -> withProgram source (\graph -> SliceAsks.expectAsksForAll (Backend.buildContext Pipeline.productionConfig graph) graph)


{-| Compiles the program and gives it to `check` after all optimizations.
-}
withProgram : String -> (Mono.MonoGraph -> Expect.Expectation) -> Expect.Expectation
withProgram source check =
    case Parse.fromByteString (Parse.Package Pkg.core) (header ++ source) of
        Err _ ->
            Expect.fail "the program does not parse"

        Ok srcModule ->
            case Pipeline.runToGlobalOptWith Pipeline.productionConfig srcModule of
                Err msg ->
                    Expect.fail ("Failed to optimize: " ++ msg)

                Ok { optimizedMonoGraph } ->
                    check optimizedMonoGraph


header : String
header =
    """module Test exposing (..)

import Basics exposing (..)
import List exposing ((::))
import Bytes exposing (Bytes, Endianness(..))
import Bytes.Encode as E


code : Int -> Int
code n =
    if n <= 0 then
        0

    else
        code (n - 1)


add : Int -> Int -> Int
add k n =
    if n <= 0 then
        k

    else
        add k (n - 1)


add3 : Int -> Int -> Int -> Int
add3 j k n =
    if n <= 0 then
        j

    else
        add3 k j (n - 1)


"""


copiedEncoder : String
copiedEncoder =
    """item : Int -> E.Encoder
item n =
    E.unsignedInt8 (code n)


testValue : List Int -> Bytes
testValue xs =
    E.encode (E.sequence [ E.unsignedInt32 BE (List.length xs), E.sequence (List.map item xs) ])
"""


encoderWithClosure : String
encoderWithClosure =
    """apply : Int -> (Int -> Int) -> Int
apply n f =
    if n <= 0 then
        f n

    else
        apply (n - 1) f


item : Int -> E.Encoder
item n =
    E.unsignedInt8 (apply 2 (\\x -> x * n + x))


testValue : List Int -> Bytes
testValue xs =
    E.encode (E.sequence [ E.unsignedInt32 BE (List.length xs), E.sequence (List.map item xs) ])
"""


ownEncoder : String
ownEncoder =
    """size : Int -> Bytes -> Int
size n bytes =
    if n <= 0 then
        0

    else
        size (n - 1) bytes


down : Int -> List Int
down n =
    if n <= 0 then
        []

    else
        n :: down (n - 1)


nest : Int -> E.Encoder
nest n =
    E.unsignedInt8 (size n (E.encode (let xs = down n in E.sequence [ E.unsignedInt32 BE (List.length xs), E.sequence (List.map nest xs) ])))


testValue : Int -> Bytes
testValue n =
    E.encode (nest n)
"""


combined : String -> String
combined callback =
    """repeat : Int -> (Int -> Int -> Int) -> List Int -> List Int
repeat n f xs =
    if n <= 0 then
        xs

    else
        repeat (n - 1) f (Elm.Kernel.List.map2 f xs xs)


testValue : List Int -> List Int
testValue xs =
    repeat 2 """ ++ callback ++ """ xs
"""


mapped : String
mapped =
    """mapOver : (Int -> Int) -> List Int -> List Int
mapOver f xs =
    case xs of
        [] ->
            []

        x :: rest ->
            f x :: mapOver f rest


testValue : List Int -> List Int
testValue xs =
    mapOver code (add3 1 2 3 :: xs)
"""


{-| Makes `mapOver` the `List.map` that calls `add3`, which its body does not name.
-}
withTemplate : Mono.MonoGraph -> Ctx.Context -> Ctx.Context
withTemplate (Mono.MonoGraph g) ctx =
    let
        specOf : String -> Maybe Int
        specOf name =
            List.range 0 (Array.length g.nodes - 1)
                |> List.filter
                    (\specId ->
                        case ( Registry.lookupSpecKey specId g.registry, Array.get specId g.nodes ) of
                            ( Just ( Mono.Global _ n, _ ), Just (Just _) ) ->
                                n == name

                            _ ->
                                False
                    )
                |> List.head

        template : ListTemplate.Info
        template =
            { op = ListTemplate.TMap, callee = Maybe.map Mono.CallbackSpec (specOf "add3"), elemKind = 1, resultKind = 1 }

        rowOf : Int -> Maybe ListTemplate.Info
        rowOf specId =
            if Just specId == specOf "mapOver" then
                Just template

            else
                Nothing

        tables : Ctx.Tables
        tables =
            ctx.tables
    in
    { ctx | tables = { tables | listTemplates = Reads.fromSome (Reads.everything (Array.length g.nodes)) "list template" rowOf } }
