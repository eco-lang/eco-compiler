module Compiler.ConfigJvmProfileTest exposing (suite)

{-| Checks the JVM profile embedded in the compiler (`Compiler.Config.jvmProfile`
and `forJvm`, E11, plans/jvm-phase2-08-driver.md) against
`test/jvm/eco-jvm-profile.json`, the file the JVM test corpus is compiled with
(JVM_PROFILE_001). A `.jar` build and a corpus build must compile under the
same settings.

Elm tests cannot read files, so `profileJson` below is a copy of that file,
and `test/scripts/jar-output.test.js` checks that the copy and the file are
the same JSON. Its two marker lines must stay as they are.

What the tests establish:

  - The file decodes to `forJvm Config.default`, so the two give one
    configuration, and so one `Config.hash`.
  - Every profile setting is in the file with its forced value, and the file
    sets no other key (it has exactly as many Bool values as the profile has
    settings).
  - `forJvm` overrides a configuration that sets the keys the other way, and
    leaves every other setting alone.
  - `forJvm` changes the default's hash: jar and native builds never share
    artifacts.

-}

import Compiler.Config as Config
import Compiler.Json.Decode as D
import Expect
import Test exposing (Test, describe, test)


{-| A copy of test/jvm/eco-jvm-profile.json.
-}
profileJson : String
profileJson =
    -- BEGIN test/jvm/eco-jvm-profile.json
    """
{
  "repr": {
    "eraseWrappers": false,
    "eraseUnboxed": false,
    "nullableMaybe": false,
    "nullableUser": false,
    "taggedUnions": false,
    "sretCtors": false
  },
  "aggPromote": false,
  "sretResults": false,
  "sretFresh": false,
  "sretTailFuncs": false,
  "psplitParams": false,
  "hashIntrinsic": true,
  "hashedSpine": true,
  "list": {
    "chunks": true
  },
  "bytesFusion": {
    "enabled": false,
    "decode": false
  },
  "kernelGcLeaf": false,
  "arrayTemplates": true,
  "spanIntrinsics": false,
  "stringTemplates": true,
  "valueEqTypes": true,
  "projectionLayouts": true
}
"""



-- END test/jvm/eco-jvm-profile.json


{-| The decoder for the Bool at a dotted key, `Nothing` when absent.
-}
probe : List String -> D.Decoder () (Maybe Bool)
probe names =
    case names of
        [] ->
            D.map Just D.bool

        name :: rest ->
            D.optionalField name (probe rest) Nothing


{-| The number of `true` and `false` values in a JSON text.
-}
boolCount : String -> Int
boolCount text =
    List.length (String.indexes "true" text) + List.length (String.indexes "false" text)


{-| The profile tests.
-}
suite : Test
suite =
    describe "Compiler.Config.jvmProfile"
        [ test "the profile file decodes to forJvm default" <|
            \_ ->
                D.fromByteString Config.decoder profileJson
                    |> Result.map (\cfg -> cfg == Config.forJvm Config.default)
                    |> Expect.equal (Ok True)
        , test "the profile file and forJvm default have one hash" <|
            \_ ->
                D.fromByteString Config.decoder profileJson
                    |> Result.map Config.hash
                    |> Expect.equal (Ok (Config.hash (Config.forJvm Config.default)))
        , describe "every profile setting is in the file with its value"
            (List.map
                (\s ->
                    test s.key <|
                        \_ ->
                            D.fromByteString (probe (String.split "." s.key)) profileJson
                                |> Result.toMaybe
                                |> Expect.equal (Just (Just s.value))
                )
                Config.jvmProfile
            )
        , test "the file sets no other key" <|
            \_ ->
                boolCount profileJson |> Expect.equal (List.length Config.jvmProfile)
        , test "forJvm overrides the other value and keeps the rest" <|
            \_ ->
                let
                    flipped =
                        List.foldl (\s c -> s.set (not s.value) c) { default | constThunks = 1 } Config.jvmProfile

                    forced =
                        Config.forJvm flipped
                in
                ( List.all (\s -> s.get forced == s.value) Config.jvmProfile, forced.constThunks )
                    |> Expect.equal ( True, 1 )
        , test "forJvm changes the default's hash" <|
            \_ ->
                Config.hash (Config.forJvm Config.default)
                    |> Expect.notEqual (Config.hash Config.default)
        ]


{-| `Config.default`, named for record update syntax.
-}
default : Config.EcoConfig
default =
    Config.default
