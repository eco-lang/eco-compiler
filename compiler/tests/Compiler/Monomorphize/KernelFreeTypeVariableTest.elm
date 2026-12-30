module Compiler.Monomorphize.KernelFreeTypeVariableTest exposing (suite)

{-| Tests that a type variable of a function which one use makes a `number` stays
free at the function's other uses. If it did not, a use with another type could get a
specialization with an `Int` parameter, and be passed a value that is not an `Int`.

The fixture is the event decoding of `Test.Html.Internal.Inert` in
elm-explorations/test, cut down.
`taggerFunction : Tagger -> (a -> msg)` calls a kernel, and nothing but the call site
fixes its `a`. `eventDecoder` calls a kernel too, and the message type of its result
is free. `taggedEventDecoder` maps each tagger over the decoder of the taggers after
it:

  - with one tagger left, it maps over `eventDecoder`, and nothing fixes the
    argument type of the tagger function, which is then _erased_, written `_` here;
  - with more, it maps over its own recursive call. A recursive call in the body of an
    annotated definition is not instantiated afresh, as in stock Elm, so it has the
    definition's own type, and the argument type is `msg`.

The program uses `taggedEventDecoder` once with the message `42`, a number that
becomes an `Int` only at the end of monomorphization, and once with a message of the
custom type `Msg`.

Each test compares the types of the specializations of `taggerFunction` and
`eventDecoder` with `expected`. The configurations are the solver engine, the
substitution engine, `EngineDiff`, which runs both and fails when
`Compiler.Monomorphize.Diff` finds a difference, and the solver engine with lambda-set
specialization (LSS) off.

The program `test/elm-explorations/src/TestHtmlEventMixedMsgTest.elm` runs the
library's own code with messages of both kinds.

-}

import Array
import Compiler.Config as Config
import Compiler.Elm.Package as Pkg
import Compiler.IR.Mono as Mono
import Compiler.Parse.Module as Parse
import Dict
import Expect exposing (Expectation)
import Hash
import Test exposing (Test)
import TestLogic.TestPipeline as Pipeline


{-| One test for each configuration that the module docstring lists.
-}
suite : Test
suite =
    Test.describe "a callee's type variable made a number at one call stays erased at another (F4)"
        [ Test.test "solver engine (default)" <| \_ -> expectSpecs Config.EngineSolver
        , Test.test "substitution engine" <| \_ -> expectSpecs Config.EngineSubst
        , Test.test "both engines agree (EngineDiff)" <| \_ -> expectSpecs Config.EngineDiff
        , Test.test "solver engine with LSS off" <| \_ -> expectSpecsWith lssOff
        ]


{-| The types of the specializations each probed global must have, written by `render`
and sorted.
-}
expected : Dict.Dict String (List String)
expected =
    Dict.fromList
        [ ( "eventDecoder"
          , [ "EventHandler -> Handler(Int)"
            , "EventHandler -> Handler(Msg)"
            , "EventHandler -> Handler(_)"
            ]
          )
        , ( "taggerFunction"
          , [ "Tagger -> (Int -> Int)"
            , "Tagger -> (Msg -> Msg)"
            , "Tagger -> (_ -> Int)"
            , "Tagger -> (_ -> Msg)"
            ]
          )
        ]


{-| Monomorphizes the fixture with the production configuration under `engine`
and compares the probed globals' specs with `expected`.
-}
expectSpecs : Config.MonoEngine -> Expectation
expectSpecs engine =
    let
        d =
            Pipeline.withoutReprPasses Pipeline.productionConfig

        mono =
            d.mono
    in
    expectSpecsWith { d | mono = { mono | engine = engine } }


{-| The production configuration, solver engine, lambda-set specialization off.
-}
lssOff : Config.EcoConfig
lssOff =
    let
        d =
            Pipeline.withoutReprPasses Pipeline.productionConfig

        mono =
            d.mono

        lss =
            mono.lss
    in
    { d | mono = { mono | engine = Config.EngineSolver, lss = { lss | enabled = False } } }


