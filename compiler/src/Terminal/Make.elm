module Terminal.Make exposing
    ( run
    , Flags(..), FlagsData, Output(..), ReportType
    , output, reportType, docsFile, exposedTypesFile
    , parseOutput, parseReportType, parseDocsFile, parseExposedTypesFile
    , buildDir, parseBuildDir
    , configFlag, parseConfig
    , addSettingFlags, settingsChomper, shortFlags
    , kernelPackage, parseKernelPackage
    , localPackage, parseLocalPackage
    , DesiredMode(..), SettingsMode(..), getMode, optimizeAndDebugConflict, settingsMode, modeDefaults, startSettings, incrementalByDefault, modeBuildDir, runLevel
    )

{-| The `eco make` command: it compiles a project's Elm code and writes the
output the flags ask for.

What is built depends on whether any files are named. With none, the project
must be a package, and its exposed modules are built, with their documentation
written to the `--docs` file when one is given. No other output is written then,
even with `--output`. With files named, those files are the roots of the build,
and the result is written in the form `--output` selects; `--docs` is then
rejected (`MakeDocsWithFileNames`).

The output form is decided by the output file's name (see `parseOutput`). A
`.js` file gets JavaScript, a `.html` file a page that runs one program, a
`.mlir` file MLIR, written as bytecode unless `--text-mlir` is given, and a
`.jar` file a runnable jar for the JVM. The name of a null device means that no
output is written, and other names are for the native driver, which makes an
executable, an object file or a shared library. With no `--output`, one root
that defines `main` gives `index.html`, several give `elm.js`, and none give
nothing.

`eco run` (`Terminal.Run`) builds with the output `Run`: as for a native
executable, but the MLIR is written to a hand-off file of its own,
`eco-run-<Root>-<pid>.mlir`. Once the rest of the command has finished, `run`
hands that file to `Eco.NativeDriver.runJit`, which starts eco-run in place of
this program. That output builds in the quiet reporting style, because standard
output is the program's.

MLIR, jar and native output and `eco run` take the _typed path_: the front end
keeps types through optimization, which the MLIR back end needs and JavaScript
output does not. Native output is made by writing MLIR to a temporary file
inside the project's `eco-stuff` directory and handing that file to
`Eco.NativeDriver.lowerAndLink`; a jar the same way, through
`Eco.NativeDriver.lowerToJar`. A jar build compiles under the JVM profile
(`Compiler.Config.jvmProfile`, applied by `Builder.Eco.Config.loadForJar`) and,
without `--builddir`, in the build dir `jvm`, so that native and jar builds of
one project keep separate caches.

A _build dir_ is a name, given with `--builddir`, for a subdirectory of
`eco-stuff` with its own caches, so that separate builds of one project can run
side by side. Nothing keeps two builds out of the same directory: no lock is
taken, and a build that finds a module's file replaced compiles that module again
(`loadDetailsAndBuild`). Builds in dev mode (`SettingsMode`) keep their caches in a folder `dev`
inside the build dir, or inside the project's own cache folder when no build dir
is given. A build with the setting `incremental` off, as with `--optimize` it is by
default, writes no such caches (`incrementalByDefault`).

Most of the file is the chain of steps from the flags to a finished build, and
the parsers for the flags' values.


# Command Entry

@docs run


# Configuration Types

@docs Flags, FlagsData, Output, ReportType


# Parser Definitions

@docs output, reportType, docsFile, exposedTypesFile


# Parser Functions

@docs parseOutput, parseReportType, parseDocsFile, parseExposedTypesFile


# Build Directory

@docs buildDir, parseBuildDir
@docs configFlag, parseConfig


# Compiler Settings

@docs addSettingFlags, settingsChomper, shortFlags


# Kernel and Local Packages

@docs kernelPackage, parseKernelPackage
@docs localPackage, parseLocalPackage


# Build Modes

@docs DesiredMode, SettingsMode, getMode, optimizeAndDebugConflict, settingsMode, modeDefaults, startSettings, incrementalByDefault, modeBuildDir, runLevel

-}

import Builder.BackgroundWriter as BW
import Builder.Build as Build
import Builder.Deps.Details as Details
import Builder.Deps.Registry as Registry
import Builder.Eco.Config as EcoConfigLoader
import Builder.Eco.FEStats as FEStats
import Builder.ExposedTypes as ExposedTypes
import Builder.File as File
import Builder.GcPoints as GcPoints
import Builder.Generate as Generate
import Builder.Reporting as Reporting
import Builder.Reporting.Exit as Exit
import Builder.Stuff as Stuff
import Compiler.Config as Config
import Compiler.Core.Name exposing (Name)
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.GenerateJs.CodeGen as CodeGen
import Compiler.GenerateJs.Html as Html
import Compiler.IR.Optimized as Opt
import Compiler.IR.Typed.ModuleArtifact as TMod
import Compiler.IR.Typed.Optimized as TOpt
import Data.NonEmptyList as NE
import Eco.NativeDriver exposing (Cache(..))
import Maybe.Extra as Maybe
import System.IO exposing (FilePath)
import Task exposing (Task)
import Terminal.Terminal.Chomp as Chomp
import Terminal.Terminal.Internal as Internal exposing (Parser(..))
import Time
import Utils.Main as Utils
import Utils.Task.Extra as Task



-- ====== FLAGS ======


{-| Every flag of the `make` command, as parsed from the command line.

`docs` is only used when no files are named, since only a package build writes
documentation. `exposedTypes` is only used when files are named: it is the file
that `Builder.ExposedTypes.write` fills with the exposed values of the roots,
whatever the output. `localPackage` holds the `--local-package` mappings, each
from a package name to the directory the package is read from. `settings` holds
the compiler settings given as flags (`Builder.Eco.Config.subset`), each as the
change it makes, in the order they are applied after the environment's.

-}
type alias FlagsData =
    { debug : Bool
    , optimize : Bool
    , withSourceMaps : Bool
    , output : Maybe Output
    , report : Maybe ReportType
    , docs : Maybe String
    , exposedTypes : Maybe String
    , showPackageErrors : Bool
    , buildDir : Maybe String
    , kernelPackage : Maybe Pkg.Name
    , localPackage : List ( Pkg.Name, FilePath )
    , textMlir : Bool
    , refreshRegistry : Bool
    , configPath : Maybe String
    , settings : List (Config.EcoConfig -> Config.EcoConfig)
    , stats : Bool
    , noCache : Bool
    }


{-| The flags of the `make` command, as `run` takes them.
-}
type Flags
    = Flags FlagsData


{-| What a build writes, and where.

`JS`, `Html` and `MLIR` carry the file to write. `MLIR` is written as bytecode
unless `--text-mlir` is given.

`ELF` carries the path of the native output to write. Despite the name, the kind
of file is whatever `Eco.NativeDriver.lowerAndLink` makes of that path.

`Jar` carries the path of the runnable jar to write
(`Eco.NativeDriver.lowerToJar`).

`DevNull` builds and writes no output. The build can still write its caches, and
the `--exposed-types` file if one is asked for.

`Run` carries the arguments of the program `eco run` starts, those after its
`--`. It builds as `ELF` does, in the same modes, and runs the program instead
of writing native output (see `run`).

-}
type Output
    = JS String
    | Html String
    | MLIR String
    | ELF String
    | Jar String
    | DevNull
    | Run (List String)


{-| What is handed to `Eco.NativeDriver.runJit` once the build is done: the driver
settings, of which it uses only the level, and the launch.
-}
type alias RunLaunch =
    ( Eco.NativeDriver.Settings, Eco.NativeDriver.Launch )


{-| A machine-readable style for reporting errors, chosen with `--report`.
Without one, errors are reported in the terminal layout.

`Json` reports an error as JSON.

-}
type ReportType
    = Json



-- ====== RUN ======


