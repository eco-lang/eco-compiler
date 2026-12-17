module Terminal.Run exposing (flags, parse, errorNote)

{-| The command line of `eco run` (plans/eco-run-jit-09-cli.md):

    eco run <elm-file> [flags] [-- <program arguments>]

The arguments are split at the first `--` (`Terminal.Terminal.splitAtSeparator`).
Everything after it belongs to the program that is run, untouched, flags and
later `--` included. The part before it has its short flags expanded (`-O2`)
and is chomped as `eco make`'s command line is: exactly one `.elm` file and
the flags below. The result is `Terminal.Make.Flags` with the output
`Make.Run <program arguments>`, which `Terminal.Make.run` builds and hands to
eco-run.

The flags are `make`'s `--debug`, `--optimize`, `--builddir`,
`--local-package`, `--config`, `--stats`, `--no-cache` and the setting flags
(`Make.addSettingFlags`, with `-O`). `--no-cache` also keeps eco-run from using
its compiled-program cache. `make`'s `--output`, `--report`, `--docs`,
`--sourcemaps`, `--Xpackage-errors`, `--kernel-package`, `--text-mlir` and
`--refresh-registry` are not accepted, so they are reported as unknown flags.
`--split-codegen` and `--parallel-opt` are accepted and validated as for
`make`, and have no effect: eco-run lowers each function on first use.

A flag eco does not know, or a second file, is most likely an argument meant
for the program and given without `--`; `errorNote` gives the note that says
so.

@docs flags, parse, errorNote

-}

import System.IO exposing (FilePath)
import Terminal.Make as Make
import Terminal.Terminal as Terminal
import Terminal.Terminal.Chomp as Chomp
import Terminal.Terminal.Helpers as Terminal
import Terminal.Terminal.Internal as Internal


{-| The flags of `eco run`, as its help lists them and as unknown flags are
checked against.
-}
flags : Internal.Flags
flags =
    Terminal.flags
        |> Terminal.more (Terminal.onOff "debug" "With --optimize, allow uses of `Debug` in the program.")
        |> Terminal.more (Terminal.onOff "optimize" "Build in optimized mode instead of dev mode: slower to compile, faster to run. Refuses uses of `Debug` unless --debug is also given.")
        |> Terminal.more (Terminal.flag "builddir" Make.buildDir "Specify a subdirectory under eco-stuff/<version>/ for build artifacts. Dev-mode builds keep theirs in its dev/ folder, so the name dev is reserved.")
        |> Terminal.more (Terminal.flag "local-package" Make.localPackage "Resolve a package dependency from a local filesystem path (e.g. eco/kernel=../eco-kernel). May be given more than once.")
        |> Terminal.more (Terminal.flag "config" Make.configFlag "Path to an eco-config.json with tunable compiler settings (default: eco-config.json beside elm.json).")
        |> Terminal.more (Terminal.onOff "stats" "Print front-end timing stats to stderr before the program starts.")
        |> Terminal.more (Terminal.onOff "no-cache" "Write no per-module caches (.eci/.eco/.ecot) or build state (d.dat), and keep no compiled-program cache for eco-run.")
        |> Make.addSettingFlags


{-| Parses the arguments of `eco run` (those after `run`): the `.elm` file and
the flags of `eco make` that `eco run` takes, with the output `Make.Run` holding
the arguments after the first `--`.
-}
parse : List String -> Result Internal.Error ( FilePath, Make.Flags )
parse chunks =
    let
        ( compilerArgs, guestArgs ) =
            Terminal.splitAtSeparator chunks

        expanded : List String
        expanded =
            Chomp.expandShortFlags Make.shortFlags compilerArgs
    in
    Chomp.chomp Nothing
        expanded
        [ Chomp.chompExactly (Chomp.chompArg (List.length expanded) Terminal.elmFile Terminal.parseElmFile)
        ]
        (Chomp.pure
            (\debug_ optimize_ buildDir_ localPackage_ configPath_ stats_ noCache_ settings_ ->
                Make.Flags
                    { debug = debug_
                    , optimize = optimize_
                    , withSourceMaps = False
                    , output = Just (Make.Run guestArgs)
                    , report = Nothing
                    , docs = Nothing
                    , exposedTypes = Nothing
                    , showPackageErrors = False
                    , buildDir = buildDir_
                    , kernelPackage = Nothing
                    , localPackage = localPackage_
                    , textMlir = False
                    , refreshRegistry = False
                    , configPath = configPath_
                    , stats = stats_
                    , noCache = noCache_
                    , settings = settings_
                    }
            )
            |> Chomp.apply (Chomp.chompOnOffFlag "debug")
            |> Chomp.apply (Chomp.chompOnOffFlag "optimize")
            |> Chomp.apply (Chomp.chompNormalFlag "builddir" Make.buildDir Make.parseBuildDir)
            |> Chomp.apply (Chomp.chompRepeatableFlag "local-package" Make.localPackage Make.parseLocalPackage)
            |> Chomp.apply (Chomp.chompNormalFlag "config" Make.configFlag Make.parseConfig)
            |> Chomp.apply (Chomp.chompOnOffFlag "stats")
            |> Chomp.apply (Chomp.chompOnOffFlag "no-cache")
            |> Chomp.apply Make.settingsChomper
            |> Chomp.andThen (\value -> Chomp.checkForUnknownFlags flags |> Chomp.map (\_ -> value))
        )
        |> Tuple.second


{-| The notes to print after `err`: for an unknown flag, or for arguments
beyond the one file, a note that arguments for the program go after `--`;
none otherwise.
-}
errorNote : Internal.Error -> List String
errorNote err =
    let
        note : List String
        note =
            [ "Arguments for the program go after --, for example: eco run src/Main.elm -- --verbose input.txt" ]
    in
    case err of
        Internal.BadFlag (Internal.FlagUnknown _ _) ->
            note

        Internal.BadArgs argErrors ->
            if List.any isExtras argErrors then
                note

            else
                []

        Internal.BadFlag _ ->
            []


{-| Whether an argument error is arguments left over after the file.
-}
isExtras : Internal.ArgError -> Bool
isExtras argError =
    case argError of
        Internal.ArgExtras _ ->
            True

        _ ->
            False
