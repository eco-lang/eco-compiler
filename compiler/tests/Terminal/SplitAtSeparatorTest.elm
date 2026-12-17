module Terminal.SplitAtSeparatorTest exposing (suite)

{-| Checks how a command line is split at its first `--`
(plans/eco-run-jit-09-cli.md): `Terminal.Terminal.splitAtSeparator`, which
`eco run` uses to keep the program's arguments apart from its own, and
`Terminal.Terminal.wantsHelp`, which decides whether a command's help is shown.
Without these tests a program argument such as `--optimize` or `--help` after
`--` could again be taken for eco's own, with nothing else failing.

There is no fixture: each test splits a literal list of arguments.

What the tests establish:

  - Without a `--` everything is before it and nothing after.
  - The first `--` splits, and is in neither part.
  - A later `--`, flags and empty strings after the first `--` are kept as
    they are.
  - A bare `--` gives two empty parts.
  - `--help` asks for help only before the first `--`.

-}

import Expect
import Terminal.Terminal as Terminal
import Test exposing (Test, describe, test)


{-| The split and help tests.
-}
suite : Test
suite =
    describe "splitting a command line at --"
        [ describe "splitAtSeparator"
            [ test "split: none, no arguments" <|
                \_ -> Terminal.splitAtSeparator [] |> Expect.equal ( [], [] )
            , test "split: none, one argument" <|
                \_ -> Terminal.splitAtSeparator [ "a" ] |> Expect.equal ( [ "a" ], [] )
            , test "split: at the first --" <|
                \_ -> Terminal.splitAtSeparator [ "a", "--", "b" ] |> Expect.equal ( [ "a" ], [ "b" ] )
            , test "split: a later -- and an empty string are kept" <|
                \_ ->
                    Terminal.splitAtSeparator [ "a", "--", "--", "-x", "" ]
                        |> Expect.equal ( [ "a" ], [ "--", "-x", "" ] )
            , test "split: a bare --" <|
                \_ -> Terminal.splitAtSeparator [ "--" ] |> Expect.equal ( [], [] )
            ]
        , describe "wantsHelp"
            [ test "help before --" <|
                \_ -> Terminal.wantsHelp [ "Main.elm", "--help" ] |> Expect.equal True
            , test "help after --" <|
                \_ -> Terminal.wantsHelp [ "Main.elm", "--", "--help" ] |> Expect.equal False
            ]
        ]