{-| Runs `eco make` on `paths` with `flags`, as the module docstring describes. An
error is reported and ends the process with failure. With `--stats`, front-end
statistics are printed once the build is done.

For the output `Run` (`eco run`), the program is then started with eco-run
(`Eco.NativeDriver.runJit`). That comes after the statistics, and after the
build's background writes have finished.

-}
run : List String -> Flags -> Task Never ()
run paths ((Flags flagsData) as flags) =
    FEStats.init flagsData.stats
        |> Task.andThen
            (\stats ->
                getStyle flagsData.report flagsData.output
                    |> Task.andThen
                        (\style ->
                            runWithStyle paths flags stats style
                                |> Task.andThen
                                    (\maybeLaunch ->
                                        FEStats.finalize stats
                                            |> Task.andThen (\_ -> FEStats.prettyPrint stats)
                                            |> Task.andThen (\_ -> startProgram style maybeLaunch)
                                    )
                        )
            )


{-| Starts a built program with eco-run (`Eco.NativeDriver.runJit`), and does nothing
when there is none. When eco-run cannot be started, `MakeCannotRun` is reported,
with the path of the MLIR file.
-}
startProgram : Reporting.Style -> Maybe RunLaunch -> Task Never ()
startProgram style maybeLaunch =
    case maybeLaunch of
        Just ( settings, launch ) ->
            Reporting.attemptWithStyle style
                Exit.makeToReport
                (Eco.NativeDriver.runJit settings launch
                    |> Task.mapError (Exit.MakeCannotRun launch.mlirPath)
                    |> Task.map never
                    |> Task.run
                )

        Nothing ->
            Task.succeed ()


{-| Finds the project root and runs the build from it.
-}
runWithStyle : List String -> Flags -> FEStats.Handle -> Reporting.Style -> Task Never (Maybe RunLaunch)
runWithStyle paths flags stats style =
    Stuff.findRoot
        |> Task.andThen (runWithRoot paths flags stats style)


{-| Runs the build from `maybeRoot`, reporting `MakeNoOutline` when no project
root was found, and reports any build error in `style`.
-}
runWithRoot : List String -> Flags -> FEStats.Handle -> Reporting.Style -> Maybe FilePath -> Task Never (Maybe RunLaunch)
runWithRoot paths flags stats style maybeRoot =
    Reporting.attemptWithStyle style Exit.makeToReport <|
        case maybeRoot of
            Just root ->
                runHelp root paths style stats flags

            Nothing ->
                Task.succeed (Err Exit.MakeNoOutline)


{-| The mode the `--debug` and `--optimize` flags select: `Debug` with
`--debug`, `Prod` with `--optimize`, and `Dev` with neither.

`Prod` carries whether `--debug` was given too. On the typed path, for native,
MLIR and jar output and `eco run`, the two flags together build in optimized mode
with uses of `Debug` allowed (see `SettingsMode`). For any other output they are
an error (`MakeCannotOptimizeAndDebug`), since for JavaScript `--debug` is the
time-travelling debugger.

-}
type DesiredMode
    = Debug
    | Dev
    | Prod { debugAllowed : Bool }


{-| Which defaults a build's settings start from, and which cache folder it
uses.

Native and MLIR output, and `eco run`'s output `Run`, are in dev mode
(`DevSettings`) without `--optimize`, and in optimized mode
(`OptimizedSettings`) with it. Dev mode starts from
`Config.devDefaults`, the settings that compile fastest, and keeps its build
state in a `dev` folder inside the build dir (`modeBuildDir`), so that
switching between the modes does not throw the other mode's cache away.
Optimized mode starts from `Config.default` and uses the build dir as it is.
The file, the environment and the command line override either mode's
defaults, setting by setting (`Builder.Eco.Config.load`).

Other output always uses `OptimizedSettings`. The JavaScript generator is not
given the settings at all. A jar's settings are forced to the JVM profile after
the overrides (`Builder.Eco.Config.loadForJar`), and its build dir is `jvm` when
no `--builddir` is given.

-}
type SettingsMode
    = DevSettings
    | OptimizedSettings


{-| Everything about the build that the output step needs once the files are built.
`paths` are the files as typed. `noCache` says that the build keeps nothing for a
later one, by `--no-cache` or with `incremental` off (`loadDetailsAndBuild`). Under `eco run`
the first path is the name the program is started under, its `argv[0]`.
-}
type alias BuildContext =
    { root : FilePath
    , style : Reporting.Style
    , withSourceMaps : Bool
    , maybeOutput : Maybe Output
    , maybeDocs : Maybe FilePath
    , maybeExposedTypes : Maybe FilePath
    , maybeBuildDir : Maybe String
    , desiredMode : DesiredMode
    , debugPolicy : Generate.DebugPolicy
    , details : Details.Details
    , localPackage : List ( Pkg.Name, FilePath )
    , textMlir : Bool
    , ecoConfig : Config.EcoConfig
    , stats : FEStats.Handle
    , paths : List String
    , noCache : Bool
    }


{-| Builds `paths` from the project at `root`, with each bundled package that is
found and not already mapped added to the `--local-package` mappings, inside a
background-writer scope. The registry policy is `ForceRefresh` with
`--refresh-registry`, `NormalQuiet` for `eco run`, whose standard output is the
program's, and `Normal` for the rest.
-}
runHelp : String -> List String -> Reporting.Style -> FEStats.Handle -> Flags -> Task Never (Result Exit.Make (Maybe RunLaunch))
runHelp root paths style stats (Flags flagsData) =
    let
        registryPolicy =
            if flagsData.refreshRegistry then
                Registry.ForceRefresh

            else
                case flagsData.output of
                    Just (Run _) ->
                        Registry.NormalQuiet

                    _ ->
                        Registry.Normal

        desiredMode =
            getMode flagsData.debug flagsData.optimize

        mode =
            settingsMode flagsData.output desiredMode
    in
    Stuff.resolveBundledPackages flagsData.localPackage
        |> Task.andThen
            (\localPackages ->
                BW.withScope (runHelpWithScope root paths style stats flagsData.noCache desiredMode mode flagsData.withSourceMaps flagsData.output flagsData.docs flagsData.exposedTypes flagsData.showPackageErrors (modeBuildDir mode (buildDirFor flagsData.output flagsData.buildDir)) flagsData.kernelPackage localPackages flagsData.textMlir { configPath = flagsData.configPath, commandLine = flagsData.settings } registryPolicy)
            )


{-| Returns the build dir of a build before the mode's own folder is added
(`modeBuildDir`). It is the one given with `--builddir`; without that it is `jvm`
for jar output, and there is none for other output.

Jar output has a directory of its own because the JVM profile changes the
settings hash (`Config.hash`), so that a native and a jar build of one project
sharing a directory would invalidate each other's cached details and modules.

-}
buildDirFor : Maybe Output -> Maybe String -> Maybe String
buildDirFor maybeOutput maybeBuildDir =
    case ( maybeBuildDir, maybeOutput ) of
        ( Nothing, Just (Jar _) ) ->
            Just "jvm"

        _ ->
            maybeBuildDir


