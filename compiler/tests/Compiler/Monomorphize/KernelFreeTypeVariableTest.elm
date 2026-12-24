module Compiler.Monomorphize.KernelFreeTypeVariableTest exposing (suite)

{-| Tests that a type variable a call instantiates at a `number` in one
specialization is not made a `number` in the others
(plans/eco-0.3.0-elm-exp-issue-fixes.md F4).

The fixture is `Test.Html.Internal.Inert`'s event decoding from
elm-explorations/test, cut down: `taggerFunction : Tagger -> (a -> msg)` is a
kernel whose `a` nothing but the call site fixes, `eventDecoder` a kernel whose
result's message type is free, and `taggedEventDecoder` maps each tagger over
the decoder of the taggers after it. In its one-tagger case the type of the
`taggerFunction` call's argument is free (erased, MONO\_003, MONO\_021); in the
case with more taggers the recursive call, at the definition's own type (a
recursive call in an annotated definition's own body is not instantiated
afresh, as in stock Elm), makes it `msg`. The program uses `taggedEventDecoder`
once with a message that is an unresolved number (`expect 42`, `Int` only after
`Prune`, MONO\_028) and once with a custom type.

So the program needs, for `taggerFunction`, the specs `(erased -> Int)` and
`(Int -> Int)` from the number use, `(erased -> Msg)` and `(Msg -> Msg)` from
the other, and for `eventDecoder` `Handler Int`, `Handler Msg` and one with an
erased message.

Before the fix the solver engine gave `taggerFunction` the specs `(Int -> Int)`
(both cases of the number use) and `(Int -> Msg)`, and `eventDecoder` no erased
spec: the number use's item instantiated the two callees' schemes, its store
made their type variables `number`, and those callee annotation variables were
recorded as `number` for the whole run (a harvest since removed: MONO\_028), so
every later read of them as an erased variable gave `number`, closed to `Int`.
In the program `test/elm-explorations/src/TestHtmlEventMixedMsgTest.elm` the
custom-message site then received a tagger lambda with an `Int` parameter.

Each engine is checked, and `EngineDiff`, which runs both and fails unless
their graphs agree.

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


suite : Test
suite =
    Test.describe "a callee's type variable made a number at one call stays erased at another (F4)"
        [ Test.test "solver engine (default)" <| \_ -> expectSpecs Config.EngineSolver
        , Test.test "substitution engine" <| \_ -> expectSpecs Config.EngineSubst
        , Test.test "both engines agree (EngineDiff)" <| \_ -> expectSpecs Config.EngineDiff
        , Test.test "solver engine with LSS off" <| \_ -> expectSpecsWith lssOff
        ]


{-| The specs each probed global must have, rendered by `render`, sorted.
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


{-| The types of the live specs (those with a node) of each global named in
`expected`, rendered and sorted, without duplicates.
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


{-| `render`, with a function type parenthesized.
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
