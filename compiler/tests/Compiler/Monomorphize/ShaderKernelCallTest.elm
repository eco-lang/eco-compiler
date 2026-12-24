module Compiler.Monomorphize.ShaderKernelCallTest exposing (suite)

{-| Tests that a GLSL shader becomes a call of the kernel `Elm.Kernel.WebGL.shader`
when it is monomorphized. The monomorphized graph has no form for a shader, so an
engine that did not make this call would reject the program or lose the shader.

The program is parsed from source text as an application module, and the default
imports of modules that the mock interfaces lack are dropped. Its shader is bound
inside a local function of `withShader` and passed to `keep`. `withShader` is written
with one parameter, though its type `Int -> Fn` has two arrows once the alias `Fn` is
expanded. That is on purpose: `Compiler.PreMono.EtaExpand` then adds the missing
parameter, and the walk that gives ids to the rebuilt definition meets the shader. The
shader's text spans several lines and has one attribute (`position`) and two uniforms (`scale`,
`offset`).

Each test checks that the graph holds exactly one call of the kernel, with three
arguments: the shader's source with its newlines restored, the attribute
names, and the uniform names in alphabetical order. It also checks that the
kernel's type has three parameters. The tests run the solver engine, the
substitution engine, and `EngineDiff`, which runs both and fails when
`Compiler.Monomorphize.Diff` finds a difference.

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


{-| Returns every call of `Elm.Kernel.WebGL.shader` in the graph's nodes.
-}
shaderCalls : Mono.MonoGraph -> List ShaderCall
shaderCalls (Mono.MonoGraph data) =
    Array.toList data.nodes
        |> List.filterMap identity
        |> List.concatMap nodeExprs
        |> List.concatMap (Traverse.foldExpr collect [])


{-| Adds `expr` to `acc` when it is a shader call. A call without exactly three
arguments is added with no source or names, and with its number of arguments as
`kernelParams`.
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


{-| Returns the text of a `String` literal, or `Nothing` for another expression.
-}
literalString : Mono.MonoExpr -> Maybe String
literalString expr =
    case expr of
        Mono.MonoLiteral (Mono.LStr s) Mono.MString ->
            Just s

        _ ->
            Nothing


{-| Returns the texts of a list of `String` literals, or `Nothing` for another
expression.
-}
stringList : Mono.MonoExpr -> Maybe (List String)
stringList expr =
    case expr of
        Mono.MonoList _ items _ ->
            List.foldr (\item acc -> Maybe.map2 (::) (literalString item) acc) (Just []) items

        _ ->
            Nothing


{-| Returns the expression a node holds, as a list, or an empty list when it has none.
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


{-| Tells whether an import names one of the mock interfaces.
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
