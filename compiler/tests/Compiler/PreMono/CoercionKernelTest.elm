module Compiler.PreMono.CoercionKernelTest exposing (suite)

{-| Tests for coercion kernels (plans/eco-0.3.0-elm-exp-issue-fixes.md F5,
option (c) of D2; MONO\_037's exception): a kernel whose first argument already
is the Elm closure it stands for, `HtmlAsJson.taggerFunction : Tagger -> a ->
msg`, applied to that one argument, is not eta-expanded by
`Compiler.PreMono.TypedKernelValues`, and code generation lowers the call to the
argument itself. A saturated call stays a call of the two-argument kernel.

The fixture is `Test.Html.Internal.Inert`'s event decoding from
elm-explorations/test, cut down as in
`Compiler.Monomorphize.KernelFreeTypeVariableTest`, used at an unresolved number
message (`Int` after `Prune`) and at a custom type.

Before the fix the one-argument call became the lambda
`\_kv -> taggerFunction tagger _kv` (one partial rewritten), whose parameter is
`taggedEventDecoder`'s erased or wrongly static `a`, and the generated code
called `Elm_Kernel_HtmlAsJson_taggerFunction` with the message boxed.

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


{-| The production configuration (without the representation passes, as the
other fixture tests run it) under `engine`.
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


onFixture : String -> (Src.Module -> Result String a) -> Result String a
onFixture source run =
    case Parse.fromByteString (Parse.Package Pkg.core) source of
        Ok m ->
            run m

        Err _ ->
            Err "fixture failed to parse"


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


kernelSymbol : String
kernelSymbol =
    "Elm_Kernel_HtmlAsJson_taggerFunction"


{-| Every mention of the kernel's symbol in the MLIR (a declaration, a call, a
closure over it).
-}
expectKernelSymbolCount : Int -> Result String { a | mlirOutput : String } -> Expectation
expectKernelSymbolCount expected result =
    case result of
        Err msg ->
            Expect.fail ("Compilation failed: " ++ msg)

        Ok { mlirOutput } ->
            List.length (String.indexes kernelSymbol mlirOutput)
                |> Expect.equal expected


{-| The kernel is called with two operands and never made a closure.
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


{-| Inert's `taggerFunction`, whose body applies the kernel to its one argument,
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


{-| The kernel used as a function value, not applied, at a type with type
variables: an ordinary eta-expanded lambda around the saturated call.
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


{-| The kernel applied to the tagger and a message: the kernel applies the
tagger.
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
