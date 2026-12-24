module Terminal.TestDispatchTest exposing (suite)

{-| Checks how `eco` decides to hand its command line over to `eco-test`
(`Terminal.Test.decide`). Without these tests, `eco test --help` could show
eco's own help instead of eco-test's, an argument could be dropped or
reordered on the way, or another command could be handed over.

There is no fixture: the decision is pure, given the arguments and where
`eco-test` was found.

What the tests establish:

  - `test` followed by arguments, `--help` among them, hands over every
    argument after `test`, unchanged and in order.
  - `test` alone hands over no arguments.
  - `make` with a later `test`, a first argument of `--test`, and no argument at
    all are not the test command.
  - When `eco-test` was not found, `test` reports the places looked in.
  - `binaryName` adds `.exe` on Windows, and not on Linux or macOS.

Among what is not tested: `Terminal.Test.forward`, which looks for `eco-test`
and acts on the decision.

-}

import Expect
import System
import Terminal.Test as Test
import Test exposing (Test, describe, test)


{-| The tests of `decide` and `binaryName`.
-}
suite : Test
suite =
    describe "eco test dispatch"
        [ test "test --help is handed over unchanged" <|
            \_ ->
                Test.decide [ "test", "--help" ] (Test.Found "/opt/eco/bin/eco-test")
                    |> Expect.equal (Test.HandOver "/opt/eco/bin/eco-test" [ "--help" ])
        , test "every argument after test is handed over in order" <|
            \_ ->
                Test.decide [ "test", "--seed", "42", "tests/A.elm", "--report=json" ] (Test.Found "eco-test")
                    |> Expect.equal (Test.HandOver "eco-test" [ "--seed", "42", "tests/A.elm", "--report=json" ])
        , test "test alone hands over no arguments" <|
            \_ ->
                Test.decide [ "test" ] (Test.Found "eco-test")
                    |> Expect.equal (Test.HandOver "eco-test" [])
        , test "make is not handed over, even with a later test argument" <|
            \_ ->
                Test.decide [ "make", "test" ] (Test.Found "eco-test")
                    |> Expect.equal Test.NotTest
        , test "no argument is not the test command" <|
            \_ ->
                Test.decide [] (Test.Found "eco-test")
                    |> Expect.equal Test.NotTest
        , test "--test is not the test command" <|
            \_ ->
                Test.decide [ "--test" ] (Test.Found "eco-test")
                    |> Expect.equal Test.NotTest
        , test "a missing eco-test reports where it was looked for" <|
            \_ ->
                Test.decide [ "test", "--help" ] (Test.NotFound [ "/opt/eco/bin/eco-test" ])
                    |> Expect.equal (Test.Missing [ "/opt/eco/bin/eco-test" ])
        , test "binaryName adds .exe on Windows" <|
            \_ ->
                List.map Test.binaryName [ System.Win32, System.Linux, System.Darwin ]
                    |> Expect.equal [ "eco-test.exe", "eco-test", "eco-test" ]
        ]