{-| Builds in `maybeBuildDir`, which has the mode's own folder in it already
(`modeBuildDir`), after checking that `--docs` is not given with files named
(`checkDocsWithPaths`) and that `--debug` and `--optimize` are not both given for
an output that does not allow it (`checkOptimizeAndDebug`).
-}
runHelpWithScope : FilePath -> List String -> Reporting.Style -> FEStats.Handle -> Bool -> DesiredMode -> SettingsMode -> Bool -> Maybe Output -> Maybe FilePath -> Maybe FilePath -> Bool -> Maybe String -> Maybe Pkg.Name -> List ( Pkg.Name, FilePath ) -> Bool -> EcoConfigLoader.Source -> Registry.RegistryPolicy -> BW.Scope -> Task Never (Result Exit.Make (Maybe RunLaunch))
runHelpWithScope root paths style stats noCache desiredMode mode withSourceMaps maybeOutput maybeDocs maybeExposedTypes showPackageErrors maybeBuildDir maybeKernelPackage localPackages textMlir configSource registryPolicy scope =
    Stuff.withRootLockBuildDir root
        maybeBuildDir
        (Task.run
            (checkDocsWithPaths paths maybeDocs
                |> Task.andThen (\_ -> checkOptimizeAndDebug maybeOutput desiredMode)
                |> Task.andThen (\_ -> loadDetailsAndBuild root paths style stats noCache withSourceMaps maybeOutput maybeDocs maybeExposedTypes showPackageErrors maybeBuildDir maybeKernelPackage localPackages textMlir configSource registryPolicy scope desiredMode mode)
            )
        )


{-| Loads the eco config, starting from `startSettings` and, for jar output,
forced to the JVM profile (`EcoConfigLoader.loadForJar`), and the project
details, then builds.

The build writes no caches with `noCache`, and on the typed path
(`shouldUseTypedOpt`) also with `incremental` off. JavaScript and HTML output
ignore `incremental`.

When a module's file is found not to be the one that the details describe, all of this
is done again without the module's entry (`Details.withoutStale`). The details are then
loaded again too, so that nothing here holds them while the output is made.

-}
loadDetailsAndBuild : FilePath -> List String -> Reporting.Style -> FEStats.Handle -> Bool -> Bool -> Maybe Output -> Maybe FilePath -> Maybe FilePath -> Bool -> Maybe String -> Maybe Pkg.Name -> List ( Pkg.Name, FilePath ) -> Bool -> EcoConfigLoader.Source -> Registry.RegistryPolicy -> BW.Scope -> DesiredMode -> SettingsMode -> Task Exit.Make (Maybe RunLaunch)
loadDetailsAndBuild root paths style stats noCache withSourceMaps maybeOutput maybeDocs maybeExposedTypes showPackageErrors maybeBuildDir maybeKernelPackage localPackages textMlir configSource registryPolicy scope desiredMode mode =
    (case maybeOutput of
        Just (Jar _) ->
            EcoConfigLoader.loadForJar (startSettings maybeOutput desiredMode mode) configSource root

        _ ->
            EcoConfigLoader.load (startSettings maybeOutput desiredMode mode) configSource root
    )
        |> Task.andThen
            (\ecoConfig ->
                let
                    oneShot : Bool
                    oneShot =
                        noCache || (shouldUseTypedOpt maybeOutput && not ecoConfig.incremental)
                in
                Details.withoutStale Exit.staleModules
                    (\forgotten ->
                        FEStats.withPhase stats
                            FEStats.PhaseDeps
                            (Task.eio Exit.MakeBadDetails (Details.load style scope root maybeBuildDir (Just (Config.hash ecoConfig)) maybeKernelPackage (shouldUseTypedOpt maybeOutput) showPackageErrors localPackages registryPolicy))
                            |> Task.map (Details.forget forgotten)
                            |> Task.andThen (buildWithDetails root paths style stats oneShot withSourceMaps maybeOutput maybeDocs maybeExposedTypes maybeBuildDir maybeKernelPackage localPackages textMlir ecoConfig desiredMode)
                    )
            )


{-| Builds the package's exposed modules when `paths` is empty, writing no output but
the documentation, and otherwise builds `paths` and writes the output.
-}
buildWithDetails : FilePath -> List String -> Reporting.Style -> FEStats.Handle -> Bool -> Bool -> Maybe Output -> Maybe FilePath -> Maybe FilePath -> Maybe String -> Maybe Pkg.Name -> List ( Pkg.Name, FilePath ) -> Bool -> Config.EcoConfig -> DesiredMode -> Details.Details -> Task Exit.Make (Maybe RunLaunch)
buildWithDetails root paths style stats noCache withSourceMaps maybeOutput maybeDocs maybeExposedTypes maybeBuildDir maybeKernelPackage localPackages textMlir ecoConfig desiredMode details =
    let
        ctx : BuildContext
        ctx =
            BuildContext root style withSourceMaps maybeOutput maybeDocs maybeExposedTypes maybeBuildDir desiredMode (debugPolicy desiredMode) details localPackages textMlir (withoutCaches noCache ecoConfig) stats paths noCache
    in
    case paths of
        [] ->
            getExposed details
                |> Task.andThen (buildExposed style root maybeBuildDir maybeKernelPackage details maybeDocs stats)
                |> Task.map (\_ -> Nothing)

        p :: ps ->
            FEStats.withPhase stats FEStats.PhaseLocal (buildPaths noCache style root maybeBuildDir maybeKernelPackage details (shouldUseTypedOpt maybeOutput) stats (NE.Nonempty p ps))
                |> Task.andThen (handleArtifacts ctx)


{-| Returns the configuration with `incremental` turned off when `noCache` is set, and
unchanged otherwise. That turns off the MLIR fragment cache and the monomorphizer's
state file. The setting has no part in `Config.hash`.
-}
withoutCaches : Bool -> Config.EcoConfig -> Config.EcoConfig
withoutCaches noCache ecoConfig =
    if noCache then
        { ecoConfig | incremental = False }

    else
        ecoConfig


{-| Tells whether the build takes the typed path, which it does for MLIR, jar
and native output, and for `eco run`, which builds as native output does.
-}
shouldUseTypedOpt : Maybe Output -> Bool
shouldUseTypedOpt maybeOutput =
    case maybeOutput of
        Just (MLIR _) ->
            True

        Just (ELF _) ->
            True

        Just (Run _) ->
            True

        Just (Jar _) ->
            True

        _ ->
            False


{-| Writes the `--exposed-types` file when one is asked for
(`Builder.ExposedTypes.write`), then the output the context asks for from built
`artifacts` (`handleOutput`).
-}
handleArtifacts : BuildContext -> Build.Artifacts -> Task Exit.Make (Maybe RunLaunch)
handleArtifacts ctx artifacts =
    (case ctx.maybeExposedTypes of
        Just file ->
            ExposedTypes.write ctx.root ctx.maybeBuildDir file artifacts

        Nothing ->
            Task.succeed ()
    )
        |> Task.andThen (\() -> handleOutput ctx artifacts)


{-| Writes the output the context asks for from built `artifacts`. Only `Run`
gives a launch for `run` to start; every other output gives `Nothing`.
-}
handleOutput : BuildContext -> Build.Artifacts -> Task Exit.Make (Maybe RunLaunch)
handleOutput ctx artifacts =
    case ctx.maybeOutput of
        Nothing ->
            handleDefaultOutput ctx artifacts |> Task.map (\() -> Nothing)

        Just DevNull ->
            Task.succeed Nothing

        Just (JS target) ->
            handleJsOutput ctx target artifacts |> Task.map (\() -> Nothing)

        Just (Html target) ->
            handleHtmlOutput ctx target artifacts |> Task.map (\() -> Nothing)

        Just (MLIR target) ->
            handleMlirOutput ctx target artifacts |> Task.map (\() -> Nothing)

        Just (ELF target) ->
            Task.io Eco.NativeDriver.processId
                |> Task.andThen (handleElfOutput ctx target artifacts)
                |> Task.map (\() -> Nothing)

        Just (Jar target) ->
            Task.io Eco.NativeDriver.processId
                |> Task.andThen (handleJarOutput ctx target artifacts)
                |> Task.map (\() -> Nothing)

        Just (Run guestArgs) ->
            handleRunOutput ctx guestArgs artifacts


