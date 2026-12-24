module Compiler.ConfigJvmProfileTest exposing (suite)

{-| Checks the JVM profile embedded in the compiler (`Compiler.Config.jvmProfile`
and `forJvm`) against `test/jvm/eco-jvm-profile.json`, the file the JVM test
corpus is compiled with. A `.jar` build and a corpus build must compile under
the same settings, or the corpus would test code that users do not get.

Elm tests cannot read files, so `profileJson` below is a copy of that file,
and `test/scripts/jar-output.test.js` checks that the copy and the file are
the same JSON. That script finds the copy by its marker line, so the line must
stay as it is.

What the tests establish:

  - The copy decodes to `forJvm Config.default`, and has the same
    `Config.hash`.
  - Every profile setting is in the copy with its forced value, and the copy
    has exactly as many Bool values as the profile has settings, so it sets no
    other Bool.
  - `forJvm` overrides a configuration that sets every profile key the other
    way, and leaves `constThunks`, which is not in the profile, alone.
  - `forJvm` changes the default's hash, so a jar build and a native build
    with the default settings have different cache keys.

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
    "enabled": true,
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


{-| Produces a decoder for the Bool at the path of object keys `names`, which
gives `Nothing` when a key on the way is absent.
-}
probe : List String -> D.Decoder () (Maybe Bool)
probe names =
    case names of
        [] ->
            D.map Just D.bool

        name :: rest ->
            D.optionalField name (probe rest) Nothing


{-| Returns how often `true` and `false` occur in `text`. For JSON whose strings
hold neither word, that is its number of Bool values.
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
