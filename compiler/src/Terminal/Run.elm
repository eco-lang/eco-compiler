module Terminal.Run exposing (flags, parse, errorNote)

{-| `eco run` compiles a program and runs it, so its command line holds arguments
for two programs, eco and the one that is run:

    eco run <elm-file> [flags] [-- <program arguments>]

This module tells them apart. The arguments are split at the first `--`
(`Terminal.Terminal.splitAtSeparator`). What follows it belongs to the program that
is run and is passed on unchanged, flags and later `--` included. What comes before
it is eco's: one `.elm` file and the flags `flags` describes, with `-O` as a short
form of `--opt-level`.

The result of `parse` is a `Terminal.Make.Flags` whose output is `Make.Run` with
the program's arguments. `Terminal.Make.run` builds the program and starts it with
another executable, eco-run.

The flags are some of `eco make`'s, and their values are read as `eco make` reads
them. Here `--no-cache`, like `--incremental=off`, also keeps eco-run from using its cache of compiled code,
and `--split-codegen` and `--parallel-opt` do not change how the program is run. A
flag of `eco make` that is not among them, such as `--output`, is reported as unknown.

A flag eco does not know, or a second file, may well be an argument meant for the
program and given without `--`. `errorNote` gives the note that says so.

@docs flags, parse, errorNote

-}

import System.IO exposing (FilePath)
import Terminal.Make as Make
import Terminal.Terminal as Terminal
import Terminal.Terminal.Chomp as Chomp
import Terminal.Terminal.Helpers as Terminal
import Terminal.Terminal.Internal as Internal


{-| The flags of `eco run`, as its help lists them and as `parse` checks for unknown
flags. A flag added here also needs a chomper in `parse`.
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
        |> Terminal.more (Terminal.onOff "no-cache" "Write no per-module caches (.eci/.eco/.ecot) or build state (d.dat), and keep no compiled-program cache for eco-run. The same as --incremental=off, and it wins over --incremental=on.")
        |> Make.addSettingFlags


{-| Parses the arguments that follow `eco run` into the `.elm` file and the flags of
the build, whose output is `Make.Run` with the arguments after the first `--`. The
other flags of `eco make` that `eco run` does not take are set as if they were not
given.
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


{-| Returns the notes to print after `err`. For an unknown flag, or for arguments
beyond the one file, there is one, which says that arguments for the program go
after `--`. For any other error there are none.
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


{-| Tells whether `argError` reports arguments left over after the file.
-}
isExtras : Internal.ArgError -> Bool
isExtras argError =
    case argError of
        Internal.ArgExtras _ ->
            True

        _ ->
            False