{-| Writes the output for a build with no `--output`: `index.html` for one root
that defines `main`, `elm.js` for several, and nothing for none. The report names
only the roots that define `main`.
-}
handleDefaultOutput : BuildContext -> Build.Artifacts -> Task Exit.Make ()
handleDefaultOutput ctx artifacts =
    case getMains artifacts of
        [] ->
            Task.succeed ()

        [ name ] ->
            toBuilder Generate.javascriptBackend ctx.withSourceMaps Html.leadingLines ctx.root ctx.maybeBuildDir ctx.details ctx.desiredMode artifacts
                |> Task.andThen (generateHtml ctx.style "index.html" name)

        name :: names ->
            toBuilder Generate.javascriptBackend ctx.withSourceMaps 0 ctx.root ctx.maybeBuildDir ctx.details ctx.desiredMode artifacts
                |> Task.andThen (\builder -> generate ctx.style "elm.js" builder (NE.Nonempty name names))


{-| Writes JavaScript for every root to `target`, failing with
`MakeNonMainFilesIntoJavaScript` when any root does not define `main`.
-}
handleJsOutput : BuildContext -> FilePath -> Build.Artifacts -> Task Exit.Make ()
handleJsOutput ctx target artifacts =
    case getNoMains artifacts of
        [] ->
            let
                rootNames =
                    Build.getRootNames artifacts

                style =
                    ctx.style
            in
            toBuilder Generate.javascriptBackend ctx.withSourceMaps 0 ctx.root ctx.maybeBuildDir ctx.details ctx.desiredMode artifacts
                |> Task.andThen (\builder -> generate style target builder rootNames)

        name :: names ->
            Task.throw (Exit.MakeNonMainFilesIntoJavaScript name names)


{-| Writes an HTML page to `target`, failing unless there is exactly one root
and it defines `main`.
-}
handleHtmlOutput : BuildContext -> FilePath -> Build.Artifacts -> Task Exit.Make ()
handleHtmlOutput ctx target artifacts =
    hasOneMain artifacts
        |> Task.andThen (buildAndGenerateHtml ctx target artifacts)


{-| Generates JavaScript for `artifacts` and writes it to `target` as a page that
runs module `name`.
-}
buildAndGenerateHtml : BuildContext -> FilePath -> Build.Artifacts -> ModuleName.Raw -> Task Exit.Make ()
buildAndGenerateHtml ctx target artifacts name =
    toBuilder Generate.javascriptBackend ctx.withSourceMaps Html.leadingLines ctx.root ctx.maybeBuildDir ctx.details ctx.desiredMode artifacts
        |> Task.andThen (generateHtml ctx.style target name)


{-| Writes `builder`, the generated JavaScript, to `target` inside a page that
runs module `name`.
-}
generateHtml : Reporting.Style -> FilePath -> ModuleName.Raw -> String -> Task Exit.Make ()
generateHtml style target name builder =
    generate style target (Html.sandwich name builder) (NE.Nonempty name [])


{-| Writes MLIR for the program to `target`, as text with `--text-mlir` and as
bytecode otherwise. Fails with `MakeNonMainFilesIntoJavaScript` when any root
does not define `main`.
-}
handleMlirOutput : BuildContext -> FilePath -> Build.Artifacts -> Task Exit.Make ()
handleMlirOutput ctx target artifacts =
    case getNoMains artifacts of
        [] ->
            let
                rootNames =
                    Build.getRootNames artifacts

                -- Bound so the final closure keeps `style` alive, not `ctx`,
                -- whose `details` can hold whole graphs.
                style =
                    ctx.style

                writeTask =
                    if ctx.textMlir then
                        Generate.writeMonoMlirStreaming
                            ctx.debugPolicy
                            ctx.ecoConfig
                            ctx.stats
                            ctx.root
                            ctx.maybeBuildDir
                            ctx.localPackage
                            ctx.details
                            artifacts
                            target

                    else
                        Generate.writeMonoMlirStreamingBytecode
                            ctx.debugPolicy
                            ctx.ecoConfig
                            ctx.stats
                            ctx.root
                            ctx.maybeBuildDir
                            ctx.localPackage
                            ctx.details
                            artifacts
                            target
            in
            Task.io
                (Utils.dirCreateDirectoryIfMissing True (Utils.fpTakeDirectory target))
                |> Task.andThen (\_ -> writeTask |> Task.mapError Exit.MakeBadGenerate)
                |> Task.andThen
                    (\_ ->
                        Task.io (Reporting.reportGenerate style rootNames target)
                    )

        name :: names ->
            Task.throw (Exit.MakeNonMainFilesIntoJavaScript name names)


{-| Returns the configuration's `native` settings in the form the native driver takes,
where `parallelOpt` is a number.
-}
nativeSettings : Config.NativeConfig -> Eco.NativeDriver.Settings
nativeSettings native =
    { optLevel = native.optLevel
    , splitCodegen = native.splitCodegen
    , parallelOpt =
        case native.parallelOpt of
            Config.ParallelNone ->
                0

            Config.ParallelDev ->
                1

            Config.ParallelCgu ->
                2
    }


{-| Removes from `dir` the temporary MLIR files (`eco-<name>-<pid>.mlir`) that were
written more than a day ago. A build removes its own file, unless it was killed or the
lowering ended the process. No build that still needs its file is as old as that.
-}
removeStaleMlir : FilePath -> Task Never ()
removeStaleMlir dir =
    let
        isTemporary : String -> Bool
        isTemporary name =
            String.startsWith "eco-" name
                && String.endsWith ".mlir" name
                && (String.dropRight 5 name |> String.split "-" |> List.reverse |> List.head |> Maybe.andThen String.toInt |> Maybe.isJust)

        removeBefore : Int -> FilePath -> Task Never ()
        removeBefore limit path =
            Utils.dirModifiedBefore limit path
                |> Task.andThen
                    (\isStale ->
                        if isStale then
                            Utils.dirRemoveFileIfPossible path

                        else
                            Task.succeed ()
                    )
    in
    Task.map2 Tuple.pair Time.now (Utils.dirListDirectory dir)
        |> Task.andThen
            (\( now, names ) ->
                Utils.listTraverse_
                    (\name -> removeBefore (Time.posixToMillis now - 24 * 60 * 60 * 1000) (dir ++ "/" ++ name))
                    (List.filter isTemporary names)
            )