{-| Monomorphizes the fixture under `config` and compares the probed globals'
specs with `expected`.
-}
expectSpecsWith : Config.EcoConfig -> Expectation
expectSpecsWith config =
    case Parse.fromByteString (Parse.Package Pkg.core) source of
        Ok m ->
            case Pipeline.runToMonoWith config m of
                Ok artifacts ->
                    Expect.equal expected (liveSpecs artifacts.monoGraph)

                Err message ->
                    Expect.fail message

        Err _ ->
            Expect.fail "fixture failed to parse"


{-| Returns the types of the live specializations (those with a node) of each global
named in `expected`, written by `render` and sorted, without duplicates.
-}
liveSpecs : Mono.MonoGraph -> Dict.Dict String (List String)
liveSpecs (Mono.MonoGraph data) =
    Array.toIndexedList data.registry.reverseMapping
        |> List.foldl
            (\( specId, entry ) acc ->
                case ( entry, Array.get specId data.nodes ) of
                    ( Just ( Mono.Global _ name, monoType ), Just (Just _) ) ->
                        if Dict.member name expected then
                            Dict.update name (\old -> Just (render monoType :: Maybe.withDefault [] old)) acc

                        else
                            acc

                    _ ->
                        acc
            )
            Dict.empty
        |> Dict.map (\_ types -> dedupeSorted (List.sort types))


{-| Drops adjacent duplicates of a sorted list.
-}
dedupeSorted : List String -> List String
dedupeSorted items =
    case items of
        a :: b :: rest ->
            if a == b then
                dedupeSorted (b :: rest)

            else
                a :: dedupeSorted (b :: rest)

        _ ->
            items


{-| Renders a type: a custom type by its name (with its arguments in
parentheses), an erased type variable as `_`, a residual number variable as
`number`, and a function as `args -> result`, parenthesized where it is an
argument or result.
-}
render : Mono.MonoType -> String
render t =
    case t of
        Mono.MFunction _ args result ->
            String.join " -> " (List.map (renderNested << Hash.value) args ++ [ renderNested (Hash.value result) ])

        _ ->
            renderNested t


{-| Renders a type as `render` does, with a function type parenthesized.
-}
renderNested : Mono.MonoType -> String
renderNested t =
    case t of
        Mono.MInt ->
            "Int"

        Mono.MFloat ->
            "Float"

        Mono.MBool ->
            "Bool"

        Mono.MChar ->
            "Char"

        Mono.MString ->
            "String"

        Mono.MUnit ->
            "()"

        Mono.MList e ->
            "List(" ++ render (Hash.value e) ++ ")"

        Mono.MTuple _ ->
            "tuple"

        Mono.MRecord _ ->
            "record"

        Mono.MCustom _ name args ->
            if List.isEmpty args then
                name

            else
                name ++ "(" ++ String.join ", " (List.map (render << Hash.value) args) ++ ")"

        Mono.MFunction _ _ _ ->
            "(" ++ render t ++ ")"

        Mono.MVar _ Mono.CEcoValue ->
            "_"

        Mono.MVar _ Mono.CNumber ->
            "number"


{-| The fixture, a module of elm/core so that it may name kernels.
-}
source : String
source =
    """module Test exposing (..)

import Basics exposing (..)


type Dec a
    = Dec a


type Handler msg
    = Normal (Dec msg)


type Tagger
    = Tagger


type EventHandler
    = EventHandler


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


type Msg
    = Click
    | Wrap Msg


expect : msg -> Handler msg -> Bool
expect _ _ =
    True


testValue : ( Bool, Bool )
testValue =
    ( expect 42 (taggedEventDecoder [ Tagger ] EventHandler)
    , expect Click (taggedEventDecoder [ Tagger ] EventHandler)
    )
"""
