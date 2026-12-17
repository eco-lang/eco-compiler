module Compiler.Monomorphize.ShaderKernelCallTest exposing (suite)

{-| Tests that a GLSL shader monomorphizes to a call of the kernel
`Elm.Kernel.WebGL.shader` (plans/eco-0.3.0-elm-explorations-08-webgl-kernel.md,
W1), under each monomorphization engine: the solver engine (the default), the
substitution engine, and `EngineDiff`, which runs both and fails unless they
agree.

The program is the source text of a module named `Test`, parsed as an
application module, with the default imports of modules that
`Compiler.Elm.Interface.Basic.testIfaces` lacks dropped. `withShader`,
annotated `Int -> Fn` with `Fn` an alias of `Int -> Int` and written with one
parameter, is a `let` around a local function whose body binds a shader and
passes it to `keep`, so the shader is reached and η-expansion mints it. The
shader's text spans several lines and has one attribute (`position`) and two
uniforms (`scale`, `offset`).

Each engine's test passes when the graph holds exactly one call whose callee
is `MonoVarKernel "Elm" "WebGL" "shader"`, of three arguments: the shader's
source with its newlines restored (`Shader.unescape`), the attribute names and
the uniform names, as `String` literals in name order; and the kernel's type
has three parameters (MONO\_037: it has no alias).

Before W1 the solver engine rejected the program with
`MONOMORPHIZATION ERROR ... unsupported: shader`, and the substitution engine
replaced the shader by a unit.

-}

import Array
import Compiler.Config as Config
import Compiler.Core.Annotation as A
import Compiler.Elm.Interface.Basic as Basic
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Traverse as Traverse
import Compiler.IR.Source as Src
import Compiler.Parse.Module as Parse
import Dict
import Expect exposing (Expectation)
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| One test per engine.
-}
suite : Test
suite =
    Test.describe "A GLSL shader monomorphizes to a call of Elm.Kernel.WebGL.shader"
        [ Test.test "solver engine" <| \_ -> expectShaderCall Config.EngineSolver
        , Test.test "substitution engine" <| \_ -> expectShaderCall Config.EngineSubst
        , Test.test "both engines agree (EngineDiff)" <| \_ -> expectShaderCall Config.EngineDiff
        ]


{-| What a shader call carries: its source, attribute names, uniform names and
the number of parameters of the kernel's type.
-}
type alias ShaderCall =
    { source : Maybe String
    , attributes : Maybe (List String)
    , uniforms : Maybe (List String)
    , kernelParams : Int
    }


{-| Monomorphizes the program under `engine` and checks its one shader call.
-}
expectShaderCall : Config.MonoEngine -> Expectation
expectShaderCall engine =
    case Parse.fromByteString Parse.Application source of
        Ok (Src.Module m) ->
            let
                d =
                    Pipeline.productionConfig

                mono =
                    d.mono

                config =
                    { d | mono = { mono | engine = engine } }
            in
            case Pipeline.runToMonoWith config (Src.Module { m | imports = List.filter isMockImport m.imports }) of
                Ok artifacts ->
                    Expect.equal
                        [ { source = Just glslText
                          , attributes = Just [ "position" ]
                          , uniforms = Just [ "offset", "scale" ]
                          , kernelParams = 3
                          }
                        ]
                        (shaderCalls artifacts.monoGraph)

                Err message ->
                    Expect.fail message

        Err _ ->
            Expect.fail "fixture failed to parse"


{-| Every call of `Elm.Kernel.WebGL.shader` in the graph's nodes.
-}
shaderCalls : Mono.MonoGraph -> List ShaderCall
shaderCalls (Mono.MonoGraph data) =
    Array.toList data.nodes
        |> List.filterMap identity
        |> List.concatMap nodeExprs
        |> List.concatMap (Traverse.foldExpr collect [])


{-| Adds `expr` to `acc` when it is a shader call.
-}
collect : Mono.MonoExpr -> List ShaderCall -> List ShaderCall
collect expr acc =
    case expr of
        Mono.MonoCall _ (Mono.MonoVarKernel _ "Elm" "WebGL" "shader" kernelType) args _ _ ->
            case args of
                [ src, attrs, unifs ] ->
                    { source = literalString src
                    , attributes = stringList attrs
                    , uniforms = stringList unifs
                    , kernelParams = List.length (Tuple.first (Mono.decomposeFunctionType kernelType))
                    }
                        :: acc

                _ ->
                    { source = Nothing, attributes = Nothing, uniforms = Nothing, kernelParams = List.length args } :: acc

        _ ->
            acc


{-| The text of a `String` literal.
-}
literalString : Mono.MonoExpr -> Maybe String
literalString expr =
    case expr of
        Mono.MonoLiteral (Mono.LStr s) Mono.MString ->
            Just s

        _ ->
            Nothing


{-| The texts of a list of `String` literals.
-}
stringList : Mono.MonoExpr -> Maybe (List String)
stringList expr =
    case expr of
        Mono.MonoList _ items _ ->
            List.foldr (\item acc -> Maybe.map2 (::) (literalString item) acc) (Just []) items

        _ ->
            Nothing


{-| The expressions a node holds.
-}
nodeExprs : Mono.MonoNode -> List Mono.MonoExpr
nodeExprs node =
    case node of
        Mono.MonoDefine expr _ ->
            [ expr ]

        Mono.MonoTailFunc _ expr _ ->
            [ expr ]

        Mono.MonoPortIncoming expr _ ->
            [ expr ]

        Mono.MonoPortOutgoing expr _ ->
            [ expr ]

        _ ->
            []


{-| Whether an import names one of the mock interfaces.
-}
isMockImport : Src.Import -> Bool
isMockImport (Src.Import ( _, A.At _ name ) _ _) =
    Dict.member name Basic.testIfaces


{-| The shader's GLSL text, as the program writes it between `[glsl|` and `|]`.
-}
glslText : String
glslText =
    "\nattribute vec3 position;\nuniform float scale;\nuniform float offset;\nvoid main () { gl_Position = vec4(position * scale + offset, 1.0); }\n"


{-| The program's source text.
-}
source : String
source =
    """module Test exposing (..)


type alias Fn =
    Int -> Int


withShader : Int -> Fn
withShader n =
    let
        h z =
            let
                s =
                    [glsl|""" ++ glslText ++ """|]
            in
            keep s (z + n)
    in
    h


keep : a -> Int -> Int
keep _ x =
    x


testValue =
    withShader 1 2
"""