{-| Builds native output at `target`. Fails with `MakeNonMainFilesIntoJavaScript`
when any root does not define `main`.

The program is written as MLIR, text with `--text-mlir` and bytecode
otherwise, to `eco-<name>-<pid>.mlir` in the `build` directory of the build dir, or of
the project's stuff directory when there is no build dir, where `<name>` is the
file name of `target` and `<pid>`, the last argument, is this process's id, so that builds
going on at the same time do not share a file. After the pre-link collection that
`Builder.GcPoints.preLink` describes, that file is handed to
`Eco.NativeDriver.lowerAndLink` along with `target`, the first root's module
name and the configuration's `native` settings. A failure there is reported as
`GenerateNativeDriverError`. The temporary file is removed on success and on every
failure: `--output=x.mlir` gives the same MLIR to reproduce a problem with. A process
that is killed leaves it, for `removeStaleMlir` to find.

-}
handleElfOutput : BuildContext -> FilePath -> Build.Artifacts -> Int -> Task Exit.Make ()
handleElfOutput ctx target artifacts pid =
    case getNoMains artifacts of
        [] ->
            let
                rootNames =
                    Build.getRootNames artifacts

                -- Bound so the closures pending during the pre-link
                -- collection keep these alive, not `ctx`, whose `details` can
                -- hold whole graphs.
                style =
                    ctx.style

                gcCfg =
                    ctx.ecoConfig.gc

                (NE.Nonempty rootModuleName _) =
                    rootNames

                tempMlirDir : FilePath
                tempMlirDir =
                    Stuff.stuffWithBuildDir ctx.root ctx.maybeBuildDir
                        ++ "/build"

                tempMlirPath : FilePath
                tempMlirPath =
                    tempMlirDir ++ "/eco-" ++ Utils.fpTakeFileName target ++ "-" ++ String.fromInt pid ++ ".mlir"

                writeMlirTask : Task Exit.Make ()
                writeMlirTask =
                    if ctx.textMlir then
                        Generate.writeMonoMlirStreaming
                            ctx.debugPolicy
                            ctx.ecoConfig
                            ctx.stats
                            ctx.root
                            ctx.maybeBuildDir
                            ctx.localPackage
                            ctx.details
                            artifacts
                            tempMlirPath
                            |> Task.mapError Exit.MakeBadGenerate

                    else
                        Generate.writeMonoMlirStreamingBytecode
                            ctx.debugPolicy
                            ctx.ecoConfig
                            ctx.stats
                            ctx.root
                            ctx.maybeBuildDir
                            ctx.localPackage
                            ctx.details
                            artifacts
                            tempMlirPath
                            |> Task.mapError Exit.MakeBadGenerate
            in
            Task.io
                (Utils.dirCreateDirectoryIfMissing True
                    (Utils.fpTakeDirectory target)
                )
                |> Task.andThen
                    (\_ ->
                        Task.io
                            (Utils.dirCreateDirectoryIfMissing True tempMlirDir)
                    )
                |> Task.andThen (\_ -> Task.io (removeStaleMlir tempMlirDir))
                |> Task.andThen (\_ -> writeMlirTask)
                -- The collection is its own step: the step holding
                -- `writeMlirTask`, and with it `artifacts`, has returned, so
                -- codegen's values are unreachable.
                |> Task.andThen (\_ -> GcPoints.preLink gcCfg)
                |> Task.andThen
                    (\_ ->
                        Eco.NativeDriver.lowerAndLink (nativeSettings ctx.ecoConfig.native) tempMlirPath target rootModuleName
                            |> Task.mapError
                                (Exit.MakeBadGenerate << Exit.GenerateNativeDriverError)
                    )
                |> Task.andThen
                    (\_ ->
                        Task.io (Utils.dirRemoveFile tempMlirPath)
                    )
                |> Task.andThen
                    (\_ ->
                        Task.io (Reporting.reportGenerate style rootNames target)
                    )
                |> Task.onError
                    (\problem ->
                        Task.io (Utils.dirRemoveFileIfPossible tempMlirPath)
                            |> Task.andThen (\_ -> Task.throw problem)
                    )

        name :: names ->
            Task.throw (Exit.MakeNonMainFilesIntoJavaScript name names)


{-| Builds a runnable jar at `target`. Fails with `MakeNonMainFilesIntoJavaScript`
when any root does not define `main`.

As in `handleElfOutput`, the program is written as MLIR to `eco-<name>-<pid>.mlir` in
the `build` directory of the build dir, and that file is removed in the same way.
It is handed to `Eco.NativeDriver.lowerToJar`, without a pre-link collection, and
a failure there is reported as `GenerateJvmDriverError`. The success report is
`Builder.Reporting.reportGenerateJar`'s.

-}
handleJarOutput : BuildContext -> FilePath -> Build.Artifacts -> Int -> Task Exit.Make ()
handleJarOutput ctx target artifacts pid =
    case getNoMains artifacts of
        [] ->
            let
                rootNames =
                    Build.getRootNames artifacts

                -- Bound so the closures pending during the lowering keep
                -- these alive, not `ctx`, whose `details` can hold whole
                -- graphs.
                style =
                    ctx.style

                (NE.Nonempty rootModuleName _) =
                    rootNames

                tempMlirDir : FilePath
                tempMlirDir =
                    Stuff.stuffWithBuildDir ctx.root ctx.maybeBuildDir
                        ++ "/build"

                tempMlirPath : FilePath
                tempMlirPath =
                    tempMlirDir ++ "/eco-" ++ Utils.fpTakeFileName target ++ "-" ++ String.fromInt pid ++ ".mlir"

                writeMlirTask : Task Exit.Make ()
                writeMlirTask =
                    if ctx.textMlir then
                        Generate.writeMonoMlirStreaming
                            ctx.debugPolicy
                            ctx.ecoConfig
                            ctx.stats
                            ctx.root
                            ctx.maybeBuildDir
                            ctx.localPackage
                            ctx.details
                            artifacts
                            tempMlirPath
                            |> Task.mapError Exit.MakeBadGenerate

                    else
                        Generate.writeMonoMlirStreamingBytecode
                            ctx.debugPolicy
                            ctx.ecoConfig
                            ctx.stats
                            ctx.root
                            ctx.maybeBuildDir
                            ctx.localPackage
                            ctx.details
                            artifacts
                            tempMlirPath
                            |> Task.mapError Exit.MakeBadGenerate
            in
            Task.io
                (Utils.dirCreateDirectoryIfMissing True
                    (Utils.fpTakeDirectory target)
                )
                |> Task.andThen
                    (\_ ->
                        Task.io
                            (Utils.dirCreateDirectoryIfMissing True tempMlirDir)
                    )
                |> Task.andThen (\_ -> Task.io (removeStaleMlir tempMlirDir))
                |> Task.andThen (\_ -> writeMlirTask)
                |> Task.andThen
                    (\_ ->
                        Eco.NativeDriver.lowerToJar tempMlirPath target rootModuleName
                            |> Task.mapError
                                (Exit.MakeBadGenerate << Exit.GenerateJvmDriverError)
                    )
                |> Task.andThen
                    (\_ ->
                        Task.io (Utils.dirRemoveFile tempMlirPath)
                    )
                |> Task.andThen
                    (\_ ->
                        Task.io (Reporting.reportGenerateJar style rootNames target)
                    )
                |> Task.onError
                    (\problem ->
                        Task.io (Utils.dirRemoveFileIfPossible tempMlirPath)
                            |> Task.andThen (\_ -> Task.throw problem)
                    )

        name :: names ->
            Task.throw (Exit.MakeNonMainFilesIntoJavaScript name names)


{-| Writes the program of `eco run` and returns what `run` hands to eco-run. Fails
with `MakeRunNoMain` when a root does not define `main`.

The program is written as MLIR bytecode to the hand-off file
`eco-run-<Root>-<pid>.mlir` in the `build` directory of the build dir, or of the
project's stuff directory when there is no build dir. `<pid>` is this process's
id, so that runs of one root going on at the same time do not share a file. The
file is not deleted here (see `Eco.NativeDriver.Launch`).

The launch names the program after the first path as typed, and carries the
program's arguments and the directory for eco-run's cache: `jit-cache` beside
`build`, or none with `--no-cache`.

-}
handleRunOutput : BuildContext -> List String -> Build.Artifacts -> Task Exit.Make (Maybe RunLaunch)
handleRunOutput ctx guestArgs artifacts =
    case getNoMains artifacts of
        [] ->
            let
                (NE.Nonempty rootModuleName _) =
                    Build.getRootNames artifacts

                stuff : FilePath
                stuff =
                    Stuff.stuffWithBuildDir ctx.root ctx.maybeBuildDir
            in
            Task.io Eco.NativeDriver.processId
                |> Task.andThen
                    (\pid ->
                        let
                            mlirPath : FilePath
                            mlirPath =
                                stuff ++ "/build/eco-run-" ++ rootModuleName ++ "-" ++ String.fromInt pid ++ ".mlir"

                            launch : Eco.NativeDriver.Launch
                            launch =
                                { mlirPath = mlirPath
                                , programName = List.head ctx.paths |> Maybe.withDefault mlirPath
                                , cache =
                                    if ctx.noCache then
                                        NoCache

                                    else
                                        CacheIn (stuff ++ "/" ++ jitCacheFolder)
                                , guestArgs = guestArgs
                                }
                        in
                        Task.io (Utils.dirCreateDirectoryIfMissing True (stuff ++ "/build"))
                            |> Task.andThen
                                (\_ ->
                                    Generate.writeMonoMlirStreamingBytecode
                                        ctx.debugPolicy
                                        ctx.ecoConfig
                                        ctx.stats
                                        ctx.root
                                        ctx.maybeBuildDir
                                        ctx.localPackage
                                        ctx.details
                                        artifacts
                                        mlirPath
                                        |> Task.mapError Exit.MakeBadGenerate
                                )
                            |> Task.map
                                (\_ ->
                                    let
                                        settings : Eco.NativeDriver.Settings
                                        settings =
                                            nativeSettings ctx.ecoConfig.native
                                    in
                                    Just ( { settings | optLevel = runLevel ctx.desiredMode ctx.ecoConfig.native }, launch )
                                )
                    )

        name :: _ ->
            Task.throw (Exit.MakeRunNoMain name)



