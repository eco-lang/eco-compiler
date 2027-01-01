module Compiler.Pipeline.KeptOutputTest exposing (suite)

{-| A build that takes the kept output of another program for its own gives a wrong
program without a word. These tests check the parts of `Compiler.Pipeline.KeptOutput` that
decide it: the bytes of the entry, its keys, and the settings with which no build ends
early. Whole builds are checked by `test/scripts/check-end-early.py`.

What the tests establish:

  - "entry: round trip": an entry comes back as it was, and `withInputs` changes its inputs only.
  - "entry: no output": an entry with an empty output is no entry.
  - "entry: cut short", "entry: longer" and "entry: another version": such bytes are no entry.
  - "settings hash": each part of `Program`, and each setting that is in the key, changes the hash.
  - "inputs hash": the settings, the packages, the name and the artefact of each module change
    the hash.
  - "refusal": the default settings with `incremental` on may end early, in both modes, and no
    settings of a list of those that check or report something may.

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Compiler.Config as Config
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Pipeline.KeptOutput as KeptOutput
import Dict
import Expect
import Set
import Test exposing (Test, describe, test)


{-| The tests listed in the module docstring.
-}
suite : Test
suite =
    describe "Compiler.Pipeline.KeptOutput"
        [ test "entry: round trip" <|
            \_ ->
                [ entry, KeptOutput.withInputs (String.repeat 32 "e") entry ]
                    |> List.map (\e -> Maybe.map shown (KeptOutput.decode (KeptOutput.encode e)) == Just (shown e))
                    |> (::) (shown (KeptOutput.withInputs "e" entry) == ( [ "e", entry.hashes.settings, entry.hashes.state, entry.hashes.program ], ints entry.output ))
                    |> Expect.equal [ True, True, True ]
        , test "entry: no output" <|
            \_ ->
                KeptOutput.decode (KeptOutput.encode { entry | output = BE.encode (BE.sequence []) })
                    |> Maybe.map shown
                    |> Expect.equal Nothing
        , test "entry: cut short" <|
            \_ ->
                List.range 0 (Bytes.width encoded - 1)
                    |> List.filter (\n -> KeptOutput.decode (take n encoded) /= Nothing)
                    |> Expect.equal []
        , test "entry: longer" <|
            \_ ->
                KeptOutput.decode (BE.encode (BE.sequence [ BE.bytes encoded, BE.unsignedInt8 0 ]))
                    |> Maybe.map shown
                    |> Expect.equal Nothing
        , test "entry: another version" <|
            \_ ->
                KeptOutput.decode (BE.encode (BE.sequence [ BE.unsignedInt8 255, BE.bytes (dropFirst encoded) ]))
                    |> Maybe.map shown
                    |> Expect.equal Nothing
        , test "settings hash" <|
            \_ ->
                let
                    config : Config.EcoConfig
                    config =
                        program.config

                    mono : Config.MonoConfig
                    mono =
                        config.mono
                in
                distinct
                    (List.map KeptOutput.settingsHash
                        [ program
                        , { program | debugAllowed = True }
                        , { program | entryHome = ModuleName.Canonical ( "author", "project" ) "Other" }
                        , { program | entryHome = ModuleName.Canonical ( "author", "other" ) "Main" }
                        , { program | roots = [ "Main" ] }
                        , { program | roots = [ "Other", "Main" ] }
                        , { program | roots = [ "Main", "Other", "Third" ] }
                        , { program | config = { config | constThunks = 0 } }
                        , { program | config = { config | mono = { mono | limits = { specTypeNodes = 1, specBreadth = 2 } } } }
                        , { program | config = { config | mono = { mono | limits = { specTypeNodes = 2, specBreadth = 1 } } } }
                        ]
                    )
        , test "inputs hash" <|
            \_ ->
                distinct
                    [ KeptOutput.inputsHash "s" "p" (Dict.fromList [ ( "A", "1" ), ( "B", "2" ) ])
                    , KeptOutput.inputsHash "t" "p" (Dict.fromList [ ( "A", "1" ), ( "B", "2" ) ])
                    , KeptOutput.inputsHash "s" "q" (Dict.fromList [ ( "A", "1" ), ( "B", "2" ) ])
                    , KeptOutput.inputsHash "s" "p" (Dict.fromList [ ( "A", "2" ), ( "B", "1" ) ])
                    , KeptOutput.inputsHash "s" "p" (Dict.fromList [ ( "A", "1" ), ( "C", "2" ) ])
                    , KeptOutput.inputsHash "s" "p" (Dict.fromList [ ( "A", "1" ) ])
                    ]
        , test "refusal: the defaults" <|
            \_ ->
                [ on Config.default, on Config.devDefaults ]
                    |> List.map KeptOutput.refusal
                    -- The tests run on JavaScript, where no executable identifies the compiler, so that no cache is on.
                    |> Expect.equal [ Just "state-file-mode", Just "state-file-mode" ]
        , test "refusal: tests that change nothing of what is written" <|
            \_ ->
                let
                    base : Config.EcoConfig
                    base =
                        on Config.default

                    plain : Config.TestConfig
                    plain =
                        base.test
                in
                [ { base | test = { plain | closureRoom = 0 } }, { base | test = { plain | loopCheck = 1024 } } ]
                    |> List.map KeptOutput.refusal
                    |> Expect.equal [ KeptOutput.refusal base, KeptOutput.refusal base ]
        , test "refusal: checks and reports" <|
            \_ ->
                refusals |> List.map (\( _, config ) -> KeptOutput.refusal config) |> Expect.equal (List.map (\( word, _ ) -> Just word) refusals)
        ]


{-| Settings with which no build ends early, each with the word for it.
-}
refusals : List ( String, Config.EcoConfig )
refusals =
    let
        base : Config.EcoConfig
        base =
            on Config.default

        ( test_, names, mono ) =
            ( base.test, base.names, base.mono )

        ( lss, inline, borrow ) =
            ( mono.lss, base.inline, base.borrow )

        ( repr, gc ) =
            ( base.repr, base.gc )
    in
    [ ( "incremental-off", Config.default )
    , ( "end-early-off", { base | endEarly = False } )
    , ( "shuffle", { base | test = { test_ | shuffle = 1 } } )
    , ( "shuffle", { base | test = { test_ | shuffleSolver = True } } )
    , ( "test-setting", { base | test = { test_ | loopCheck = 1 } } )
    , ( "test-setting", { base | test = { test_ | inject = 1 } } )
    , ( "test-setting", { base | test = { test_ | stubCheck = True } } )
    , ( "report", { base | mono = { mono | validate = True } } )
    , ( "report", { base | mono = { mono | diffDump = True } } )
    , ( "report", { base | mono = { mono | lss = { lss | report = True } } } )
    , ( "report", { base | inline = { inline | report = True } } )
    , ( "report", { base | borrow = { borrow | validate = True } } )
    , ( "report", { base | repr = { repr | validate = True } } )
    , ( "report", { base | repr = { repr | census = Just "file" } } )
    , ( "report", { base | gc = { gc | report = True } } )
    , ( "report", { base | hashedCensus = True } )
    , ( "report", { base | constThunksReport = True } )
    , ( "report", { base | names = { names | dump = "file" } } )
    , ( "report", { base | names = { names | unitsDump = "file" } } )
    , ( "report", { base | names = { names | slicesDump = "file" } } )
    , ( "report", { base | names = { names | monoKeys = True } } )
    , ( "state-file-mode", { base | names = { names | specState = Config.CacheVerify } } )
    ]


on : Config.EcoConfig -> Config.EcoConfig
on config =
    { config | incremental = True }


program : KeptOutput.Program
program =
    { config = on Config.default
    , debugAllowed = False
    , entryHome = ModuleName.Canonical ( "author", "project" ) "Main"
    , roots = [ "Main", "Other" ]
    }


entry : KeptOutput.Entry
entry =
    { hashes =
        { inputs = String.repeat 32 "a"
        , settings = String.repeat 32 "b"
        , state = String.repeat 32 "c"
        , program = String.repeat 32 "d"
        }
    , output = BE.encode (BE.sequence (List.map BE.unsignedInt8 (List.range 0 40)))
    }


encoded : Bytes
encoded =
    KeptOutput.encode entry


{-| An entry with its output as a list, for comparing: `==` does not compare `Bytes`.
-}
shown : KeptOutput.Entry -> ( List String, List Int )
shown e =
    ( [ e.hashes.inputs, e.hashes.settings, e.hashes.state, e.hashes.program ], ints e.output )


distinct : List String -> Expect.Expectation
distinct hashes =
    Set.size (Set.fromList hashes)
        |> Expect.equal (List.length hashes)


take : Int -> Bytes -> Bytes
take n bytes =
    Maybe.withDefault bytes (BD.decode (BD.bytes n) bytes)


dropFirst : Bytes -> Bytes
dropFirst bytes =
    Maybe.withDefault bytes (BD.decode (BD.map2 (\_ rest -> rest) BD.unsignedInt8 (BD.bytes (Bytes.width bytes - 1))) bytes)


ints : Bytes -> List Int
ints bytes =
    let
        step : ( Int, List Int ) -> BD.Decoder (BD.Step ( Int, List Int ) (List Int))
        step ( n, acc ) =
            if n == 0 then
                BD.succeed (BD.Done (List.reverse acc))

            else
                BD.map (\b -> BD.Loop ( n - 1, b :: acc )) BD.unsignedInt8
    in
    Maybe.withDefault [] (BD.decode (BD.loop ( Bytes.width bytes, [] ) step) bytes)
