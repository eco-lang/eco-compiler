module Utils.MainTest exposing (suite)

{-| Tests of two helpers in `Utils.Main`. Without them an application's data could go to the wrong
directory, or duplicates stop being detected, unnoticed.

`appDataDirFor` decides where an application's data goes on each platform: `~/.name` on Linux,
Application Support on macOS, and on Windows `APPDATA` or, when that is empty, the home directory.
When it needs a home directory and there is none (`""` or `"."`), it gives `FileNotFound ""`.

`dictFromListWith` must insert a key it has not met. If it only updated keys already present, it
would always return an empty `Dict`, and its callers (`Builder.Build.checkUniqueRoots`,
`Builder.Build.checkRoots` and `Builder.Elm.Outline.detectDuplicates`) would never detect a
duplicate.

Among what is not tested: that XDG variables have no effect, since no test sets one, and the order
in which `dictFromListWith` combines values.

-}

import Dict
import Expect
import System
import System.IOError as IOErr
import Test exposing (Test)
import Utils.Main as Utils


{-| Two tests of `dictFromListWith` and five of `appDataDirFor`.
-}
suite : Test
suite =
    Test.describe "Utils.Main"
        [ Test.test "dictFromListWith keeps every key" <|
            \_ ->
                Utils.dictFromListWith (++) [ ( "a", [ 1 ] ), ( "b", [ 2 ] ) ]
                    |> Dict.toList
                    |> Expect.equal [ ( "a", [ 1 ] ), ( "b", [ 2 ] ) ]
        , Test.test "dictFromListWith combines the values of a repeated key" <|
            \_ ->
                Utils.dictFromListWith (++) [ ( "a", [ 1 ] ), ( "a", [ 2 ] ) ]
                    |> Dict.get "a"
                    |> Maybe.map List.length
                    |> Expect.equal (Just 2)
                , Test.test "appDataDirFor on Linux is ~/.name" <|
            \_ ->
                Utils.appDataDirFor System.Linux Dict.empty "/home/u" "eco"
                    |> Expect.equal (Ok "/home/u/.eco")
        , Test.test "appDataDirFor on macOS is under Application Support" <|
            \_ ->
                Utils.appDataDirFor System.Darwin Dict.empty "/Users/u" "eco"
                    |> Expect.equal (Ok "/Users/u/Library/Application Support/eco")
        , Test.test "appDataDirFor on Windows is under APPDATA, with forward slashes" <|
            \_ ->
                Utils.appDataDirFor System.Win32 (Dict.fromList [ ( "APPDATA", "C:\\Users\\u\\AppData\\Roaming" ) ]) "C:/Users/u" "eco"
                    |> Expect.equal (Ok "C:/Users/u/AppData/Roaming/eco")
        , Test.test "appDataDirFor on Windows without APPDATA is under the home directory" <|
            \_ ->
                Utils.appDataDirFor System.Win32 (Dict.fromList [ ( "APPDATA", "" ) ]) "C:/Users/u" "eco"
                    |> Expect.equal (Ok "C:/Users/u/eco")
        , Test.test "appDataDirFor with no home directory fails as a missing file" <|
            \_ ->
                [ Utils.appDataDirFor System.Linux Dict.empty "" "eco"
                , Utils.appDataDirFor System.Darwin Dict.empty "." "eco"
                , Utils.appDataDirFor System.Win32 Dict.empty "" "eco"
                ]
                    |> Expect.equal (List.repeat 3 (Err (IOErr.FileNotFound "")))
        ]