-- ====== GET INFORMATION ======


{-| Returns the reporting style for `--report` and the output: the JSON style for
`Json`, else the quiet style for `eco run` and the terminal style for the rest.
-}
getStyle : Maybe ReportType -> Maybe Output -> Task Never Reporting.Style
getStyle report maybeOutput =
    case ( report, maybeOutput ) of
        ( Just Json, _ ) ->
            Task.succeed Reporting.json

        ( Nothing, Just (Run _) ) ->
            Reporting.quiet

        ( Nothing, _ ) ->
            Reporting.terminal


{-| Fails with `MakeDocsWithFileNames` when `--docs` is given and files are
named: docs are only written for a package's exposed modules.
-}
checkDocsWithPaths : List String -> Maybe FilePath -> Task Exit.Make ()
checkDocsWithPaths paths maybeDocs =
    case ( paths, maybeDocs ) of
        ( _ :: _, Just _ ) ->
            Task.throw Exit.MakeDocsWithFileNames

        _ ->
            Task.succeed ()


{-| Returns the level `eco run` hands to `Eco.NativeDriver.runJit`.

A build at its mode's default level hands over a code in place of a level. In
optimized mode it is -2, which starts eco-run with `--optimize`, and in dev mode
-1, which leaves the level to eco-run. Any other level is handed over as it is.

The settings no longer say where the level came from, so a default level given
explicitly, such as `-O2` with `--optimize`, is treated like the default.

-}
runLevel : DesiredMode -> Config.NativeConfig -> Int
runLevel mode native =
    case mode of
        Prod _ ->
            if native.optLevel == Config.defaultNative.optLevel then
                -2

            else
                native.optLevel

        _ ->
            if native.optLevel == Config.devDefaults.native.optLevel then
                -1

            else
                native.optLevel


{-| Returns the mode the `--debug` and `--optimize` flags select. Both together
are `Prod { debugAllowed = True }`, which `optimizeAndDebugConflict` finds fault
with for some outputs.
-}
getMode : Bool -> Bool -> DesiredMode
getMode debug optimize =
    case ( debug, optimize ) of
        ( True, True ) ->
            Prod { debugAllowed = True }

        ( True, False ) ->
            Debug

        ( False, False ) ->
            Dev

        ( False, True ) ->
            Prod { debugAllowed = False }


{-| Fails with `MakeCannotOptimizeAndDebug` when `optimizeAndDebugConflict` finds
that `--optimize` and `--debug` are both given for an output that does not allow
it.
-}
checkOptimizeAndDebug : Maybe Output -> DesiredMode -> Task Exit.Make ()
checkOptimizeAndDebug maybeOutput desiredMode =
    if optimizeAndDebugConflict maybeOutput desiredMode then
        Task.throw Exit.MakeCannotOptimizeAndDebug

    else
        Task.succeed ()


{-| Tells whether `--optimize` and `--debug` are both given for an output that does
not allow it. Native, MLIR and jar output and `eco run` do: there the pair is an
optimized build that may use `Debug`. For any other output, or with no
`--output`, it is a conflict.
-}
optimizeAndDebugConflict : Maybe Output -> DesiredMode -> Bool
optimizeAndDebugConflict maybeOutput desiredMode =
    case desiredMode of
        Prod { debugAllowed } ->
            debugAllowed && not (shouldUseTypedOpt maybeOutput)

        _ ->
            False


{-| Returns the `SettingsMode` of a build: dev mode for native output, MLIR output and
`eco run` without `--optimize`, and optimized mode otherwise.
-}
settingsMode : Maybe Output -> DesiredMode -> SettingsMode
settingsMode maybeOutput desiredMode =
    case ( desiredMode, maybeOutput ) of
        ( Prod _, _ ) ->
            OptimizedSettings

        ( _, Just (Jar _) ) ->
            OptimizedSettings

        _ ->
            if shouldUseTypedOpt maybeOutput then
                DevSettings

            else
                OptimizedSettings


{-| Returns the settings a mode starts from: `Config.devDefaults` in dev mode and
`Config.default` in optimized mode.
-}
modeDefaults : SettingsMode -> Config.EcoConfig
modeDefaults mode =
    case mode of
        DevSettings ->
            Config.devDefaults

        OptimizedSettings ->
            Config.default


{-| Returns the settings a build starts from: its mode's defaults (`modeDefaults`) with
`incremental` as `incrementalByDefault` has it.
-}
startSettings : Maybe Output -> DesiredMode -> SettingsMode -> Config.EcoConfig
startSettings maybeOutput desiredMode mode =
    let
        defaults : Config.EcoConfig
        defaults =
            modeDefaults mode
    in
    { defaults | incremental = incrementalByDefault maybeOutput desiredMode }


{-| Tells whether a build keeps caches for a later one unless told otherwise. It does
without `--optimize`, and always under `eco run`, since a program is run again and
again. It goes by the flag and not by the `SettingsMode`, because a jar has optimized
settings with or without `--optimize`.
-}
incrementalByDefault : Maybe Output -> DesiredMode -> Bool
incrementalByDefault maybeOutput desiredMode =
    case ( maybeOutput, desiredMode ) of
        ( Just (Run _), _ ) ->
            True

        ( _, Prod _ ) ->
            False

        _ ->
            True


{-| Returns the build dir a mode keeps its build state in, given the build's own.
Optimized mode uses that one, or none. Dev mode uses a `dev` folder inside it:
`eco-stuff/<version>/dev`, or `eco-stuff/<version>/<builddir>/dev`.
`parseBuildDir` refuses `dev` as a `--builddir`, so an optimized build cannot be
given dev mode's folder.
-}
modeBuildDir : SettingsMode -> Maybe String -> Maybe String
modeBuildDir mode maybeBuildDir =
    case ( mode, maybeBuildDir ) of
        ( OptimizedSettings, _ ) ->
            maybeBuildDir

        ( DevSettings, Nothing ) ->
            Just devFolder

        ( DevSettings, Just dir ) ->
            Just (dir ++ "/" ++ devFolder)


{-| The name of dev mode's folder inside the build dir.
-}
devFolder : String
devFolder =
    "dev"


{-| The name of the folder for eco-run's cache of machine code, inside the build dir,
or inside the project's stuff directory when there is no build dir.
-}
jitCacheFolder : String
jitCacheFolder =
    "jit-cache"


{-| Returns what the typed path does about the project's uses of `Debug`: it rejects
them for `--optimize` without `--debug`, and allows them otherwise.
-}
debugPolicy : DesiredMode -> Generate.DebugPolicy
debugPolicy desiredMode =
    case desiredMode of
        Prod { debugAllowed } ->
            if debugAllowed then
                Generate.AllowDebug

            else
                Generate.ForbidDebug

        _ ->
            Generate.AllowDebug


