module Compiler.PreMono.CoercionKernelTest exposing (suite)

{-| Tests for _coercion kernels_: kernels whose first argument already is the
Elm function that a call with that argument alone stands for. The one these tests
use is `HtmlAsJson.taggerFunction : Tagger -> (a -> msg)`.

`Compiler.PreMono.TypedKernelValues` can turn a polymorphic kernel called with too
few arguments into a lambda (_eta-expansion_). Expanded, `taggerFunction tagger`
would be `\_kv -> taggerFunction tagger _kv`, whose parameter has the type `a` has
at that place. Nothing ties that type to the tagger's own parameter: it can be
undetermined, or wrong, and the generated code would then call the kernel with an
`Int` message boxed. So the call must be left alone, and code generation must
use the argument itself as its value.

The main fixture is the event decoding of `Test.Html.Internal.Inert` in
elm-explorations/test, cut down as in
`Compiler.Monomorphize.KernelFreeTypeVariableTest`. It is used at the message `42`,
a `number` that becomes an `Int` only at the end of monomorphization, and at a
message of a custom type. Two smaller fixtures use the kernel as a function value
and with both arguments.

What the tests establish:

  - `KernelAbi.isCoercionKernel` holds for `HtmlAsJson.taggerFunction`, and not for
    `HtmlAsJson.eventHandler` or `Json.succeed`.
  - `TypedKernelValues` makes no lambda in the main fixture, and one where the
    kernel is a function value.
  - The MLIR of the main fixture does not mention the kernel's symbol, under the
    solver engine, the substitution engine, and `EngineDiff`, which runs both and
    fails when `Compiler.Monomorphize.Diff` finds a difference.
  - With both arguments, the MLIR has a call of the kernel and no closure over it,
    under the solver and the substitution engine.

Among what is not tested: the number of operands of that call, and what a compiled
program does. `test/elm-explorations/src/TestHtmlEventMixedMsgTest.elm` and
`TestHtmlEventPrimitiveMsgTest.elm` beside it run the library's own code.

-}

import Compiler.Config as Config
import Compiler.Elm.Package as Pkg
import Compiler.IR.Kernel.Abi as KernelAbi
import Compiler.IR.Source as Src
import Compiler.Parse.Module as Parse
import Compiler.PreMono.TypedKernelValues as TypedKernelValues
import Expect exposing (Expectation)
import Test exposing (Test, describe, test)
import TestLogic.TestPipeline as Pipeline


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "coercion kernels (MONO_037 exception, F5)"
        [ test "taggerFunction is the one coercion kernel" <|
            \_ ->
                Expect.equal
                    [ True, False, False ]
                    [ KernelAbi.isCoercionKernel "HtmlAsJson" "taggerFunction"
                    , KernelAbi.isCoercionKernel "HtmlAsJson" "eventHandler"
                    , KernelAbi.isCoercionKernel "Json" "succeed"
                    ]
        , test "a one-argument coercion kernel call is not eta-expanded" <|
            \_ -> expectKernelMetrics fixture { values = 0, partials = 0 }
        , test "a coercion kernel used as a value is still eta-expanded" <|
            \_ -> expectKernelMetrics valueUseFixture { values = 1, partials = 0 }
        , test "the one-argument call lowers to its argument (solver engine)" <|
            \_ -> expectKernelSymbolCount 0 (Pipeline.runToMlir |> onFixture fixture)
        , test "the one-argument call lowers to its argument (substitution engine)" <|
            \_ -> expectKernelSymbolCount 0 (Pipeline.runToMlirStage5 |> onFixture fixture)
        , test "the one-argument call lowers to its argument (EngineDiff: both engines agree)" <|
            \_ -> expectKernelSymbolCount 0 (Pipeline.runToMlirWith (withEngine Config.EngineDiff) |> onFixture fixture)
        , test "a saturated call stays a call of the two-argument kernel" <|
            \_ -> expectSaturatedKernelCall (Pipeline.runToMlir |> onFixture saturatedFixture)
        , test "a saturated call stays a call of the two-argument kernel (substitution engine)" <|
            \_ -> expectSaturatedKernelCall (Pipeline.runToMlirStage5 |> onFixture saturatedFixture)
        ]



-- ====== HELPERS ======


{-| Returns the production configuration with `engine` as its engine and without the
representation passes, as `Compiler.Monomorphize.KernelFreeTypeVariableTest` runs
this fixture.
-}
withEngine : Config.MonoEngine -> Config.EcoConfig
withEngine engine =
    let
        d =
            Pipeline.withoutReprPasses Pipeline.productionConfig

        mono =
            d.mono
    in
    { d | mono = { mono | engine = engine } }


{-| Parses `source` and applies `run` to the module. It is parsed as part of
elm/core because a reference to an `Elm.Kernel` module needs a package that
`Pkg.isKernel` accepts.
-}
onFixture : String -> (Src.Module -> Result String a) -> Result String a
onFixture source run =
    case Parse.fromByteString (Parse.Package Pkg.core) source of
        Ok m ->
            run m

        Err _ ->
            Err "fixture failed to parse"


