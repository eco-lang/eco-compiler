module TestLogic.Generate.CodeGen.LocalNumbersTest exposing (suite)

{-| Runs `TestLogic.Generate.CodeGen.LocalNumbers` over the SourceIR catalogue, and over programs for what the catalogue does
not reach:

  - "the captures of a local function": `go` takes two values from outside it.
  - "two names for one part of a loop's state": the counter of a decoder loop has two names, and only one is used.
  - "both names of a part of a loop's state in use": the counter and the list each have two names, and every place reads another.

One more program is for `LocalNumbers.expectSharedNamesInKey`: `testValue` and the encoder it calls both bind `n`.

-}

import Compiler.Config as Config
import Compiler.Elm.Package as Pkg
import Compiler.IR.Source as Src
import Compiler.Parse.Module as Parse
import Expect
import SourceIR.Suite.StandardTestSuites as StandardTestSuites
import Test exposing (Test)
import TestLogic.Generate.CodeGen.LocalNumbers as LocalNumbers
import TestLogic.TestPipeline as Pipeline


{-| The check over the catalogue and the programs.
-}
suite : Test
suite =
    Test.describe "The numbers in names of locals do not show in the code"
        [ StandardTestSuites.expectSuite (LocalNumbers.expectNumbersDoNotShow Pipeline.productionConfig) "the numbers of its locals do not show"
        , program "the captures of a local function" captures
        , program "two names for one part of a loop's state" aliasedState
        , program "both names of a part of a loop's state in use" aliasesInUse
        , parsed "names that a function shares with an encoder it calls" (LocalNumbers.expectSharedNamesInKey (withoutInlining Pipeline.productionConfig)) sharedName
        ]


program : String -> String -> Test
program label =
    parsed label (LocalNumbers.expectNumbersDoNotShow Pipeline.productionConfig)


{-| A test that the program meets the expectation.
-}
parsed : String -> (Src.Module -> Expect.Expectation) -> String -> Test
parsed label expectation source =
    Test.test label <|
        \_ ->
            case Parse.fromByteString (Parse.Package Pkg.core) (header ++ source) of
                Err _ ->
                    Expect.fail "the program does not parse"

                Ok srcModule ->
                    expectation srcModule


{-| The configuration with functions left as they are, so that a call of a small one stays a call.
-}
withoutInlining : Config.EcoConfig -> Config.EcoConfig
withoutInlining config =
    let
        inline =
            config.inline
    in
    { config | inline = { inline | preMono = False, postMono = False } }


header : String
header =
    """module Test exposing (..)

import Basics exposing (..)
import List exposing ((::))
import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Maybe exposing (Maybe(..))


"""


captures : String
captures =
    """down : Int -> List Int
down n =
    if n <= 0 then
        []

    else
        n :: down (n - 1)


testValue : Int -> List (List Int)
testValue n =
    let
        p =
            down n

        q =
            down (n * 7)

        r =
            down (n * 9)

        go k acc =
            if k <= 0 then
                acc

            else if k == 3 then
                go (k - 1) (q :: acc)

            else if k == 4 then
                go (k - 1) (r :: acc)

            else
                go (k - 1) (p :: acc)
    in
    go n (go (n + 1) [ p ])
"""


aliasedState : String
aliasedState =
    """step : ( Int, List Int ) -> D.Decoder (D.Step ( Int, List Int ) (List Int))
step state =
    let
        ( n, xs ) =
            state

        ( m, ys ) =
            state
    in
    if m <= 0 then
        D.succeed (D.Done xs)

    else
        D.map (\\x -> D.Loop ( n - 1, x :: xs )) D.unsignedInt8


testValue : Int -> Bytes -> Maybe (List Int)
testValue count bytes =
    D.decode (D.loop ( count, [] ) step) bytes
"""


aliasesInUse : String
aliasesInUse =
    """step : ( Int, List Int ) -> D.Decoder (D.Step ( Int, List Int ) (List Int))
step state =
    let
        ( n, xs ) =
            state

        ( m, ys ) =
            state
    in
    if m <= 0 then
        D.succeed (D.Done ys)

    else
        D.map (\\x -> D.Loop ( n - 1, x :: xs )) D.unsignedInt8


testValue : Int -> Bytes -> Maybe (List Int)
testValue count bytes =
    D.decode (D.loop ( count, [] ) step) bytes
"""


sharedName : String
sharedName =
    """item : Int -> E.Encoder
item k =
    let
        n =
            k * 3 + 1
    in
    E.sequence [ E.unsignedInt8 n, E.unsignedInt8 (n * n) ]


testValue : Int -> Bytes
testValue m =
    let
        n =
            m * 7 + 2
    in
    E.encode (E.sequence [ E.unsignedInt8 n, item (n * n), E.unsignedInt8 (n + 1) ])
"""
