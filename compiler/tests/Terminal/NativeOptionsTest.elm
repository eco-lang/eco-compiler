module Terminal.NativeOptionsTest exposing (suite)

import Compiler.Config as Config
import Expect
import Json.Decode as Decode
import Terminal.Main as Main
import Terminal.Make as Make
import Terminal.Terminal as Terminal
import Test exposing (Test, describe, test)


suite : Test
suite =
    describe "Native options boundary"
        [ test "run separates guest arguments before compiler flag expansion" <|
            \_ ->
                Main.splitGuestArgs [ "Main.elm", "-O2", "--", "-O3", "--optimize", "", "--", "space and quote \"" ]
                    |> Expect.equal ( [ "Main.elm", "-O2" ], [ "-O3", "--optimize", "", "--", "space and quote \"" ] )
        , test "guest help does not participate in compiler help detection" <|
            \_ ->
                Terminal.compilerArgsBeforeSeparator [ "Main.elm", "--", "--help" ]
                    |> List.member "--help"
                    |> Expect.equal False
        , test "compiler help before the separator is still recognized" <|
            \_ ->
                Terminal.compilerArgsBeforeSeparator [ "Main.elm", "--help", "--", "--guest" ]
                    |> List.member "--help"
                    |> Expect.equal True
        , test "run without a separator has no guest arguments" <|
            \_ ->
                Main.splitGuestArgs [ "Main.elm", "--optimize" ]
                    |> Expect.equal ( [ "Main.elm", "--optimize" ], [] )
        , test "the first separator can start an empty guest argument list" <|
            \_ ->
                Main.splitGuestArgs [ "Main.elm", "--" ]
                    |> Expect.equal ( [ "Main.elm" ], [] )
        , test "auto chooses O0 for dev and debug, O2 for optimized" <|
            \_ ->
                List.map (\mode -> (Make.nativeSettings mode Config.defaultNative).optLevel) [ Make.Dev, Make.Debug, Make.Prod ]
                    |> Expect.equal [ 0, 0, 2 ]
        , test "explicit O3 overrides dev and debug defaults" <|
            \_ ->
                List.map (\mode -> (Make.nativeSettings mode { native | optLevel = 3 }).optLevel) [ Make.Dev, Make.Debug, Make.Prod ]
                    |> Expect.equal [ 3, 3, 3 ]
        , test "no-cache disables native object and manifest reuse without changing MLIR identity" <|
            \_ ->
                let
                    disabled =
                        Make.nativeCachePolicy True Config.defaultNative
                in
                ( disabled.cacheEnabled, Config.hash { default | native = disabled } )
                    |> Expect.equal ( False, Config.hash default )
        , test "normal builds preserve explicit native cache policy" <|
            \_ ->
                Make.nativeCachePolicy False { native | cacheEnabled = False }
                    |> Expect.equal { native | cacheEnabled = False }
        , test "configured transport forwards escaped guest arguments losslessly" <|
            \_ ->
                let
                    args =
                        [ "", "--flag", "a b", "quote\"", "slash\\", "\n", "\t", "é" ]
                in
                Make.nativeOptionsJson Make.Dev Config.defaultNative args
                    |> Decode.decodeString (Decode.field "guestArgs" (Decode.list Decode.string))
                    |> Expect.equal (Ok args)
        , test "configured transport preserves non-default semantic and storage values" <|
            \_ ->
                Make.nativeOptionsJson Make.Prod { native | cacheEnabled = False, cacheMaxBytes = 123, cacheDirectory = "cache", splitMinFunctions = 7, splitKeepLeafCapCopies = False, splitImportLeafMaxOps = 8, splitSoloInlineThreshold = 9, splitLpt = True, darwinUseClang = True } []
                    |> Decode.decodeString
                        (Decode.map3 (\storage splits linking -> ( storage, splits, linking ))
                            (Decode.map3 (\enabled directory maxBytes -> ( enabled, directory, maxBytes ))
                                (Decode.field "cacheEnabled" Decode.bool)
                                (Decode.field "cacheDirectory" Decode.string)
                                (Decode.field "cacheMaxBytes" Decode.int)
                            )
                            (Decode.map5
                                (\minFunctions lpt copies imports solo ->
                                    [ minFunctions
                                    , if lpt then
                                        1

                                      else
                                        0
                                    , if copies then
                                        1

                                      else
                                        0
                                    , imports
                                    , solo
                                    ]
                                )
                                (Decode.field "splitMinFunctions" Decode.int)
                                (Decode.field "splitLpt" Decode.bool)
                                (Decode.field "splitKeepLeafCapCopies" Decode.bool)
                                (Decode.field "splitImportLeafMaxOps" Decode.int)
                                (Decode.field "splitSoloInlineThreshold" Decode.int)
                            )
                            (Decode.field "darwinUseClang" Decode.bool)
                        )
                    |> Expect.equal (Ok ( ( False, "cache", 123 ), [ 7, 1, 0, 8, 9 ], True ))
        , test "configured transport includes every native setting" <|
            \_ ->
                Make.nativeOptionsJson Make.Prod { native | cacheEnabled = False, cacheMaxBytes = 123, cacheDirectory = "cache", splitMinFunctions = 7, splitKeepLeafCapCopies = False, splitImportLeafMaxOps = 8, splitSoloInlineThreshold = 9, splitLpt = True, darwinUseClang = True } []
                    |> Decode.decodeString (Decode.keyValuePairs Decode.value)
                    |> Result.map (List.map Tuple.first >> List.sort)
                    |> Expect.equal (Ok (List.sort [ "optLevel", "splitCodegen", "parallelOpt", "cacheEnabled", "cacheMaxBytes", "cacheDirectory", "splitMinFunctions", "splitKeepLeafCapCopies", "splitImportLeafMaxOps", "splitSoloInlineThreshold", "splitLpt", "darwinUseClang", "guestArgs", "version" ]))
        ]


native : Config.NativeConfig
native =
    Config.defaultNative


default : Config.EcoConfig
default =
    Config.default