{-| Checks the metrics of `TypedKernelValues.run` on `source`: `values` counts the
kernels used as function values that became lambdas, and `partials` the calls with
too few arguments that did. No other pre-monomorphization pass runs first.
-}
expectKernelMetrics : String -> TypedKernelValues.Metrics -> Expectation
expectKernelMetrics source expected =
    case Pipeline.runToAssigned |> onFixture source of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok assigned ->
            let
                ( _, _, metrics ) =
                    TypedKernelValues.run False assigned.mvarState assigned.graph
            in
            metrics |> Expect.equal expected


{-| The C++ symbol of `Elm.Kernel.HtmlAsJson.taggerFunction`.
-}
kernelSymbol : String
kernelSymbol =
    "Elm_Kernel_HtmlAsJson_taggerFunction"


{-| Checks how many times the MLIR text mentions the kernel's symbol, whether in a
declaration, a call or a closure over it.
-}
expectKernelSymbolCount : Int -> Result String { a | mlirOutput : String } -> Expectation
expectKernelSymbolCount expected result =
    case result of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok { mlirOutput } ->
            List.length (String.indexes kernelSymbol mlirOutput)
                |> Expect.equal expected


{-| Checks that the MLIR text has at least one call of the kernel and no closure made
from it. The number of operands is not checked.
-}
expectSaturatedKernelCall : Result String { a | mlirOutput : String } -> Expectation
expectSaturatedKernelCall result =
    case result of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok { mlirOutput } ->
            let
                callLines =
                    String.lines mlirOutput
                        |> List.filter (\l -> String.contains ("eco.call @" ++ kernelSymbol ++ "(") l || String.contains ("\"eco.call\"") l && String.contains kernelSymbol l)
            in
            Expect.all
                [ \_ -> List.length callLines |> Expect.atLeast 1
                , \_ -> List.length (String.indexes ("function = @" ++ kernelSymbol) mlirOutput) |> Expect.equal 0
                ]
                ()



-- ====== FIXTURES ======


{-| The start of each fixture: its imports and types, and `expect`, which ties a message
to the message type of a handler.
-}
fixtureHeader : String
fixtureHeader =
    """module Test exposing (..)

import Basics exposing (..)
import List


type Dec a
    = Dec a


type Handler msg
    = Normal (Dec msg)


type Tagger
    = Tagger


type EventHandler
    = EventHandler


type Msg
    = Click
    | Wrap Msg


expect : msg -> Handler msg -> Bool
expect _ _ =
    True
"""


{-| `Inert`'s `taggerFunction`, whose body applies the kernel to its one argument,
and `taggedEventDecoder`, which uses it in both of its tagger cases.
-}
fixture : String
fixture =
    fixtureHeader ++ """

taggerFunction : Tagger -> (a -> msg)
taggerFunction tagger =
    Elm.Kernel.HtmlAsJson.taggerFunction tagger


eventDecoder : EventHandler -> Handler msg
eventDecoder eventHandler =
    Elm.Kernel.HtmlAsJson.eventHandler eventHandler


mapHandler : (a -> b) -> Handler a -> Handler b
mapHandler f handler =
    case handler of
        Normal (Dec x) ->
            Normal (Dec (f x))


taggedEventDecoder : List Tagger -> EventHandler -> Handler msg
taggedEventDecoder taggers eventHandler =
    case taggers of
        [] ->
            eventDecoder eventHandler

        [ tagger ] ->
            mapHandler (taggerFunction tagger) (eventDecoder eventHandler)

        tagger :: rest ->
            mapHandler (taggerFunction tagger) (taggedEventDecoder rest eventHandler)


testValue : ( Bool, Bool )
testValue =
    ( expect 42 (taggedEventDecoder [ Tagger ] EventHandler)
    , expect Click (taggedEventDecoder [ Tagger, Tagger ] EventHandler)
    )
"""


{-| The kernel passed to `List.map` as a function value, at a type with type
variables. No argument is there to stand for the result, so it is eta-expanded like
another kernel, into a lambda around the call with both arguments.
-}
valueUseFixture : String
valueUseFixture =
    fixtureHeader ++ """

taggers : List Tagger -> List (a -> msg)
taggers ts =
    List.map Elm.Kernel.HtmlAsJson.taggerFunction ts


testValue : Int
testValue =
    List.length (taggers [ Tagger ])
"""


{-| The kernel called with a tagger and a message. Here the kernel has work to do: it
applies the tagger to the message.
-}
saturatedFixture : String
saturatedFixture =
    fixtureHeader ++ """

apply : Tagger -> msg -> msg
apply tagger m =
    Elm.Kernel.HtmlAsJson.taggerFunction tagger m


testValue : Bool
testValue =
    expect (apply Tagger Click) (Normal (Dec Click))
"""