{-| Returns the exposed modules of a package, failing for an application or a
package that exposes nothing.
-}
getExposed : Details.Details -> Task Exit.Make (NE.Nonempty ModuleName.Raw)
getExposed (Details.Details detailsData) =
    case detailsData.outline of
        Details.ValidApp _ ->
            Task.throw Exit.MakeAppNeedsFileNames

        Details.ValidPkg _ exposed _ ->
            case exposed of
                [] ->
                    Task.throw Exit.MakePkgNeedsExposing

                m :: ms ->
                    Task.succeed (NE.Nonempty m ms)



-- ====== BUILD PROJECTS ======


{-| Builds the package's `exposed` modules, writing documentation to the
`maybeDocs` file when one is given.
-}
buildExposed : Reporting.Style -> FilePath -> Maybe String -> Maybe Pkg.Name -> Details.Details -> Maybe FilePath -> FEStats.Handle -> NE.Nonempty ModuleName.Raw -> Task Exit.Make ()
buildExposed style root maybeBuildDir maybeKernelPackage details maybeDocs stats exposed =
    let
        docsGoal : Build.DocsGoal ()
        docsGoal =
            Maybe.unwrap Build.ignoreDocs Build.writeDocs maybeDocs
    in
    FEStats.withPhase stats FEStats.PhaseLocal <|
        (Task.eio Exit.MakeCannotBuild <|
            Build.fromExposed style
                root
                maybeBuildDir
                maybeKernelPackage
                details
                docsGoal
                stats
                exposed
        )


{-| Builds the files at `paths`. With `noCache` the build writes no caches.
`needsTypedOpt` selects the typed path.
-}
buildPaths : Bool -> Reporting.Style -> FilePath -> Maybe String -> Maybe Pkg.Name -> Details.Details -> Bool -> FEStats.Handle -> NE.Nonempty FilePath -> Task Exit.Make Build.Artifacts
buildPaths noCache style root maybeBuildDir maybeKernelPackage details needsTypedOpt stats paths =
    Build.fromPathsWith
        (if noCache then
            Build.OneShot

         else
            Build.WriteCaches
        )
        style
        root
        maybeBuildDir
        maybeKernelPackage
        details
        needsTypedOpt
        stats
        paths
        |> Task.eio Exit.MakeCannotBuild



-- ====== GET MAINS ======


{-| Returns the module names of the roots that define `main`, in root order.
-}
getMains : Build.Artifacts -> List ModuleName.Raw
getMains (Build.Artifacts artifacts) =
    List.filterMap (getMain artifacts.modules) (NE.toList artifacts.roots)


{-| Returns the module name of `root` when it defines `main`.
-}
getMain : List Build.Module -> Build.Root -> Maybe ModuleName.Raw
getMain modules root =
    case root of
        Build.Inside name ->
            if List.any (isMain name) modules then
                Just name

            else
                Nothing

        Build.Outside name _ objs typed ->
            if graphHasMain objs typed then
                Just name

            else
                Nothing


{-| Tells whether `modul` is the module named `targetName` and defines `main`.
-}
isMain : ModuleName.Raw -> Build.Module -> Bool
isMain targetName modul =
    case modul of
        Build.Fresh name _ objs typed ->
            graphHasMain objs typed && name == targetName

        Build.Cached name mainIsDefined _ _ ->
            mainIsDefined && name == targetName



-- ====== HAS ONE MAIN ======


{-| Returns the module name of the only root, failing with
`MakeMultipleFilesIntoHtml` when there are several roots and with `MakeNoMain`
when the one root does not define `main`.
-}
hasOneMain : Build.Artifacts -> Task Exit.Make ModuleName.Raw
hasOneMain (Build.Artifacts artifacts) =
    case artifacts.roots of
        NE.Nonempty root [] ->
            Task.mio Exit.MakeNoMain (Task.succeed <| getMain artifacts.modules root)

        NE.Nonempty _ (_ :: _) ->
            Task.throw Exit.MakeMultipleFilesIntoHtml



-- ====== GET MAINLESS ======


{-| Returns the module names of the roots that do not define `main`, in root
order.
-}
getNoMains : Build.Artifacts -> List ModuleName.Raw
getNoMains (Build.Artifacts artifacts) =
    List.filterMap (getNoMain artifacts.modules) (NE.toList artifacts.roots)


{-| Returns the module name of `root` when it does not define `main`.
-}
getNoMain : List Build.Module -> Build.Root -> Maybe ModuleName.Raw
getNoMain modules root =
    case root of
        Build.Inside name ->
            if List.any (isMain name) modules then
                Nothing

            else
                Just name

        Build.Outside name _ objs typed ->
            if graphHasMain objs typed then
                Nothing

            else
                Just name


{-| Tells whether a module compiled in this build defines `main`, given its
erased graph and, on a typed build, its typed graph.

Either graph having a `main` counts. On the typed path the erased graph is the
stub `Compiler.IR.Optimized.typedPathStub` describes, whose `main` only
records that one exists. That marker is what survives a graph being written and
read back, since the typed graph's codec drops `main`.

-}
graphHasMain : Opt.LocalGraph -> Maybe TMod.TypedModuleArtifact -> Bool
graphHasMain (Opt.LocalGraph maybeMain _ _) maybeTyped =
    case maybeTyped of
        Just typed ->
            let
                (TOpt.LocalGraph data) =
                    typed.typedGraph
            in
            Maybe.isJust maybeMain || Maybe.isJust data.main

        Nothing ->
            Maybe.isJust maybeMain



-- ====== GENERATE ======


{-| Writes `builder` to `target`, creating its directory if needed, and reports
that `names` were written there.
-}
generate : Reporting.Style -> FilePath -> String -> NE.Nonempty ModuleName.Raw -> Task Exit.Make ()
generate style target builder names =
    Task.io
        (Utils.dirCreateDirectoryIfMissing True (Utils.fpTakeDirectory target)
            |> Task.andThen (\_ -> File.writeUtf8 target builder)
            |> Task.andThen (\_ -> Reporting.reportGenerate style names target)
        )



-- ====== TO BUILDER ======


{-| Generates JavaScript for `artifacts` in `desiredMode`, as a string.
`leadingLines` is the number of lines that will come before it in the output
file, which source maps need.
-}
toBuilder : CodeGen.CodeGen -> Bool -> Int -> FilePath -> Maybe String -> Details.Details -> DesiredMode -> Build.Artifacts -> Task Exit.Make String
toBuilder backend withSourceMaps leadingLines root maybeBuildDir details desiredMode artifacts =
    (case desiredMode of
        Debug ->
            Generate.debug backend withSourceMaps leadingLines root maybeBuildDir details artifacts

        Dev ->
            Generate.dev backend withSourceMaps leadingLines root maybeBuildDir details artifacts

        Prod _ ->
            Generate.prod backend withSourceMaps leadingLines root maybeBuildDir details artifacts
    )
        |> Task.map CodeGen.outputToString
        |> Task.mapError Exit.MakeBadGenerate



-- ====== PARSERS ======


{-| The description of the value of `--report`, for help and error messages.
-}
reportType : Parser
reportType =
    Parser
        { singular = "report type"
        , plural = "report types"
        , suggest = \_ -> Task.succeed [ "json" ]
        , examples = \_ -> Task.succeed [ "json" ]
        }


{-| Reads a `--report` value. Only `json` is accepted.
-}
parseReportType : String -> Maybe ReportType
parseReportType string =
    if string == "json" then
        Just Json

    else
        Nothing


{-| The description of the value of `--output`, for help and error messages.
-}
output : Parser
output =
    Parser
        { singular = "output file"
        , plural = "output files"
        , suggest = \_ -> Task.succeed []
        , examples = \_ -> Task.succeed [ "elm.js", "index.html", "output.mlir", "app.jar", "/dev/null" ]
        }


{-| Reads an `--output` value, choosing the output form from the name.

`/dev/null`, `NUL` and `<|null` give `DevNull`. A name ending in `.html`, `.js`,
`.mlir` or `.jar` gives `Html`, `JS`, `MLIR` or `Jar`. A file name that is only
one of those extensions (`.js`, `out/.jar`) and the empty string are rejected,
and every other name gives `ELF`.

-}
parseOutput : String -> Maybe Output
parseOutput name =
    if isDevNull name then
        Just DevNull

    else if List.member (Utils.fpTakeFileName name) [ ".html", ".js", ".mlir", ".jar" ] then
        Nothing

    else if hasExt ".html" name then
        Just (Html name)

    else if hasExt ".js" name then
        Just (JS name)

    else if hasExt ".mlir" name then
        Just (MLIR name)

    else if hasExt ".jar" name then
        Just (Jar name)

    else if String.isEmpty name then
        Nothing

    else
        Just (ELF name)


{-| The description of the value of `--docs`, for help and error messages.
-}
docsFile : Parser
docsFile =
    Parser
        { singular = "json file"
        , plural = "json files"
        , suggest = \_ -> Task.succeed []
        , examples = \_ -> Task.succeed [ "docs.json", "documentation.json" ]
        }


{-| Reads a `--docs` value, accepting a name that ends in `.json`, but not `.json`
alone.
-}
parseDocsFile : String -> Maybe String
parseDocsFile name =
    if hasExt ".json" name then
        Just name

    else
        Nothing


{-| The description of the value of `--exposed-types`, for help and error messages.
-}
exposedTypesFile : Parser
exposedTypesFile =
    Parser
        { singular = "json file"
        , plural = "json files"
        , suggest = \_ -> Task.succeed []
        , examples = \_ -> Task.succeed [ "exposed.json" ]
        }


{-| Reads an `--exposed-types` value, accepting a name that ends in `.json`, but not
`.json` alone.
-}
parseExposedTypesFile : String -> Maybe String
parseExposedTypesFile =
    parseDocsFile


{-| The description of the value of `--builddir`, for help and error messages.
-}
buildDir : Parser
buildDir =
    Parser
        { singular = "build directory"
        , plural = "build directories"
        , suggest = \_ -> Task.succeed []
        , examples = \_ -> Task.succeed [ "TestName", "MyBuild" ]
        }


{-| Reads a `--builddir` value, accepting any non-empty name with no `/` or `\`
other than `dev`, which is dev mode's folder (`modeBuildDir`), and `jit-cache`,
which is the folder of eco-run's cache.
-}
parseBuildDir : String -> Maybe String
parseBuildDir dir =
    if String.isEmpty dir || dir == devFolder || dir == jitCacheFolder then
        Nothing

    else if String.contains "/" dir || String.contains "\\" dir then
        Nothing

    else
        Just dir


{-| The description of the value of `--config`, the path of an eco config file, for
help and error messages.
-}
configFlag : Parser
configFlag =
    Parser
        { singular = "config file"
        , plural = "config files"
        , suggest = \_ -> Task.succeed []
        , examples = \_ -> Task.succeed [ "eco-config.json", "configs/release.json" ]
        }


{-| Reads a `--config` value, accepting any non-empty path.
-}
parseConfig : String -> Maybe String
parseConfig path =
    if String.isEmpty path then
        Nothing

    else
        Just path


{-| Returns `flags` with a flag added for each setting of
`Builder.Eco.Config.subset` that has one, in that order, for `--help` and the
unknown-flag check.
-}
addSettingFlags : Internal.Flags -> Internal.Flags
addSettingFlags flags =
    List.foldl
        (\setting acc ->
            case setting.flag of
                Just cli ->
                    if cli.switch then
                        Internal.FMore acc (Internal.OnOff cli.name cli.help)

                    else
                        Internal.FMore acc (Internal.Flag cli.name (settingParser cli.value setting) cli.help)

                Nothing ->
                    acc
        )
        flags
        EcoConfigLoader.subset


{-| The chomper of the setting flags `addSettingFlags` adds. It gives the change
each flag that is present makes, in the order of `Builder.Eco.Config.subset`.
A switch flag makes the change its setting makes for `1`. A value its setting
does not accept is a flag error, as for any other flag.
-}
settingsChomper : Chomp.Chomper Internal.FlagError (List (Config.EcoConfig -> Config.EcoConfig))
settingsChomper =
    List.foldr
        (\setting acc ->
            case setting.flag of
                Just cli ->
                    let
                        one =
                            if cli.switch then
                                Chomp.chompOnOffFlag cli.name
                                    |> Chomp.map
                                        (\on ->
                                            if on then
                                                setting.parse "1"

                                            else
                                                Nothing
                                        )

                            else
                                Chomp.chompNormalFlag cli.name (settingParser cli.value setting) setting.parse
                    in
                    Chomp.pure (\maybeSet rest -> Maybe.withDefault [] (Maybe.map List.singleton maybeSet) ++ rest)
                        |> Chomp.apply one
                        |> Chomp.apply acc

                Nothing ->
                    acc
        )
        (Chomp.pure [])
        EcoConfigLoader.subset


{-| The one-letter aliases of the `make` flags, for `Chomp.expandShortFlags`:
`-O` for `--opt-level`.
-}
shortFlags : List ( String, String )
shortFlags =
    [ ( "O", "opt-level" ) ]


{-| Returns the description of a setting flag's value, named `value`, for its help and
error messages, which show the setting's example values.
-}
settingParser : String -> EcoConfigLoader.Setting -> Parser
settingParser value setting =
    Parser
        { singular = value
        , plural = value ++ "s"
        , suggest = \_ -> Task.succeed setting.examples
        , examples = \_ -> Task.succeed setting.examples
        }


{-| The description of the value of `--kernel-package`, a package name written
`author/project`, for help and error messages.
-}
kernelPackage : Parser
kernelPackage =
    Parser
        { singular = "kernel package"
        , plural = "kernel packages"
        , suggest = \_ -> Task.succeed []
        , examples = \_ -> Task.succeed [ "eco/compiler" ]
        }


{-| Reads a package name written `author/project`. Any string with exactly one
`/` is accepted; neither part is checked against the rules for package names.
-}
parseKernelPackage : String -> Maybe Pkg.Name
parseKernelPackage str =
    case String.split "/" str of
        [ author, name ] ->
            Just ( author, name )

        _ ->
            Nothing


{-| The description of the value of `--local-package`, written `author/project=path`,
for help and error messages.
-}
localPackage : Parser
localPackage =
    Parser
        { singular = "local package mapping"
        , plural = "local package mappings"
        , suggest = \_ -> Task.succeed []
        , examples = \_ -> Task.succeed [ "eco/kernel=../eco-kernel" ]
        }


{-| Reads a `--local-package` value written `author/project=path` into the
package name and the path.

The string is split at the first `=` only, so the path may itself contain `=`.
The path must not be empty, and the name is read as `parseKernelPackage` reads
it.

-}
parseLocalPackage : String -> Maybe ( Pkg.Name, FilePath )
parseLocalPackage str =
    case String.indexes "=" str of
        eqIndex :: _ ->
            let
                path : FilePath
                path =
                    String.dropLeft (eqIndex + 1) str
            in
            if String.isEmpty path then
                Nothing

            else
                parseKernelPackage (String.left eqIndex str)
                    |> Maybe.map (\pkg -> ( pkg, path ))

        [] ->
            Nothing


{-| Tells whether `path` has the extension `ext` and is more than the extension
alone. A directory counts, so `out/.json` has the extension `.json`.
-}
hasExt : String -> String -> Bool
hasExt ext path =
    Utils.fpTakeExtension path == ext && String.length path > String.length ext


{-| Tells whether `name` is one of the names for a null device.
-}
isDevNull : String -> Bool
isDevNull name =
    name == "/dev/null" || name == "NUL" || name == "<|null"
