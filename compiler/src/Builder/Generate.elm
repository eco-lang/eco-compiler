module Builder.Generate exposing
    ( javascriptBackend
    , dev, debug
    , prod
    , MonoBuildResult, DebugPolicy(..), writeMonoMlirStreaming, writeMonoMlirStreamingBytecode
    )

{-| Turns the artifacts of a finished build into output: JavaScript through a
`CodeGen` backend, or MLIR through monomorphization and the middle end.

A build (`Builder.Build`) leaves each of its own modules either _fresh_,
compiled in this build with its graphs in memory, or _cached_, unchanged since
an earlier build, so that what code generation needs must be read back from
the files that build wrote. Both paths here start the same way: they gather
the modules' graphs, from memory or from disk, and merge them with the
dependencies' graph into one global graph. A module's file that is needed and is
missing, or has another hash than the module's entry in the details records
(BUILD\_006), fails generation with `GenerateCannotLoadArtifacts`, which names the
module. The caller then builds again without the entry
(`Builder.Deps.Details.withoutStale`).

The JavaScript path (`dev`, `debug`, `prod`) works on the untyped optimized
graph. It reads each cached module's `.eco` file on a thread of its own, finds
the `main` of each root, picks a `Mode` and hands everything to the backend.

The MLIR path (`writeMonoMlirStreaming`, `writeMonoMlirStreamingBytecode`)
works on the typed graph. It runs the steps of `Compiler.Pipeline.Steps` and
the checks that module offers between them, times the phases for
`Builder.Eco.FEStats`, and generates the MLIR with
`Compiler.GenerateMlir.Backend`. It also writes the reports the configuration
asks for. A _census_ is a report on the program, or on what a pass did or would
do to it, and most censuses are lines on stderr. A _dump_ is a report written to
a file that a setting names. Much of this file's length is the rendering of
census lines.

The MLIR path is written to keep peak memory low. Cached modules' typed data is
read and merged one `.ecot` file at a time. The work is cut into steps chained
with `Task.andThen`, many of them top-level functions, so that a step's input
graph can be collected once nothing later needs it.

A build that keeps caches also keeps its bytecode, and one after it that finds the
program unchanged writes that and stops (`Compiler.Pipeline.KeptOutput`): before it
loads anything when no input changed (`lookForKept`), and else after the solver's
work loop (`monomorphizeWithState`).


# Code Generation Backends

@docs javascriptBackend


# Development Builds

@docs dev, debug


# Production Builds

@docs prod


# Native MLIR Streaming

@docs MonoBuildResult, DebugPolicy, writeMonoMlirStreaming, writeMonoMlirStreamingBytecode

-}

import Array
import Builder.Build as Build
import Builder.Deps.Details as Details
import Builder.Eco.FEStats as FEStats
import Builder.Eco.IncrementalStats as IncrementalStats
import Builder.Elm.Outline as Outline
import Builder.File as File
import Builder.GraphAssembly as GA
import Builder.MovedModule as MovedModule
import Builder.Reporting.Exit as Exit
import Builder.Stuff as Stuff
import Bytes exposing (Bytes)
import Bytes.Decode
import Bytes.Encode
import Compiler.Config as Config
import Compiler.Core.Name as N exposing (Name)
import Compiler.Docs.Type.Extract as Extract
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.Facts.Assemble as Assemble
import Compiler.Facts.Files as FactFiles
import Compiler.Facts.Gather as Gather
import Compiler.Facts.IndexFile as IndexFile
import Compiler.Facts.GivenRows as GivenRows
import Compiler.Facts.Load as Load
import Compiler.Facts.Mode as FactsMode
import Compiler.Facts.PartialRun as PartialRun
import Compiler.Facts.Parts as FactParts
import Compiler.Facts.PredictRun as PredictRun
import Compiler.Facts.Sound as FactsSound
import Compiler.Facts.UnitFile as UnitFile
import Compiler.GenerateJs as JavaScript
import Compiler.GenerateJs.CodeGen as CodeGen
import Compiler.GenerateJs.Mode as Mode
import Compiler.GenerateMlir.Backend as MLIR
import Compiler.GenerateMlir.Names as MLIRNames
import Compiler.GenerateMlir.NamesDump as NamesDump
import Compiler.GenerateMlir.Slices as Slices
import Compiler.GenerateMlir.Store as Store
import Compiler.GenerateMlir.StoreSweep as StoreSweep
import Compiler.IR.Canonical.Interface as I
import Compiler.IR.Kernel.Chunk as Chunk
import Compiler.IR.Mono as Mono
import Compiler.IR.Mono.Registry as Registry
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.IR.Optimized as Opt
import Compiler.IR.Typed.ModuleArtifact as TMod
import Compiler.IR.Typed.ModuleFile as ModuleFile
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.MonoOpt.Borrow as Borrow
import Compiler.MonoOpt.CafCensus as CafCensus
import Compiler.MonoOpt.CafDedupeRun as CafDedupeRun
import Compiler.MonoOpt.CafHoist as CafHoist
import Compiler.MonoOpt.Cse as MonoCse
import Compiler.MonoOpt.CseCensus as CseCensus
import Compiler.MonoOpt.GenCallCensus as GenCallCensus
import Compiler.MonoOpt.GlobalOptimize as MonoGlobalOptimize
import Compiler.MonoOpt.InlineCensus as InlineCensus
import Compiler.MonoOpt.InlineRun as InlineRun
import Compiler.MonoOpt.InlineSimplify as MonoInlineSimplify
import Compiler.MonoOpt.ListCombinatorsRun as ListCombinatorsRun
import Compiler.MonoOpt.ListTemplateRun as ListTemplateRun
import Compiler.Monomorphize.Diff as MonoDiff
import Compiler.Monomorphize.LambdaFacts as LambdaFacts
import Compiler.Monomorphize.Prune as Prune
import Compiler.Monomorphize.Solver.Engine as Engine
import Compiler.Monomorphize.Solver.DefFacts as DefFacts
import Compiler.Monomorphize.Solver.Monomorphize as MonoSolver
import Compiler.Monomorphize.Solver.SpecState as SpecState
import Compiler.Monomorphize.Subst.Monomorphize as Monomorphize
import Compiler.Nitpick.Debug as Nitpick
import Compiler.Pipeline.KeptOutput as KeptOutput
import Compiler.Pipeline.StageDump as StageDump
import Compiler.Pipeline.Bodies as Bodies
import Compiler.Pipeline.Steps as Steps
import Compiler.PreMono.AliasForward as AliasForward
import Compiler.PreMono.AssignMVarIds as AssignMVarIds
import Compiler.PreMono.EntryPrep as EntryPrep
import Compiler.PreMono.EtaExpand as EtaExpand
import Compiler.PreMono.InlineSimplify as InlineSimplify
import Compiler.PreMono.LiftClosedArgs as LiftClosedArgs
import Data.Map
import Data.NonEmptyList as NE
import Dict exposing (Dict)
import System.Crash exposing (crash)
import System.IO exposing (FilePath, MVar)
import Task exposing (Task)
import Time
import Utils.Bytes.Decode as BD
import Utils.Main as Utils
import Utils.Task.Extra as Task



-- ====== BACKENDS ======


{-| The JavaScript code generation backend (`Compiler.GenerateJs`).
-}
javascriptBackend : CodeGen.CodeGen
javascriptBackend =
    JavaScript.backend



-- ====== GENERATORS ======


{-| Generates output in development mode with the types of every module attached,
as `Mode.Dev (Just types)`.

The types come from the dependency interfaces, the fresh modules' interfaces,
and each cached module's interface, which is read from its `.eci` file when the
build did not load it. Source files are read for source maps only when
`withSourceMaps` is set.

-}
debug : CodeGen.CodeGen -> Bool -> Int -> FilePath -> Maybe String -> Details.Details -> Build.Artifacts -> Task Exit.Generate CodeGen.Output
debug backend withSourceMaps leadingLines root maybeBuildDir details (Build.Artifacts artifacts) =
    loadObjects root maybeBuildDir details artifacts.kernels artifacts.modules
        |> Task.andThen (loadTypesAndFinalize root maybeBuildDir artifacts.deps artifacts.modules)
        |> Task.andThen (generateDebugOutput backend withSourceMaps leadingLines root artifacts.pkg artifacts.roots)


{-| Loads the types of every module, then waits for the object graphs `loading` is
reading, and returns both.
-}
loadTypesAndFinalize : FilePath -> Maybe String -> Data.Map.Dict String ModuleName.Canonical I.DependencyInterface -> List Build.Module -> LoadingObjects -> Task Exit.Generate ( Objects, Extract.Types )
loadTypesAndFinalize root maybeBuildDir ifaces modules loading =
    loadTypes root maybeBuildDir ifaces modules
        |> Task.andThen (finalizeObjectsWithTypes loading)


{-| Waits for the object graphs `loading` is reading and pairs them with `types`.
-}
finalizeObjectsWithTypes : LoadingObjects -> Extract.Types -> Task Exit.Generate ( Objects, Extract.Types )
finalizeObjectsWithTypes loading types =
    finalizeObjects loading
        |> Task.map (\objects -> ( objects, types ))


{-| Generates debug-mode output from the loaded objects and types.
-}
generateDebugOutput : CodeGen.CodeGen -> Bool -> Int -> FilePath -> Pkg.Name -> NE.Nonempty Build.Root -> ( Objects, Extract.Types ) -> Task Exit.Generate CodeGen.Output
generateDebugOutput backend withSourceMaps leadingLines root pkg roots ( objects, types ) =
    let
        mode =
            Mode.Dev (Just types)

        graph =
            objectsToGlobalGraph objects

        mains =
            gatherMains pkg objects roots
    in
    prepareSourceMaps withSourceMaps root
        |> Task.map (generateWithBackend backend leadingLines mode graph mains)


{-| Runs `backend` on the merged graph and the roots' `main` values.
-}
generateWithBackend : CodeGen.CodeGen -> Int -> Mode.Mode -> Opt.GlobalGraph -> Data.Map.Dict String ModuleName.Canonical Opt.Main -> CodeGen.SourceMaps -> CodeGen.Output
generateWithBackend backend leadingLines mode graph mains sourceMaps =
    backend
        { sourceMaps = sourceMaps
        , leadingLines = leadingLines
        , mode = mode
        , graph = graph
        , mains = mains
        }


{-| Generates output in development mode, as `Mode.Dev Nothing`. Source files are
read for source maps only when `withSourceMaps` is set.
-}
dev : CodeGen.CodeGen -> Bool -> Int -> FilePath -> Maybe String -> Details.Details -> Build.Artifacts -> Task Exit.Generate CodeGen.Output
dev backend withSourceMaps leadingLines root maybeBuildDir details (Build.Artifacts artifacts) =
    loadObjects root maybeBuildDir details artifacts.kernels artifacts.modules
        |> Task.andThen finalizeObjects
        |> Task.andThen (generateDevOutput backend withSourceMaps leadingLines root artifacts.pkg artifacts.roots)


{-| Generates development-mode output from the loaded objects.
-}
generateDevOutput : CodeGen.CodeGen -> Bool -> Int -> FilePath -> Pkg.Name -> NE.Nonempty Build.Root -> Objects -> Task Exit.Generate CodeGen.Output
generateDevOutput backend withSourceMaps leadingLines root pkg roots objects =
    let
        mode =
            Mode.Dev Nothing

        graph =
            objectsToGlobalGraph objects

        mains =
            gatherMains pkg objects roots
    in
    prepareSourceMaps withSourceMaps root
        |> Task.map (generateWithBackend backend leadingLines mode graph mains)


{-| Generates output in production mode, with record field names shortened
(`Mode.Prod`).

Fails with `GenerateCannotOptimizeDebugValues`, naming the modules, when any of
the build's own modules uses `Debug`. Dependency packages are not checked.

-}
prod : CodeGen.CodeGen -> Bool -> Int -> FilePath -> Maybe String -> Details.Details -> Build.Artifacts -> Task Exit.Generate CodeGen.Output
prod backend withSourceMaps leadingLines root maybeBuildDir details (Build.Artifacts artifacts) =
    loadObjects root maybeBuildDir details artifacts.kernels artifacts.modules
        |> Task.andThen finalizeObjects
        |> Task.andThen (checkDebugAndGenerate backend withSourceMaps leadingLines root artifacts.pkg artifacts.roots)


{-| Fails if any of the build's own modules uses `Debug`, and otherwise generates
production-mode output.
-}
checkDebugAndGenerate : CodeGen.CodeGen -> Bool -> Int -> FilePath -> Pkg.Name -> NE.Nonempty Build.Root -> Objects -> Task Exit.Generate CodeGen.Output
checkDebugAndGenerate backend withSourceMaps leadingLines root pkg roots objects =
    checkForDebugUses objects
        |> Task.andThen (\_ -> generateProdOutput backend withSourceMaps leadingLines root pkg roots objects)


{-| Generates production-mode output from the loaded objects, with field names
shortened across the whole merged graph.
-}
generateProdOutput : CodeGen.CodeGen -> Bool -> Int -> FilePath -> Pkg.Name -> NE.Nonempty Build.Root -> Objects -> Task Exit.Generate CodeGen.Output
generateProdOutput backend withSourceMaps leadingLines root pkg roots objects =
    let
        graph =
            objectsToGlobalGraph objects

        mode =
            Mode.Prod (Mode.shortenFieldNames graph)

        mains =
            gatherMains pkg objects roots
    in
    prepareSourceMaps withSourceMaps root
        |> Task.map (generateWithBackend backend leadingLines mode graph mains)


{-| Reads the source files that `Builder.Elm.Outline.getAllModulePaths` finds for the
project at `root` when `withSourceMaps` is set, and returns `NoSourceMaps`
otherwise.
-}
prepareSourceMaps : Bool -> FilePath -> Task Exit.Generate CodeGen.SourceMaps
prepareSourceMaps withSourceMaps root =
    if withSourceMaps then
        Outline.getAllModulePaths root
            |> Task.andThen (Utils.mapTraverse ModuleName.toComparableCanonical File.readUtf8)
            |> Task.map CodeGen.SourceMaps
            |> Task.io

    else
        Task.succeed CodeGen.NoSourceMaps



-- ====== CHECK FOR DEBUG ======


{-| Fails with `GenerateCannotOptimizeDebugValues`, naming every one of the
build's own modules that uses `Debug` (`Compiler.Nitpick.Debug.hasDebugUses`),
and succeeds when none does.
-}
checkForDebugUses : Objects -> Task Exit.Generate ()
checkForDebugUses (Objects _ locals) =
    case Dict.keys (Dict.filter (\_ -> Nitpick.hasDebugUses) locals) of
        [] ->
            Task.succeed ()

        m :: ms ->
            Task.throw (Exit.GenerateCannotOptimizeDebugValues m ms)



-- ====== GATHER MAINS ======


{-| Returns the `main` of every root that has one, keyed by its canonical module name.
-}
gatherMains : Pkg.Name -> Objects -> NE.Nonempty Build.Root -> Data.Map.Dict String ModuleName.Canonical Opt.Main
gatherMains pkg (Objects _ locals) roots =
    Data.Map.fromList ModuleName.toComparableCanonical (List.filterMap (lookupMain pkg locals) (NE.toList roots))


{-| Returns the canonical name and `main` of `root`'s module, or `Nothing` when it
has no `main` or, for an inside root, is not among `locals`.
-}
lookupMain : Pkg.Name -> Dict ModuleName.Raw Opt.LocalGraph -> Build.Root -> Maybe ( ModuleName.Canonical, Opt.Main )
lookupMain pkg locals root =
    let
        toPair : N.Name -> Opt.LocalGraph -> Maybe ( ModuleName.Canonical, Opt.Main )
        toPair name (Opt.LocalGraph maybeMain _ _) =
            Maybe.map (Tuple.pair (ModuleName.Canonical pkg name)) maybeMain
    in
    case root of
        Build.Inside name ->
            Dict.get name locals |> Maybe.andThen (toPair name)

        Build.Outside name _ g _ ->
            toPair name g



-- ====== LOADING OBJECTS ======


{-| The object graphs JavaScript generation needs, some of them still being read: an
MVar with the dependencies' graph, which the project details hold already; the
code of the project's own kernel modules (`Build.ArtifactsData`'s `kernels`); an
MVar for each cached module's local graph, filled when its read ends; and the
fresh modules' graphs. `Nothing` in an MVar means there is no graph to be had.
-}
type LoadingObjects
    = LoadingObjects (MVar (Maybe Opt.GlobalGraph)) (List ( ModuleName.Raw, List Chunk.Chunk )) (Dict ModuleName.Raw (MVar (Maybe Opt.LocalGraph))) (Dict ModuleName.Raw Opt.LocalGraph)


{-| Starts reading every cached module's `.eco` file and returns without waiting for
the reads to end. `kernels` are the project's own kernel modules, which
`finalizeObjects` adds to the dependencies' graph.
-}
loadObjects : FilePath -> Maybe String -> Details.Details -> List ( ModuleName.Raw, List Chunk.Chunk ) -> List Build.Module -> Task Exit.Generate LoadingObjects
loadObjects root maybeBuildDir details kernels modules =
    Task.io
        (Details.loadObjects details
            |> Task.andThen (loadModuleObjects root maybeBuildDir kernels modules)
        )


{-| Returns the loading state for `modules`: the fresh modules' graphs as they are,
and for each cached module an MVar that a forked read of its `.eco` file fills.
`mvar` is the dependencies' graph.
-}
loadModuleObjects : FilePath -> Maybe String -> List ( ModuleName.Raw, List Chunk.Chunk ) -> List Build.Module -> MVar (Maybe Opt.GlobalGraph) -> Task Never LoadingObjects
loadModuleObjects root maybeBuildDir kernels modules mvar =
    let
        partitionModules : List Build.Module -> ( List ( ModuleName.Raw, Opt.LocalGraph ), List Build.Module ) -> ( List ( ModuleName.Raw, Opt.LocalGraph ), List Build.Module )
        partitionModules mods ( freshAcc, cachedAcc ) =
            case mods of
                [] ->
                    ( freshAcc, cachedAcc )

                modul :: rest ->
                    case modul of
                        Build.Fresh name _ graph _ ->
                            partitionModules rest ( ( name, graph ) :: freshAcc, cachedAcc )

                        Build.Cached _ _ _ _ ->
                            partitionModules rest ( freshAcc, modul :: cachedAcc )

        ( freshPairs, needLoading ) =
            partitionModules modules ( [], [] )

        freshDict =
            Dict.fromList freshPairs
    in
    Utils.listTraverse (loadCachedObject root maybeBuildDir) needLoading
        |> Task.map (\mvars -> LoadingObjects mvar kernels (Dict.fromList mvars) freshDict)


{-| Returns a cached module's name with an MVar that a forked thread fills from its
`.eco` file. Given a fresh module, which the caller has already set aside, it
returns a filled MVar holding an empty graph.
-}
loadCachedObject : FilePath -> Maybe String -> Build.Module -> Task Never ( ModuleName.Raw, MVar (Maybe Opt.LocalGraph) )
loadCachedObject root maybeBuildDir modul =
    case modul of
        Build.Cached name _ recorded _ ->
            Utils.newEmptyMVar
                |> Task.andThen (forkLoadCachedObject root maybeBuildDir name recorded)

        Build.Fresh name _ _ _ ->
            Utils.newMVar (Utils.maybeEncoder Opt.localGraphEncoder) (Just (Opt.LocalGraph Nothing Data.Map.empty Dict.empty))
                |> Task.map (\mv -> ( name, mv ))


{-| Forks a thread that fills `mvar` from module `name`'s `.eco` file, which must have the
hash `recorded`, and returns the name and `mvar` without waiting for it.
-}
forkLoadCachedObject : FilePath -> Maybe String -> ModuleName.Raw -> String -> MVar (Maybe Opt.LocalGraph) -> Task Never ( ModuleName.Raw, MVar (Maybe Opt.LocalGraph) )
forkLoadCachedObject root maybeBuildDir name recorded mvar =
    Utils.forkIO (readAndStoreCachedObject root maybeBuildDir name recorded mvar)
        |> Task.map (\_ -> ( name, mvar ))


{-| Reads module `name`'s `.eco` file into `mvar`, storing `Nothing` when it is
missing, has another hash than `recorded` or cannot be decoded.
-}
readAndStoreCachedObject : FilePath -> Maybe String -> ModuleName.Raw -> String -> MVar (Maybe Opt.LocalGraph) -> Task Never ()
readAndStoreCachedObject root maybeBuildDir name recorded mvar =
    File.readRecorded recorded Opt.localGraphDecoder (Stuff.ecoWithBuildDir root maybeBuildDir name)
        |> Task.andThen (Utils.putMVar (Utils.maybeEncoder Opt.localGraphEncoder) mvar)



-- ====== FINALIZE OBJECTS ======


{-| Every object graph JavaScript generation needs: the dependencies' global
graph, and the local graph of each of the build's own modules, by name.
-}
type Objects
    = Objects Opt.GlobalGraph (Dict ModuleName.Raw Opt.LocalGraph)


{-| Waits for the graphs in `LoadingObjects`, failing with
`GenerateCannotLoadArtifacts` when any of them could not be read. The project's
own kernel modules are added to the dependencies' graph, each as
`GA.addOptKernel` adds a package's kernel module.
-}
finalizeObjects : LoadingObjects -> Task Exit.Generate Objects
finalizeObjects (LoadingObjects mvar kernels mvars freshModules) =
    Task.eio identity
        (Utils.takeMVar (BD.maybe Opt.globalGraphDecoder) mvar
            |> Task.map (Maybe.map (addLocalKernels kernels))
            |> Task.andThen (collectLocalObjects mvars freshModules)
        )


{-| Adds the project's own kernel modules to `graph`.
-}
addLocalKernels : List ( ModuleName.Raw, List Chunk.Chunk ) -> Opt.GlobalGraph -> Opt.GlobalGraph
addLocalKernels kernels graph =
    List.foldl (\( name, chunks ) -> GA.addOptKernel name chunks) graph kernels


{-| Waits for each cached module's graph and combines them with `freshModules` and
the dependencies' graph.
-}
collectLocalObjects : Dict ModuleName.Raw (MVar (Maybe Opt.LocalGraph)) -> Dict ModuleName.Raw Opt.LocalGraph -> Maybe Opt.GlobalGraph -> Task Never (Result Exit.Generate Objects)
collectLocalObjects mvars freshModules globalResult =
    Utils.dictTraverse (Utils.takeMVar (BD.maybe Opt.localGraphDecoder)) mvars
        |> Task.map (combineGlobalAndLocalObjects globalResult freshModules)


{-| Returns the objects when the dependencies' graph and every cached module's
graph were read, and `GenerateCannotLoadArtifacts` otherwise.
-}
combineGlobalAndLocalObjects : Maybe Opt.GlobalGraph -> Dict ModuleName.Raw Opt.LocalGraph -> Dict ModuleName.Raw (Maybe Opt.LocalGraph) -> Result Exit.Generate Objects
combineGlobalAndLocalObjects globalResult freshModules cachedResults =
    case ( globalResult, Utils.dictSequenceMaybe cachedResults ) of
        ( Just globals, Just cachedLocals ) ->
            Ok (Objects globals (Dict.union cachedLocals freshModules))

        _ ->
            Err (Exit.GenerateCannotLoadArtifacts (Dict.keys (Dict.filter (\_ graph -> not (isJust graph)) cachedResults)))


{-| Merges every local graph into the dependencies' graph. Where a module and the
dependencies' graph hold a node for the same global, the module's node is kept.
-}
objectsToGlobalGraph : Objects -> Opt.GlobalGraph
objectsToGlobalGraph (Objects globals locals) =
    Dict.foldr (\_ -> GA.addOptLocalGraph) globals locals



-- ====== LOAD TYPES ======


{-| Returns the types of every module: those of the dependency interfaces
`ifaces`, of the fresh modules' interfaces, and of each cached module's
interface. Fails with `GenerateCannotLoadArtifacts` when a cached module's
interface is corrupt or its `.eci` file cannot be read or is not the recorded one.
-}
loadTypes : FilePath -> Maybe String -> Data.Map.Dict String ModuleName.Canonical I.DependencyInterface -> List Build.Module -> Task Exit.Generate Extract.Types
loadTypes root maybeBuildDir ifaces modules =
    let
        partitionTypes : List Build.Module -> ( List Extract.Types, List Build.Module ) -> ( List Extract.Types, List Build.Module )
        partitionTypes mods ( freshAcc, cachedAcc ) =
            case mods of
                [] ->
                    ( freshAcc, cachedAcc )

                modul :: rest ->
                    case modul of
                        Build.Fresh name iface _ _ ->
                            partitionTypes rest ( Extract.fromInterface name iface :: freshAcc, cachedAcc )

                        Build.Cached _ _ _ _ ->
                            partitionTypes rest ( freshAcc, modul :: cachedAcc )

        ( freshTypes, needLoading ) =
            partitionTypes modules ( [], [] )
    in
    Task.eio identity
        (Utils.listTraverse (loadTypesFromCached root maybeBuildDir) needLoading
            |> Task.andThen (collectAndMergeTypes ifaces freshTypes)
        )


{-| Waits for each cached module's types and merges them with `freshTypes` and the
types of the dependency interfaces `ifaces`.
-}
collectAndMergeTypes : Data.Map.Dict String ModuleName.Canonical I.DependencyInterface -> List Extract.Types -> List ( ModuleName.Raw, MVar (Maybe Extract.Types) ) -> Task Never (Result Exit.Generate Extract.Types)
collectAndMergeTypes ifaces freshTypes mvars =
    let
        foreigns : Extract.Types
        foreigns =
            Extract.mergeMany (Data.Map.values (Data.Map.map Extract.fromDependencyInterface ifaces))
    in
    Utils.listTraverse (\( name, mvar ) -> Utils.takeMVar (BD.maybe Extract.typesDecoder) mvar |> Task.map (Tuple.pair name)) mvars
        |> Task.map (mergeLoadedTypes foreigns freshTypes)


{-| Merges `foreigns`, `freshTypes` and the cached modules' types, or fails with
`GenerateCannotLoadArtifacts` when any cached module's types are missing.
-}
mergeLoadedTypes : Extract.Types -> List Extract.Types -> List ( ModuleName.Raw, Maybe Extract.Types ) -> Result Exit.Generate Extract.Types
mergeLoadedTypes foreigns freshTypes cachedResults =
    case Utils.sequenceListMaybe (List.map Tuple.second cachedResults) of
        Just ts ->
            Ok (Extract.merge foreigns (Extract.mergeMany (freshTypes ++ ts)))

        Nothing ->
            Err (Exit.GenerateCannotLoadArtifacts (List.map Tuple.first (List.filter (\( _, types ) -> not (isJust types)) cachedResults)))


{-| Returns a cached module's name with an MVar that holds its types or will hold them, depending on
what the build did with its interface (`handleCachedInterfaceForTypes`). Given a
fresh module, which the caller has already set aside, it returns the types of its
interface.
-}
loadTypesFromCached : FilePath -> Maybe String -> Build.Module -> Task Never ( ModuleName.Raw, MVar (Maybe Extract.Types) )
loadTypesFromCached root maybeBuildDir modul =
    case modul of
        Build.Cached name _ _ ciMVar ->
            Utils.readMVar Build.cachedInterfaceDecoder ciMVar
                |> Task.andThen (handleCachedInterfaceForTypes root maybeBuildDir name)
                |> Task.map (Tuple.pair name)

        Build.Fresh name iface _ _ ->
            Utils.newMVar (Utils.maybeEncoder Extract.typesEncoder) (Just (Extract.fromInterface name iface))
                |> Task.map (Tuple.pair name)


{-| Returns an MVar for module `name`'s types, according to what the build did with
its interface. `Unneeded` forks a read of its `.eci` file, `Loaded` uses the
interface in hand, and `Corrupted` gives `Nothing`, which fails generation
later.
-}
handleCachedInterfaceForTypes : FilePath -> Maybe String -> ModuleName.Raw -> Build.CachedInterface -> Task Never (MVar (Maybe Extract.Types))
handleCachedInterfaceForTypes root maybeBuildDir name cachedInterface =
    case cachedInterface of
        Build.Unneeded recorded ->
            Utils.newEmptyMVar
                |> Task.andThen (forkLoadInterfaceTypes root maybeBuildDir name recorded)

        Build.Loaded iface ->
            Utils.newMVar (Utils.maybeEncoder Extract.typesEncoder) (Just (Extract.fromInterface name iface))

        Build.Corrupted ->
            Utils.newMVar (Utils.maybeEncoder Extract.typesEncoder) Nothing


{-| Forks a thread that fills `mvar` from module `name`'s `.eci` file, which must have
the hash `recorded`, and returns `mvar` without waiting for it.
-}
forkLoadInterfaceTypes : FilePath -> Maybe String -> ModuleName.Raw -> String -> MVar (Maybe Extract.Types) -> Task Never (MVar (Maybe Extract.Types))
forkLoadInterfaceTypes root maybeBuildDir name recorded mvar =
    Utils.forkIO (loadAndStoreInterfaceTypes root maybeBuildDir name recorded mvar)
        |> Task.map (\_ -> mvar)


{-| Reads module `name`'s `.eci` file and stores its types in `mvar`, or `Nothing`
when it is missing, has another hash than `recorded` or cannot be decoded.
-}
loadAndStoreInterfaceTypes : FilePath -> Maybe String -> ModuleName.Raw -> String -> MVar (Maybe Extract.Types) -> Task Never ()
loadAndStoreInterfaceTypes root maybeBuildDir name recorded mvar =
    File.readRecorded recorded I.interfaceDecoder (Stuff.eciWithBuildDir root maybeBuildDir name)
        |> Task.andThen (\maybeIface -> Utils.putMVar (Utils.maybeEncoder Extract.typesEncoder) mvar (Maybe.map (Extract.fromInterface name) maybeIface))



-- ====== TYPED OBJECTS LOADING ======


{-| The typed inputs to the MLIR path before they are merged.

It holds an MVar for the dependencies' typed artifacts, whose `Err` lists the
files that could not be read; the names of the modules whose `.ecot` file must
be read, each with the hash that the file must have; the typed data of the fresh modules already in memory; and the root
and build directory those files are under.

-}
type TypedLoadingObjects
    = TypedLoadingObjects (MVar (Result (List FilePath) Details.PackageTypedArtifacts)) (List ( ModuleName.Raw, String )) (Dict ModuleName.Raw ModuleTyped) FilePath (Maybe String)


{-| Starts reading the dependencies' typed artifacts and sorts `modules` into those
whose typed data is in memory and those whose `.ecot` file must be read. It
reads no `.ecot` file itself.
-}
loadTypedObjects : FilePath -> Maybe String -> List ( Pkg.Name, FilePath ) -> Details.Details -> List Build.Module -> Task Exit.Generate TypedLoadingObjects
loadTypedObjects root maybeBuildDir localPackages details modules =
    Task.io
        (Details.loadTypedObjects localPackages details
            |> Task.andThen (loadTypedModuleObjects root maybeBuildDir modules)
        )


{-| Returns the typed loading state for `modules`. A fresh module that carries
its typed graph and type env is kept in memory; every other module is listed to
be read from its `.ecot` file. A fresh module without them has no such file, and
the empty hash that it gets is that of none.
-}
loadTypedModuleObjects : FilePath -> Maybe String -> List Build.Module -> MVar (Result (List FilePath) Details.PackageTypedArtifacts) -> Task Never TypedLoadingObjects
loadTypedModuleObjects root maybeBuildDir modules mvar =
    let
        partition : List Build.Module -> ( List ( ModuleName.Raw, ModuleTyped ), List ( ModuleName.Raw, String ) ) -> ( List ( ModuleName.Raw, ModuleTyped ), List ( ModuleName.Raw, String ) )
        partition mods acc =
            case mods of
                [] ->
                    acc

                modul :: rest ->
                    case modul of
                        Build.Fresh name _ _ (Just typed) ->
                            let
                                ( fresh, cached ) =
                                    acc
                            in
                            partition rest
                                ( ( name, { graph = typed.typedGraph, env = typed.typeEnv, encoded = typed.encoded } ) :: fresh
                                , cached
                                )

                        Build.Fresh name _ _ Nothing ->
                            let
                                ( fresh, cached ) =
                                    acc
                            in
                            partition rest
                                ( fresh
                                , ( name, "" ) :: cached
                                )

                        Build.Cached name _ recorded _ ->
                            let
                                ( fresh, cached ) =
                                    acc
                            in
                            partition rest
                                ( fresh
                                , ( name, recorded ) :: cached
                                )

        ( freshPairs, cachedNames ) =
            partition modules ( [], [] )

        freshDict =
            Dict.fromList freshPairs
    in
    Task.succeed (TypedLoadingObjects mvar cachedNames freshDict root maybeBuildDir)



-- ====== FINALIZE TYPED OBJECTS ======


{-| One module's typed graph and type env, with the bytes of its `.ecot` file if the build
has made them (`Build.TypedModule`).
-}
type alias ModuleTyped =
    { graph : TOpt.LocalGraph Name
    , env : TypeEnv.ModuleTypeEnv
    , encoded : Maybe Bytes
    }


{-| The typed global graph and the global type env, with the build's modules and the
dependencies merged in. The graph has its repeated types marked as shared, for id
assignment. `artefacts` holds the hashes of what they were read from.
-}
type MergedTypedData
    = MergedTypedData (TOpt.GlobalGraph SharedType.Var) TypeEnv.GlobalTypeEnv Artefacts


{-| The hash of all the packages (`TypedArtifacts.programHash`), and that of the `.ecot` file of
each of the project's modules, by `DefFacts.moduleKey`. `modules` is empty unless
the build keeps a state file.
-}
type alias Artefacts =
    { packages : String
    , modules : Dict String String
    }


{-| The hash of the artefact a module was read from (`DefFacts.Source`), empty for
a module of the project `pkg` that was not read from one.
-}
artefactOf : Pkg.Name -> Artefacts -> String -> String
artefactOf ( author, project ) artefacts key =
    case Dict.get key artefacts.modules of
        Just hash ->
            hash

        Nothing ->
            if String.startsWith (author ++ "/" ++ project ++ "/") key then
                ""

            else
                artefacts.packages


{-| Waits for the dependencies' typed artifacts, then merges every module's typed
graph and type env into them.

Cached modules are read from their `.ecot` files and merged one at a time. Fails
with `GenerateCannotLoadPackageArtifacts` when a dependency's typed artifacts
could not be read, and with `GenerateCannotLoadArtifacts` when an `.ecot` file
could not or is not the recorded one. `hashed`, `stubCheck` and `encoded` are as in
`streamLoadAndMerge`. With `stubCheck` it writes how many modules were checked.

-}
finalizeAndMergeTypedObjects : { hashed : Bool, stubCheck : Bool } -> Dict ModuleName.Raw Bytes -> TypedLoadingObjects -> Task Exit.Generate MergedTypedData
finalizeAndMergeTypedObjects how encoded (TypedLoadingObjects mvar cachedModulesList freshModules root maybeBuildDir) =
    Task.eio identity
        (Utils.takeMVar (BD.result (BD.list BD.string) Details.packageTypedArtifactsDecoder) mvar
            |> Task.andThen (streamLoadAndMerge how encoded cachedModulesList freshModules root maybeBuildDir)
        )
        |> Task.andThen
            (\merged ->
                if how.stubCheck then
                    Task.io (System.IO.writeLn System.IO.stderr ("STUBS checked=" ++ String.fromInt (List.length cachedModulesList + Dict.size freshModules) ++ " compiled=" ++ String.fromInt (Dict.size freshModules)))
                        |> Task.map (\_ -> merged)

                else
                    Task.succeed merged
            )


{-| Merges the fresh modules' typed data into the dependencies' typed artifacts,
then the cached modules' data one `.ecot` file at a time.

A fresh module's data is encoded as its `.ecot` file would be and read back, so that
its types are shared like those of a cached module, and the rest of the build gets
the same graph whether a module was compiled now or before (ECOT\_001). The bytes are
those that the build wrote to the file, and are made here for a module of which it wrote
none (`encodeTyped`). `encoded` has those that `lookForKept` had already, and with
`hashed` their hashes are returned. With `stubCheck` the stub of each module is compared
with its bodies, and the build stops at one that differs.

When the dependencies' artifacts are an `Err`, fails with
`GenerateCannotLoadPackageArtifacts` naming the unreadable files.

-}
streamLoadAndMerge :
    { hashed : Bool, stubCheck : Bool }
    -> Dict ModuleName.Raw Bytes
    -> List ( ModuleName.Raw, String )
    -> Dict ModuleName.Raw ModuleTyped
    -> FilePath
    -> Maybe String
    -> Result (List FilePath) Details.PackageTypedArtifacts
    -> Task Never (Result Exit.Generate MergedTypedData)
streamLoadAndMerge how encoded cachedNames freshModules root maybeBuildDir loadedGlobalArtifacts =
    case loadedGlobalArtifacts of
        Err unreadablePaths ->
            Task.succeed (Err (Exit.GenerateCannotLoadPackageArtifacts unreadablePaths))

        Ok globalArtifacts ->
            let
                ( mergedGraph, mergedEnv, freshHashes ) =
                    Dict.foldl
                        (\name typed ( g, e, hashes ) ->
                            let
                                bytes : Bytes
                                bytes =
                                    case Dict.get name encoded of
                                        Just made ->
                                            made

                                        Nothing ->
                                            encodeTyped typed

                                artifact : TMod.SharedModuleArtifact
                                artifact =
                                    if how.stubCheck then
                                        readBack TMod.checkedModuleArtifactDecoder name bytes
                                            |> rightStub name
                                            |> (\read -> rightStub name ( read, TMod.stubDifferences { typedGraph = typed.graph, typeEnv = typed.env } bytes ))

                                    else
                                        readBack TMod.sharedModuleArtifactDecoder name bytes
                            in
                            ( GA.addTypedLocalGraph artifact.typedGraph g
                            , Data.Map.insert ModuleName.toComparableCanonical artifact.typeEnv.home artifact.typeEnv e
                            , if how.hashed then
                                -- The hash that the module's `.ecot` file will have when a later build reads it.
                                Dict.insert (DefFacts.moduleKey artifact.typeEnv.home) (Slices.hashBytes bytes) hashes

                              else
                                hashes
                            )
                        )
                        ( globalArtifacts.typedGraph, globalArtifacts.typeEnv, Dict.empty )
                        freshModules
            in
            streamLoadAndMergeCached how.stubCheck cachedNames root maybeBuildDir mergedGraph mergedEnv { packages = globalArtifacts.hash, modules = freshHashes }


{-| What `streamLoadAndMerge` gives, with the bodies of the project's modules left in their files (`Compiler.Pipeline.Bodies`).
-}
type alias StubbedTypedData =
    { stubs : Bodies.Stubs, artefacts : Artefacts }


{-| Does what `finalizeAndMergeTypedObjects` does with `hashed`, but reads the stubs only.
-}
openTypedObjects : Dict ModuleName.Raw Bytes -> TypedLoadingObjects -> Task Exit.Generate StubbedTypedData
openTypedObjects encoded (TypedLoadingObjects mvar cachedModules freshModules root maybeBuildDir) =
    let
        addFresh : ModuleName.Raw -> ModuleTyped -> StubbedTypedData -> StubbedTypedData
        addFresh name typed acc =
            let
                bytes : Bytes
                bytes =
                    case Dict.get name encoded of
                        Just made ->
                            made

                        Nothing ->
                            encodeTyped typed
            in
            case ModuleFile.open bytes |> Maybe.andThen (\file -> withStubOf (Slices.hashBytes bytes) file acc) of
                Just next ->
                    next

                Nothing ->
                    crash ("Builder.Generate: the typed artifact of module " ++ name ++ " cannot be read back")

        withStubOf : String -> ModuleFile.Opened -> StubbedTypedData -> Maybe StubbedTypedData
        withStubOf hash file acc =
            Bodies.withModule file acc.stubs
                |> Maybe.map
                    (\( home, stubs ) ->
                        let
                            artefacts : Artefacts
                            artefacts =
                                acc.artefacts
                        in
                        { stubs = stubs, artefacts = { artefacts | modules = Dict.insert (DefFacts.moduleKey home) hash artefacts.modules } }
                    )

        addCached : List ( ModuleName.Raw, String ) -> StubbedTypedData -> Task Never (Result Exit.Generate StubbedTypedData)
        addCached remaining acc =
            case remaining of
                [] ->
                    Task.succeed (Ok acc)

                ( name, recorded ) :: rest ->
                    File.readRecorded recorded ModuleFile.decoder (Stuff.ecotWithBuildDir root maybeBuildDir name)
                        |> Task.andThen
                            (\maybeFile ->
                                case Maybe.andThen (\file -> withStubOf recorded file acc) maybeFile of
                                    Just next ->
                                        addCached rest next

                                    Nothing ->
                                        Utils.filterM (hasOtherArtifact root maybeBuildDir) rest
                                            |> Task.map (\others -> Err (Exit.GenerateCannotLoadArtifacts (name :: List.map Tuple.first others)))
                            )
    in
    Task.eio identity
        (Utils.takeMVar (BD.result (BD.list BD.string) Details.packageTypedArtifactsDecoder) mvar
            |> Task.andThen
                (\loaded ->
                    case loaded of
                        Err unreadablePaths ->
                            Task.succeed (Err (Exit.GenerateCannotLoadPackageArtifacts unreadablePaths))

                        Ok packages ->
                            addCached cachedModules
                                (Dict.foldl addFresh
                                    { stubs = Bodies.noModules packages.typedGraph packages.typeEnv, artefacts = { packages = packages.hash, modules = Dict.empty } }
                                    freshModules
                                )
                )
        )


{-| Returns the bytes that the `.ecot` file of a module has: those that the build made
when it wrote the file (BUILD\_007), and for a module without them, one that a build which
writes no caches compiled or a root outside the source directories, they are made here.
They are bytes of this process and are never read from the file (BUILD\_003).
-}
encodeTyped : ModuleTyped -> Bytes
encodeTyped typed =
    Build.encodedTyped { typedGraph = typed.graph, typeEnv = typed.env, encoded = typed.encoded }


{-| Returns the artifact of a module whose stub says what its bodies say, and crashes for one that has differences (`test.stubCheck`).
-}
rightStub : ModuleName.Raw -> ( a, List String ) -> a
rightStub name ( artifact, differences ) =
    if List.isEmpty differences then
        artifact

    else
        crash ("test.stubCheck: the stub of module " ++ name ++ " does not say what its bodies say, before the passes ahead of the monomorphizer:\n    " ++ String.join "\n    " (List.take 20 differences))


{-| Decodes the typed artifact of the module `name`, which was encoded just before.
Crashes if it cannot be decoded, which is a fault of the encoder or the decoder.
-}
readBack : Bytes.Decode.Decoder a -> ModuleName.Raw -> Bytes -> a
readBack decoder name bytes =
    case Bytes.Decode.decode decoder bytes of
        Just artifact ->
            artifact

        Nothing ->
            crash ("Builder.Generate: the typed artifact of module " ++ name ++ " cannot be read back")


{-| Reads each module in `remaining` from its `.ecot` file, which must have the hash that
goes with the name, and merges it into `graph` and `env`, one at a time. At the first file
that cannot be read or has another hash it looks at the hashes of the rest, and fails with
`GenerateCannotLoadArtifacts` naming all such modules.
-}
streamLoadAndMergeCached :
    Bool
    -> List ( ModuleName.Raw, String )
    -> FilePath
    -> Maybe String
    -> TOpt.GlobalGraph SharedType.Var
    -> TypeEnv.GlobalTypeEnv
    -> Artefacts
    -> Task Never (Result Exit.Generate MergedTypedData)
streamLoadAndMergeCached stubCheck remaining root maybeBuildDir graph env artefacts =
    case remaining of
        [] ->
            Task.succeed (Ok (MergedTypedData graph env artefacts))

        ( name, recorded ) :: rest ->
            File.readRecorded recorded
                (if stubCheck then
                    Bytes.Decode.map (rightStub name) TMod.checkedModuleArtifactDecoder

                 else
                    TMod.sharedModuleArtifactDecoder
                )
                (Stuff.ecotWithBuildDir root maybeBuildDir name)
                |> Task.andThen
                    (\maybeArtifact ->
                        case maybeArtifact of
                            Nothing ->
                                Utils.filterM (hasOtherArtifact root maybeBuildDir) rest
                                    |> Task.map (\others -> Err (Exit.GenerateCannotLoadArtifacts (name :: List.map Tuple.first others)))

                            Just artifact ->
                                let
                                    graph2 =
                                        GA.addTypedLocalGraph artifact.typedGraph graph

                                    env2 =
                                        Data.Map.insert ModuleName.toComparableCanonical artifact.typeEnv.home artifact.typeEnv env
                                in
                                streamLoadAndMergeCached stubCheck rest root maybeBuildDir graph2 env2 { artefacts | modules = Dict.insert (DefFacts.moduleKey artifact.typeEnv.home) recorded artefacts.modules }
                    )


{-| Tells whether a module's `.ecot` file is missing or has another hash than the given
one.
-}
hasOtherArtifact : FilePath -> Maybe String -> ( ModuleName.Raw, String ) -> Task Never Bool
hasOtherArtifact root maybeBuildDir ( name, recorded ) =
    File.hashFile (Stuff.ecotWithBuildDir root maybeBuildDir name)
        |> Task.map (\hash -> hash /= Just recorded)



-- ====== MONOMORPHIZED GENERATION ======


{-| The monomorphized and optimized program, ready for MLIR generation.

`namesRows` are the rows the monomorphizer gives for the names dump
(`names.dump`); there are none when it is off. `entryHome` is the module whose `main` the
program starts from. `reuse` is what the build did with the state of the last one. `partial` is what the
partial run made, in a build that has one.

-}
type alias MonoBuildResult =
    { monoGraph : Mono.MonoGraph
    , facts : Maybe Gather.Gathered
    , files : Maybe Assemble.StateFiles
    , before : Maybe PredictRun.Before
    , again : Maybe Again
    , partial : Maybe Partial
    , namesRows : List String
    , entryHome : ModuleName.Canonical
    , reuse : Reuse
    }


{-| What `names.facts` with the value `partial` made before the build made everything (`Compiler.Facts.PartialRun`), or why it made nothing.
-}
type alias Partial =
    Result String ( PartialRun.Start, PartialRun.Ended )


{-| What a build did with the state file of the last build. `identity` says which
program it is of, for the build that keeps its output, and is `Nothing` when the output
is not kept or no state file was written. `fallback` and `work` are as in `IncrementalStats.Stats`.
-}
type alias Reuse =
    { identity : Maybe Identity
    , fallback : Maybe String
    , work : SpecState.Work
    }


{-| The hashes that the kept output of a build is written with, but for that of the
settings (`KeptOutput.Entry`).
-}
type alias Identity =
    { inputs : String
    , state : String
    , program : String
    }


{-| What a step of the middle end gives: its result, or the kept output, when the
program is found to be the one that the output was made from. The `inputs` of the kept
output are then those of this build.
-}
type OrKept a
    = Built a
    | SameProgram KeptOutput.Entry
    | FromParts Skipped


{-| What a build has that made only the parts of the program that the edit concerns (`names.facts` with the value `skip`,
`Compiler.Facts.PartialRun`): the whole output, the facts for the next build, and what the build that keeps the output is identified by.
The steps after the monomorphizer were not run on the program.
-}
type alias Skipped =
    { output : PartialRun.Output
    , facts : PartialRun.Facts
    , entryHome : ModuleName.Canonical
    , reuse : Reuse
    }


{-| Goes on with `next` from a result, and past it from the kept output.
-}
andThenBuilt : (a -> Task x (OrKept b)) -> OrKept a -> Task x (OrKept b)
andThenBuilt next step =
    case step of
        Built a ->
            next a

        SameProgram entry ->
            Task.succeed (SameProgram entry)

        FromParts made ->
            Task.succeed (FromParts made)


{-| Returns the monomorphized and optimized program for the build's artifacts.

It drops the build's cached-interface MVars, clears the fresh modules' untyped
graphs, merges every module's typed data with the dependencies', and runs the
middle end with its validators and census lines. With the kept output in `look`, it
may find that the program is the same and return that output.

-}
buildMonoGraph :
    Look
    -> DebugPolicy
    -> Config.EcoConfig
    -> FEStats.Handle
    -> FilePath
    -> Maybe String
    -> List ( Pkg.Name, FilePath )
    -> Details.Details
    -> Build.Artifacts
    -> Task Exit.Generate (OrKept MonoBuildResult)
buildMonoGraph look debugPolicy ecoConfig stats root maybeBuildDir localPackages details (Build.Artifacts artifacts) =
    let
        roots =
            artifacts.roots

        -- Only the JavaScript path reads the untyped graphs; clearing them lets them be collected.
        modules =
            List.map stripUntypedGraph artifacts.modules

        cacheRoot : FilePath
        cacheRoot =
            Stuff.unitCacheWithBuildDir root maybeBuildDir

        entryHome : ModuleName.Canonical
        entryHome =
            ModuleName.Canonical artifacts.pkg (rootModuleName (firstRoot roots))

        load : (TypedLoadingObjects -> Task Exit.Generate a) -> Task Exit.Generate a
        load merge =
            FEStats.withPhaseLazy stats
                FEStats.PhaseLoad
                (\() -> loadTypedObjects root maybeBuildDir localPackages details modules |> Task.andThen merge)

        fromBodies : () -> Task Exit.Generate (OrKept MonoBuildResult)
        fromBodies () =
            load (finalizeAndMergeTypedObjects { hashed = SpecState.modeFor ecoConfig /= Config.CacheOff, stubCheck = ecoConfig.test.stubCheck } look.encoded)
                |> Task.andThen (buildMonoGraphFromMerged { look | encoded = Dict.empty } debugPolicy ecoConfig stats cacheRoot artifacts.pkg roots)
    in
    -- Nothing on this path reads the cached-interface MVars, and an MVar keeps
    -- its contents alive until it is dropped.
    Task.io (Utils.listTraverse_ dropCachedInterfaceMVar artifacts.modules)
        |> Task.andThen (\_ -> Task.io (lastDefinitions ecoConfig cacheRoot entryHome))
        |> Task.andThen
            (\definitions ->
                case definitions of
                    Just bytes ->
                        buildFromStubs { look | encoded = Dict.empty } debugPolicy ecoConfig stats cacheRoot artifacts.pkg entryHome bytes (\() -> load (openTypedObjects look.encoded)) fromBodies

                    Nothing ->
                        bodiesLine stats
                            ("all reason="
                                ++ (if leavesBodies ecoConfig then
                                        "no-definitions"

                                    else
                                        "settings"
                                   )
                            )
                            |> Task.andThen (\_ -> fromBodies ())
            )


{-| Says under `--stats` what became of the function bodies.
-}
bodiesLine : FEStats.Handle -> String -> Task Exit.Generate ()
bodiesLine stats text =
    if FEStats.isEnabled stats then
        Task.io (System.IO.writeLn System.IO.stderr ("BODIES " ++ text))

    else
        Task.succeed ()


{-| Tells whether this build leaves bodies in the files of the modules: whether it can (`Bodies.possibleFor`), and whether it is to. Unless
`names.bodiesOnDemand` says so or not, it is to when it makes only the parts of the program that an edit concerns.
-}
leavesBodies : Config.EcoConfig -> Bool
leavesBodies ecoConfig =
    (SpecState.modeFor ecoConfig == Config.CacheOn)
        && Bodies.possibleFor ecoConfig
        && Maybe.withDefault (List.member (FactsMode.modeFor ecoConfig) [ Config.FactsPartial, Config.FactsSkip ]) ecoConfig.names.bodiesOnDemand


{-| Returns the definitions file of the last build, if this build leaves bodies in the files of the modules
(`leavesBodies`) and the file is there. Without it every body is needed.
-}
lastDefinitions : Config.EcoConfig -> FilePath -> ModuleName.Canonical -> Task Never (Maybe Bytes)
lastDefinitions ecoConfig cacheRoot entryHome =
    if leavesBodies ecoConfig then
        Store.open cacheRoot (Slices.stamp ecoConfig)
            |> Task.andThen
                (\maybeStore ->
                    case maybeStore of
                        Just store ->
                            readStateEntry store (definitionsKey entryHome)

                        Nothing ->
                            Task.succeed Nothing
                )

    else
        Task.succeed Nothing


{-| Does what `buildMonoGraphFromMerged` does, with the bodies decoded that the edit concerns. `definitions` are the bytes of the
definitions file. When the passes cannot run without all bodies, it says so under `--stats` and goes on with `fromBodies`.
-}
buildFromStubs : Look -> DebugPolicy -> Config.EcoConfig -> FEStats.Handle -> FilePath -> Pkg.Name -> ModuleName.Canonical -> Bytes -> (() -> Task Exit.Generate StubbedTypedData) -> (() -> Task Exit.Generate (OrKept MonoBuildResult)) -> Task Exit.Generate (OrKept MonoBuildResult)
buildFromStubs look debugPolicy ecoConfig stats cacheRoot pkg entryHome definitions open fromBodies =
    let
        debugUses : Bodies.Stubs -> Task Exit.Generate ()
        debugUses stubs =
            case ( debugPolicy, List.filterMap (\(ModuleName.Canonical home name) -> if home == pkg then Just name else Nothing) stubs.debug |> List.sort ) of
                ( ForbidDebug, m :: ms ) ->
                    Task.throw (Exit.GenerateNativeOptimizeDebugValues m ms)

                _ ->
                    Task.succeed ()
    in
    open ()
        |> Task.andThen
            (\{ stubs, artefacts } ->
                let
                    given : Bodies.Rows
                    given =
                        { rows = DefFacts.rowsOf definitions, artefact = artefactOf pkg artefacts }

                    program : Bodies.Program
                    program =
                        Bodies.programOf ecoConfig entryHome stubs
                in
                FEStats.withPhaseLazy stats
                    FEStats.PhasePreMono
                    (\() -> debugUses stubs |> Task.map (\_ -> Bodies.prepare given program))
                    |> Task.andThen
                        (\prepared ->
                            case prepared of
                                Err message ->
                                    bodiesLine stats ("all reason=" ++ message)
                                        |> Task.andThen (\_ -> fromBodies ())

                                Ok decoded ->
                                    bodiesLine stats ("modules=" ++ String.fromInt (Dict.size stubs.files) ++ " decoded=" ++ String.fromInt (Dict.size decoded.modules) ++ " runs=" ++ String.fromInt decoded.runs)
                                        |> Task.andThen (\_ -> Task.io (countedArtefacts look artefacts))
                                        |> Task.andThen
                                            (\counted ->
                                                let
                                                    input : { without : Engine.Without, definitions : Maybe DefFacts.Source }
                                                    input =
                                                        Bodies.solverInput (Just definitions) given program decoded
                                                in
                                                monoPipelineFrom { kept = look.kept, counted = counted }
                                                    ecoConfig
                                                    stats
                                                    cacheRoot
                                                    stubs.env
                                                    { source = input.definitions, without = input.without }
                                                    decoded.program.passed.assigned
                                            )
                        )
            )


{-| Drops a cached module's interface MVar, and does nothing for a fresh module.
-}
dropCachedInterfaceMVar : Build.Module -> Task Never ()
dropCachedInterfaceMVar modul =
    case modul of
        Build.Cached _ _ _ mvar ->
            Utils.dropMVar mvar

        Build.Fresh _ _ _ _ ->
            Task.succeed ()


{-| Returns a fresh module with its untyped local graph replaced by an empty one, and
a cached module unchanged.
-}
stripUntypedGraph : Build.Module -> Build.Module
stripUntypedGraph modul =
    case modul of
        Build.Fresh name iface _ typed ->
            Build.Fresh name iface (Opt.LocalGraph Nothing Data.Map.empty Dict.empty) typed

        Build.Cached _ _ _ _ ->
            modul


{-| What the MLIR path does about the project's uses of `Debug`.

`AllowDebug` lets them through.

`ForbidDebug` makes them an error, `GenerateNativeOptimizeDebugValues`.

-}
type DebugPolicy
    = AllowDebug
    | ForbidDebug


{-| Under `ForbidDebug`, fails with `GenerateNativeOptimizeDebugValues`, naming
every module of package `pkg`, the project, whose typed graph uses `Debug`
(`Compiler.Nitpick.Debug.typedDebugModules`). Dependencies are not checked, as
on the JavaScript path.
-}
checkTypedDebugUses : DebugPolicy -> Pkg.Name -> TOpt.GlobalGraph id -> Task Exit.Generate ()
checkTypedDebugUses debugPolicy pkg graph =
    case debugPolicy of
        AllowDebug ->
            Task.succeed ()

        ForbidDebug ->
            case Nitpick.typedDebugModules pkg graph of
                [] ->
                    Task.succeed ()

                m :: ms ->
                    Task.throw (Exit.GenerateNativeOptimizeDebugValues m ms)


{-| Prepares the merged program (`assignIds`) and runs the rest of the middle end on
it. `cacheRoot` is the directory of the MLIR fragment cache, which also holds the
state file (`names.specState`).
-}
buildMonoGraphFromMerged : Look -> DebugPolicy -> Config.EcoConfig -> FEStats.Handle -> FilePath -> Pkg.Name -> NE.Nonempty Build.Root -> MergedTypedData -> Task Exit.Generate (OrKept MonoBuildResult)
buildMonoGraphFromMerged look debugPolicy ecoConfig stats cacheRoot pkg roots ((MergedTypedData _ _ artefacts) as merged) =
    let
        -- Only under `test.stubCheck`, since it keeps the program from before the ids.
        besideDiffers : Steps.PreMono -> Dict String Int -> List String
        besideDiffers =
            if ecoConfig.test.stubCheck then
                case merged of
                    MergedTypedData typedGraph _ _ ->
                        Steps.besideDiffers ecoConfig (ModuleName.Canonical pkg (rootModuleName (firstRoot roots))) typedGraph

            else
                \_ _ -> []
    in
    FEStats.withPhaseLazy stats
        FEStats.PhaseIds
        (\() -> assignIds debugPolicy ecoConfig pkg roots merged)
        |> Task.andThen (\assigned -> Task.io (countedArtefacts look artefacts) |> Task.map (Tuple.pair assigned))
        |> Task.andThen (\( ( a, env ), counted ) -> runMonoOptPipeline { kept = look.kept, counted = counted } ecoConfig stats cacheRoot besideDiffers (artefactOf pkg artefacts) env a)


{-| Returns the artefacts with the hashes that the project's modules count as
(`MovedModule`), as `hashModules` gives them. That is needed only when the output is kept.
-}
countedArtefacts : Look -> Artefacts -> Task Never Artefacts
countedArtefacts look artefacts =
    case look.kept of
        Just _ ->
            look.countAs artefacts.modules
                |> Task.map (\modules -> { artefacts | modules = modules })

        Nothing ->
            Task.succeed artefacts


{-| Returns the program with its ids assigned (`Compiler.Pipeline.Steps.prepareRoot`)
and its type environment. Outside roots are among the merged modules. Fails as `checkTypedDebugUses` describes.

The entry is the `main` of the first root, in package `pkg`.

-}
assignIds : DebugPolicy -> Config.EcoConfig -> Pkg.Name -> NE.Nonempty Build.Root -> MergedTypedData -> Task Exit.Generate ( EntryPrep.Assigned, TypeEnv.GlobalTypeEnv )
assignIds debugPolicy ecoConfig pkg roots (MergedTypedData typedGraph globalTypeEnv _) =
    let
        assigned : EntryPrep.Assigned
        assigned =
            -- The entry is the first root's `main`, not the first `main` of
            -- any module (an imported module may define one too).
            Steps.prepareRoot ecoConfig (ModuleName.Canonical pkg (rootModuleName (firstRoot roots))) typedGraph
    in
    -- The rest runs as a following step, so that the graph before id
    -- assignment, this function's argument, can be collected.
    checkTypedDebugUses debugPolicy pkg typedGraph
        |> Task.map (\_ -> ( assigned, globalTypeEnv ))


{-| Runs the pre-monomorphization passes and monomorphizes and optimizes the result.
-}
runMonoOptPipeline : Inputs -> Config.EcoConfig -> FEStats.Handle -> FilePath -> (Steps.PreMono -> Dict String Int -> List String) -> (String -> String) -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Task Exit.Generate (OrKept MonoBuildResult)
runMonoOptPipeline inputs ecoConfig stats cacheRoot besideDiffers artefact globalTypeEnv assignedRaw =
    FEStats.withPhaseLazy stats
        FEStats.PhasePreMono
        (\() -> runPreMono ecoConfig besideDiffers artefact assignedRaw)
        |> Task.andThen (\( assigned, source ) -> monoPipelineFrom inputs ecoConfig stats cacheRoot globalTypeEnv { source = source, without = Engine.nothingWithout } assigned)


{-| What check 2 compares, and what a build is identified by: the kept output, if this
build may use one, and the artefacts it is made from, each with the hash it counts as.
-}
type alias Inputs =
    { kept : Maybe Kept
    , counted : Artefacts
    }


{-| Runs the pre-monomorphization passes (`Compiler.Pipeline.Steps.preMono`), writes
their reports, and returns the program to monomorphize. Under `mono.validate` it
fails when the ids of the result are not as they should be (`validateMinted`).

Under `inline.report` it writes a census of each pass, whatever that pass's own
flag says. Alias forwarding and η-expansion with their flag off report what they
would have rewritten, and the pre-mono inliner with its flag off reports empty
metrics. The closed-lambda-argument census (`Compiler.PreMono.LiftClosedArgs`),
which has no transform behind it, is taken of the graph after the passes.

The result also has what the definitions file needs of these steps
(`DefFacts.Source`), without the bytes of the last file, when the build keeps one.
`artefact` gives the hash of a module's artefact.

-}
runPreMono : Config.EcoConfig -> (Steps.PreMono -> Dict String Int -> List String) -> (String -> String) -> EntryPrep.Assigned -> Task Exit.Generate ( EntryPrep.Assigned, Maybe DefFacts.Source )
runPreMono ecoConfig besideDiffers artefact assignedRaw =
    let
        pre =
            Steps.preMono ecoConfig assignedRaw

        assigned1 =
            pre.assigned

        source : Maybe DefFacts.Source
        source =
            case ( SpecState.modeFor ecoConfig, pre.etaFacts ) of
                ( Config.CacheOff, _ ) ->
                    Nothing

                ( _, Nothing ) ->
                    Nothing

                ( _, Just eta ) ->
                    Just { artefact = artefact, node = nodeIn assignedRaw.graph, eta = eta, numbering = AssignMVarIds.numbering assignedRaw.mvarState, besideDiffers = besideDiffers pre, bytes = Nothing }

        writeReport line =
            if ecoConfig.inline.report then
                Task.io (System.IO.writeLn System.IO.stderr line)

            else
                Task.succeed ()

        preLiftReport () =
            if ecoConfig.inline.report then
                writeReport (renderPreLiftReport (LiftClosedArgs.census assigned1.graph))

            else
                Task.succeed ()
    in
    writeReport (renderPreAliasForwardReport ecoConfig.inline.aliasForward pre.aliasForward)
        |> Task.andThen (\_ -> writeReport (renderPreEtaReport ecoConfig.inline.etaExpand pre.etaExpand))
        |> Task.andThen
            (\_ ->
                writeReport
                    ("pre-debug-values: rewritten="
                        ++ String.fromInt pre.debugValues.rewritten
                        ++ " flattened="
                        ++ String.fromInt pre.debugValues.flattened
                    )
            )
        |> Task.andThen
            (\_ ->
                writeReport
                    ("pre-kernel-values: values="
                        ++ String.fromInt pre.kernelValues.values
                        ++ " partials="
                        ++ String.fromInt pre.kernelValues.partials
                    )
            )
        |> Task.andThen (\_ -> writeReport (renderPreInlineReport pre.inline))
        |> Task.andThen (\_ -> preLiftReport ())
        |> Task.andThen (\_ -> validateMinted ecoConfig assigned1)
        |> Task.map (\_ -> ( assigned1, source ))


nodeIn : TOpt.GlobalGraph id -> TOpt.Global -> Maybe (TOpt.Node id)
nodeIn (TOpt.GlobalGraph nodes _ _ _) g =
    Data.Map.get TOpt.toComparableGlobal g nodes


{-| Fails with `GenerateMonomorphizationError` when, under `mono.validate`,
`Compiler.Pipeline.Steps.checkMinted` finds a missing or repeated id.
-}
validateMinted : Config.EcoConfig -> EntryPrep.Assigned -> Task Exit.Generate ()
validateMinted ecoConfig assigned =
    case Steps.checkMinted ecoConfig assigned of
        Ok () ->
            Task.succeed ()

        Err message ->
            Task.throw (Exit.GenerateMonomorphizationError message)


{-| Fails with `GenerateMonomorphizationError` when, under `mono.validate` with
`inline.pruneDead` on, `Compiler.Pipeline.Steps.checkPruned` finds a live
specialization that references a pruned one.
-}
validatePruned : Config.EcoConfig -> Mono.MonoGraph -> Task Exit.Generate ()
validatePruned ecoConfig graph =
    case Steps.checkPruned ecoConfig graph of
        Ok () ->
            Task.succeed ()

        Err message ->
            Task.throw (Exit.GenerateMonomorphizationError message)


{-| Monomorphizes `assigned`, then runs the representation passes, inlining and global
optimization, and returns the result.

The monomorphized graph is checked as `monoChecks` describes. At the end stage
arity is checked again, whatever `mono.validate` says, and closure staging under
`mono.validate`. A failed check fails with `GenerateMonomorphizationError`.

When a node that the monomorphizer left in the state file cannot be read, all of this is done again without the file.

-}
monoPipelineFrom : Inputs -> Config.EcoConfig -> FEStats.Handle -> FilePath -> TypeEnv.GlobalTypeEnv -> Before -> EntryPrep.Assigned -> Task Exit.Generate (OrKept MonoBuildResult)
monoPipelineFrom =
    monoPipelineReading True


{-| What the monomorphizer gets beside the program: what the definitions file needs of the steps before, and what the program has of the
modules whose bodies are not decoded.
-}
type alias Before =
    { source : Maybe DefFacts.Source
    , without : Engine.Without
    }


{-| Does what `monoPipelineFrom` does. `readsState` says whether the monomorphizer reads the state file. Without it no node is left in the file, so
the second run is the last.
-}
monoPipelineReading : Bool -> Inputs -> Config.EcoConfig -> FEStats.Handle -> FilePath -> TypeEnv.GlobalTypeEnv -> Before -> EntryPrep.Assigned -> Task Exit.Generate (OrKept MonoBuildResult)
monoPipelineReading readsState inputs ecoConfig stats cacheRoot globalTypeEnv prior assigned =
    FEStats.withPhaseLazy stats
        FEStats.PhaseMono
        (\() ->
            Task.io (openStateFile (isJust inputs.kept) ecoConfig cacheRoot prior assigned.entryHome)
                |> Task.andThen (\stateFile -> checkLastFacts ecoConfig stats assigned.entryHome stateFile |> Task.map (\_ -> stateFile))
                |> Task.andThen (monomorphizeWithState readsState inputs ecoConfig stats globalTypeEnv assigned)
        )
        |> Task.andThen
            (andThenBuilt
                (\{ graph, left, namesRows, reuse, files, before } ->
                    let
                        skips : Bool
                        skips =
                            FactsMode.modeFor ecoConfig == Config.FactsSkip

                        -- Makes everything, and so reads the nodes that are still in the state file. `partial` is what a run before it made, for
                        -- the build that compares the two.
                        full : Maybe Partial -> Task Exit.Generate (OrKept MonoBuildResult)
                        full partial =
                            case SpecState.withAll left graph of
                                Ok whole ->
                                    fullFrom partial whole

                                Err message ->
                                    if readsState then
                                        fellBackLine stats ("from=nodes reason=" ++ message)
                                            |> Task.andThen (\_ -> monoPipelineReading False inputs ecoConfig stats cacheRoot globalTypeEnv prior assigned)

                                    else
                                        Task.throw (Exit.GenerateMonomorphizationError message)

                        fullFrom : Maybe Partial -> Mono.MonoGraph -> Task Exit.Generate (OrKept MonoBuildResult)
                        fullFrom partial whole =
                            runRepresentationPhase Nothing ecoConfig stats globalTypeEnv whole
                                -- A separate function, so that the monomorphizer's inputs can be collected.
                                |> Task.andThen (runInlineSimplifyPhase Nothing ecoConfig stats)
                                |> Task.map
                                    (\result ->
                                        { result
                                            | namesRows = namesRows
                                            , entryHome = assigned.entryHome
                                            , reuse = reuse
                                            , files = files
                                            , before =
                                                -- A build that skips has no prediction to check.
                                                if skips then
                                                    Nothing

                                                else
                                                    before
                                            , partial = partial
                                            , again = againFrom ecoConfig globalTypeEnv whole
                                        }
                                    )
                                |> Task.andThen
                                    (\result ->
                                        validateStageArityLimit result.monoGraph
                                            |> Task.map (\_ -> result)
                                    )
                                |> Task.andThen
                                    (\result ->
                                        case Steps.checkClosureStaging ecoConfig result.monoGraph |> Result.andThen (Steps.checkForms ecoConfig) of
                                            Ok _ ->
                                                Task.succeed (Built result)

                                            Err message ->
                                                Task.throw (Exit.GenerateMonomorphizationError message)
                                    )

                        lines : List String -> Task Exit.Generate ()
                        lines =
                            List.foldl (\line -> Task.andThen (\_ -> factsLine stats line)) (Task.succeed ())
                    in
                    -- The partial run comes first, so that it cannot see anything that the steps below make.
                    partialRun ecoConfig stats cacheRoot (isJust inputs.kept) assigned.entryHome globalTypeEnv files before left graph
                        |> Task.andThen
                            (\partial ->
                                if not skips then
                                    full partial

                                else
                                    -- A run that came to its end stands for the build. After any other the build makes everything, and says why.
                                    case partial of
                                        Just (Ok ( begun, run )) ->
                                            case ( run.gaveUp, run.output, run.facts ) of
                                                ( Nothing, Just output, Just facts ) ->
                                                    lines (PartialRun.summaryOf begun run ++ [ "skipped=1" ])
                                                        |> Task.map (\_ -> FromParts { output = output, facts = facts, entryHome = assigned.entryHome, reuse = reuse })

                                                _ ->
                                                    lines (PartialRun.summaryOf begun run ++ [ "skipped=0 reason=" ++ Maybe.withDefault "no-output" run.gaveUp ])
                                                        |> Task.andThen (\_ -> full Nothing)

                                        Just (Err reason) ->
                                            lines [ "skipped=0 reason=" ++ reason ]
                                                |> Task.andThen (\_ -> full Nothing)

                                        Nothing ->
                                            lines
                                                [ "skipped=0 reason="
                                                    ++ (if isJust inputs.kept then
                                                            "no-state-file"

                                                        else
                                                            "output-not-kept"
                                                       )
                                                ]
                                                |> Task.andThen (\_ -> full Nothing)
                            )
                )
            )


{-| Makes the parts that the edit concerns from their own nodes and the facts of the last build, when `names.facts` is `partial` or `skip`
(`Compiler.Facts.PartialRun`), and from them and the fragment cache the whole output. With `partial` it reads the store and writes nothing. With `skip`
it writes the units that it generates to the fragment cache, as the build would that it stands for; `keeps` says whether this build keeps its output,
and one that does not is no build that may skip.
-}
partialRun : Config.EcoConfig -> FEStats.Handle -> FilePath -> Bool -> ModuleName.Canonical -> TypeEnv.GlobalTypeEnv -> Maybe Assemble.StateFiles -> Maybe PredictRun.Before -> SpecState.Left -> Mono.MonoGraph -> Task x (Maybe Partial)
partialRun ecoConfig stats cacheRoot keeps entryHome typeEnv maybeFiles maybeBefore left graph =
    let
        mode : Config.FactsUse
        mode =
            FactsMode.modeFor ecoConfig
    in
    case ( mode == Config.FactsPartial || (mode == Config.FactsSkip && keeps), maybeFiles, maybeBefore ) of
        ( True, Just files, Just before ) ->
            FEStats.withPhaseLazy stats
                FEStats.PhaseFacts
                (\() ->
                    Task.io
                        (Store.open cacheRoot (Slices.stamp ecoConfig)
                            |> Task.andThen
                                (\maybeStore ->
                                    case maybeStore of
                                        Just store ->
                                            PartialRun.start ecoConfig typeEnv store { cacheRoot = cacheRoot, entry = entryKey entryHome, write = mode == Config.FactsSkip } files before left graph
                                                |> Task.andThen
                                                    (\started ->
                                                        case started of
                                                            Ok begun ->
                                                                PartialRun.run begun |> Task.map (\run -> Just (Ok ( begun, run )))

                                                            Err reason ->
                                                                Task.succeed (Just (Err reason))
                                                    )

                                        Nothing ->
                                            Task.succeed (Just (Err "no-store"))
                                )
                        )
                )

        _ ->
            Task.succeed Nothing


{-| What the steps after the monomorphizer start from, which `names.facts` with the value `verify` runs a second time.
-}
type alias Again =
    { graph : Mono.MonoGraph
    , typeEnv : TypeEnv.GlobalTypeEnv
    }


againFrom : Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> Mono.MonoGraph -> Maybe Again
againFrom ecoConfig typeEnv graph =
    if FactsMode.modeFor ecoConfig == Config.FactsVerify then
        Just { graph = graph, typeEnv = typeEnv }

    else
        Nothing


{-| The graph of the monomorphizer, checked, with its rows for the names dump. `left` are the nodes that the graph does not have because the
monomorphizer left them in the state file (`SpecState.Left`). The checks have nothing to say about these (`Compiler.Monomorphize.NodeChecks`).
-}
type alias Monomorphized =
    { graph : Mono.MonoGraph
    , left : SpecState.Left
    , namesRows : List String
    , reuse : Reuse
    , files : Maybe Assemble.StateFiles
    , before : Maybe PredictRun.Before
    }


{-| Runs the engine and the checks of `monoChecks` with the state file. With
`names.specState` at `CacheOn`, a build that had the last build's file and fails
is run once more without it: a node taken from the file has no source positions,
which the message of a failed check may name.

The engine is stopped after its work loop when the program is that of the kept output
(check 2). That is so when the engine finds no section of the state file changed, the file
it read is the one the kept output was made with, and the hash of what else the later steps
read is the same. The settings are compared before (`Kept.last`). Only then is the kept
output read, and the engine goes on if it is no longer the one that was found.

With `readsState` false there is only the run without the file: a step after the checks found it damaged.

A run that fails with the file is made again without it, and what that one gives stands. Under `test.stubCheck` the failure stands when the second
run has none, since it is then what the check found in the stored files.

-}
monomorphizeWithState : Bool -> Inputs -> Config.EcoConfig -> FEStats.Handle -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> StateFile -> Task Exit.Generate (OrKept Monomorphized)
monomorphizeWithState readsState inputs ecoConfig stats globalTypeEnv assigned stateFile =
    let
        input : SpecState.Input
        input =
            stateFile.input

        last : Maybe KeptOutput.Hashes
        last =
            Maybe.andThen .last inputs.kept

        isLast : SpecState.Output -> Task Never (Maybe KeptOutput.Entry)
        isLast output =
            case ( inputs.kept, last, input.bytes ) of
                ( Just kept, Just hashes, Just bytes ) ->
                    if output.program == Just hashes.program && Slices.hashBytes bytes == hashes.state then
                        readLast kept assigned.entryHome hashes

                    else
                        Task.succeed Nothing

                _ ->
                    Task.succeed Nothing

        run : Maybe String -> SpecState.Input -> Task Exit.Generate (OrKept Monomorphized)
        run failed state =
            runMonoStages stats isLast (Steps.monomorphizeStaged state ecoConfig globalTypeEnv assigned)
                |> Task.andThen
                    (\( ended, timings ) ->
                        case ended of
                            Stopped output entry ->
                                writeStateFile stats stateFile output
                                    |> Task.andThen (\_ -> renameFacts ecoConfig stats assigned.entryHome stateFile output)
                                    |> Task.andThen (\_ -> FEStats.recordDetails stats FEStats.PhaseMono timings |> Task.mapError never)
                                    |> Task.map (\_ -> SameProgram (KeptOutput.withInputs (inputsOf inputs entry.hashes.settings) entry))

                            Ran (Err err) ->
                                Task.throw (Exit.GenerateMonomorphizationError err)

                            Ran (Ok ( graph, report, dumps )) ->
                                writeStateFile stats stateFile dumps.state
                                    |> Task.andThen
                                        (\written ->
                                            let
                                                reuse : Reuse
                                                reuse =
                                                    { identity = identityOf inputs state dumps.state written
                                                    , fallback = firstJust failed (stateFallback last state dumps.state)
                                                    , work = dumps.state.work
                                                    }

                                                files : Maybe Assemble.StateFiles
                                                files =
                                                    if FactsMode.modeFor ecoConfig == Config.FactsOff then
                                                        Nothing

                                                    else
                                                        stateFilesOf state dumps.state
                                            in
                                            -- Without the files' bytes, which nothing after this needs.
                                            monoChecks ecoConfig stats ( graph, report, { dumps | state = SpecState.noOutput } ) timings
                                                |> Task.andThen
                                                    (\( checked, rows ) ->
                                                        lastFacts ecoConfig stats assigned.entryHome stateFile state dumps.state dumps.left checked
                                                            |> Task.map (\before -> Built { graph = checked, left = dumps.left, namesRows = rows, reuse = reuse, files = files, before = before })
                                                    )
                                        )
                    )
    in
    case ( input.mode, input.bytes ) of
        ( Config.CacheOn, Just _ ) ->
            let
                without : () -> Task Exit.Generate (OrKept Monomorphized)
                without () =
                    run (Just "failed-with-state-file")
                        { input
                            | bytes = Nothing
                            , definitions = Maybe.map (\source -> { source | bytes = Nothing }) input.definitions
                        }
            in
            if readsState then
                run Nothing input
                    |> Task.onError
                        (\failure ->
                            if ecoConfig.test.stubCheck then
                                -- The check has found something in what is stored, unless the program is wrong without it too.
                                without () |> Task.andThen (\_ -> Task.throw failure)

                            else
                                without ()
                                    |> Task.andThen (\built -> fellBackLine stats ("from=run reason=" ++ failureText failure) |> Task.map (\_ -> built))
                        )

            else
                without ()

        _ ->
            run Nothing input


isJust : Maybe a -> Bool
isJust maybe =
    case maybe of
        Just _ ->
            True

        Nothing ->
            False


firstJust : Maybe a -> Maybe a -> Maybe a
firstJust a b =
    case a of
        Just _ ->
            a

        Nothing ->
            b


{-| Reads the kept output again, or gives `Nothing` when it does not have `hashes`: another
build may have written its own, or removed it, since they were read.
-}
readLast : Kept -> ModuleName.Canonical -> KeptOutput.Hashes -> Task Never (Maybe KeptOutput.Entry)
readLast kept entryHome hashes =
    Store.readEntry kept.store Store.OutputEntry (keptKey entryHome) KeptOutput.decode
        |> Task.map
            (\found ->
                case found of
                    Store.Found entry ->
                        if entry.hashes == hashes then
                            Just entry

                        else
                            Nothing

                    Store.Missing ->
                        Nothing

                    Store.Damaged ->
                        Nothing
            )


inputsOf : Inputs -> String -> String
inputsOf inputs settings =
    KeptOutput.inputsHash settings inputs.counted.packages inputs.counted.modules


{-| Returns the hashes of the program just monomorphized, when the output is to be kept.
`written` says whether the new state file was written. When there was none to write, the file
is the one that was read. When it could not be written there is no identity, since the next
build will read another file.
-}
identityOf : Inputs -> SpecState.Input -> SpecState.Output -> Bool -> Maybe Identity
identityOf inputs state output written =
    let
        stateNow : Maybe Bytes
        stateNow =
            case output.bytes of
                Just bytes ->
                    if written then
                        Just bytes

                    else
                        Nothing

                Nothing ->
                    state.bytes
    in
    Maybe.map3
        (\kept bytes program ->
            { inputs = inputsOf inputs kept.settings
            , state = Slices.hashBytes bytes
            , program = program
            }
        )
        inputs.kept
        stateNow
        output.program


{-| Returns the hashes of the state file and the definitions file that the build leaves, which are those it read when it wrote none.
-}
stateFilesOf : SpecState.Input -> SpecState.Output -> Maybe Assemble.StateFiles
stateFilesOf state output =
    let
        now : Maybe Bytes -> Maybe Bytes -> Maybe Bytes
        now written read =
            case written of
                Just _ ->
                    written

                Nothing ->
                    read
    in
    Maybe.map2
        (\bytes definitions ->
            { state = Slices.hashBytes bytes
            , definitions = Slices.hashBytes definitions
            , sections =
                case SpecState.parse bytes of
                    Just file ->
                        Dict.fromList (List.map (\section -> ( unitHome section.home, Slices.hashBytes section.records )) file.sections)

                    Nothing ->
                        Dict.empty
            }
        )
        (now output.bytes state.bytes)
        (now output.definitions (Maybe.andThen .bytes state.definitions))


{-| Returns the name that a unit has for the home of a section (`Compiler.GenerateMlir.UnitsRun.homeOfUnit`), which is written
`author/project/Module`.
-}
unitHome : String -> String
unitHome home =
    case String.split "/" home of
        [ author, project, moduleName ] ->
            author ++ "/" ++ project ++ ":" ++ moduleName

        _ ->
            home


{-| Returns why the state file was not used, or why check 2 did not hold although the
program is the same: the kept output was made with another state file, which happens when
a build failed in between, or it was replaced while this build ran.
-}
stateFallback : Maybe KeptOutput.Hashes -> SpecState.Input -> SpecState.Output -> Maybe String
stateFallback last state output =
    if state.mode /= Config.CacheOn then
        Nothing

    else if not (isJust state.bytes) then
        Just "no-state-file"

    else if List.any (\( name, _ ) -> name == "duplicateKeys") output.counts then
        Just "state-file-refused"

    else if not (isJust output.bytes) && isJust last && output.program == Maybe.map .program last then
        Just "other-state-file"

    else
        Nothing


{-| The state file of the monomorphizer (`SpecState`) and where it is kept: an
entry of the store of the MLIR fragment cache, under a key made from the entry
module's package and name. `place` is `Nothing` when it is not used. The
definitions file (`DefFacts`) is kept beside it, under `definitionsKey`.
-}
type alias StateFile =
    { input : SpecState.Input
    , place : Maybe { store : Store.Store, state : String, definitions : String }
    }


{-| The name under which the store keeps what belongs to an entry point: its
state file, and its manifest (`StoreSweep`).
-}
entryKey : ModuleName.Canonical -> String
entryKey =
    keyFor "spec-state"


{-| The name under which the store keeps an entry point's definitions file.
-}
definitionsKey : ModuleName.Canonical -> String
definitionsKey =
    keyFor "definitions"


{-| Returns the key of the index of the facts of an entry point.
-}
factsKey : ModuleName.Canonical -> String
factsKey =
    keyFor "facts"


{-| The name under which the store keeps an entry point's output
(`Compiler.Pipeline.KeptOutput`).
-}
keptKey : ModuleName.Canonical -> String
keptKey =
    keyFor "kept-output"


keyFor : String -> ModuleName.Canonical -> String
keyFor what (ModuleName.Canonical ( author, project ) moduleName) =
    Slices.hashBytes (Bytes.Encode.encode (Bytes.Encode.string (String.join " " [ what, author, project, moduleName ])))


{-| Once the output is written, records what this build used of the store of the
MLIR fragment cache, which the state file is kept in too, and removes what no
build needs any more (`StoreSweep.sweep`). Under `--stats` it writes the counts
as the `SWEEP` line. Nothing happens when neither is on. With `keeps` the kept output
counts as used too.
-}
sweepStore : Bool -> Config.EcoConfig -> FEStats.Handle -> FilePath -> ModuleName.Canonical -> MLIR.TypeCensus -> Task x MLIR.TypeCensus
sweepStore keeps ecoConfig stats cacheRoot entryHome census =
    let
        stateOn : Bool
        stateOn =
            SpecState.modeFor ecoConfig /= Config.CacheOff

        withState : StoreSweep.Use -> StoreSweep.Use
        withState use =
            if stateOn then
                { use
                    | entries =
                        entryKey entryHome
                            :: definitionsKey entryHome
                            :: (if keeps then
                                    keptKey entryHome :: use.entries

                                else
                                    use.entries
                               )
                }

            else
                use

        found : Task Never (Maybe StoreSweep.Use)
        found =
            case census.cacheUse of
                Just use ->
                    Task.succeed (Just (withState use))

                Nothing ->
                    if stateOn then
                        Store.open cacheRoot (Slices.stamp ecoConfig)
                            |> Task.map (Maybe.map (\store -> withState { store = store, entries = [], fragments = [], wrote = False }))

                    else
                        Task.succeed Nothing
    in
    Task.io found
        |> Task.andThen
            (\maybeUse ->
                case maybeUse of
                    Nothing ->
                        Task.succeed ()

                    Just use ->
                        Task.io (StoreSweep.sweep ecoConfig.names.cacheLimits cacheRoot (entryKey entryHome) use)
                            |> Task.andThen
                                (\report ->
                                    if FEStats.isEnabled stats then
                                        Task.io (System.IO.writeLn System.IO.stderr ("SWEEP " ++ StoreSweep.render report))

                                    else
                                        Task.succeed ()
                                )
            )
        |> Task.map (\_ -> census)


{-| Reads the state file of the last build, unless `SpecState.modeFor` says that this
build uses none or the store cannot be opened. A file that is missing or damaged
counts as no file. `identify` is as in `SpecState.Input`.
-}
openStateFile : Bool -> Config.EcoConfig -> FilePath -> Before -> ModuleName.Canonical -> Task Never StateFile
openStateFile identify ecoConfig cacheRoot prior entryHome =
    let
        none : StateFile
        none =
            let
                input : SpecState.Input
                input =
                    SpecState.noInput
            in
            { input = { input | without = prior.without }, place = Nothing }

        -- The definitions file that the steps before have read is the one to go on with.
        definitionsIn : Store.Store -> Task Never (Maybe Bytes)
        definitionsIn store =
            case Maybe.andThen .bytes prior.source of
                Just bytes ->
                    Task.succeed (Just bytes)

                Nothing ->
                    readStateEntry store (definitionsKey entryHome)
    in
    case SpecState.modeFor ecoConfig of
        Config.CacheOff ->
            Task.succeed none

        mode ->
            Store.open cacheRoot (Slices.stamp ecoConfig)
                |> Task.andThen
                    (\maybeStore ->
                        case maybeStore of
                            Nothing ->
                                Task.succeed none

                            Just store ->
                                Task.map2
                                    (\state definitions ->
                                        { input =
                                            { mode = mode
                                            , bytes = state
                                            , definitions = Maybe.map (\s -> { s | bytes = definitions }) prior.source
                                            , identify = identify
                                            , without = prior.without
                                            , leave = leavesNodes ecoConfig
                                            }
                                        , place = Just { store = store, state = entryKey entryHome, definitions = definitionsKey entryHome }
                                        }
                                    )
                                    (readStateEntry store (entryKey entryHome))
                                    (definitionsIn store)
                    )


{-| Reads an entry of the store that is a file of the last build's state, and marks it as used.
-}
readStateEntry : Store.Store -> String -> Task Never (Maybe Bytes)
readStateEntry store key =
    Store.readEntry store Store.StateEntry key Just
        |> Task.andThen (\found -> Store.touchEntry store Store.StateEntry key |> Task.map (\_ -> found))
        |> Task.map
            (\found ->
                case found of
                    Store.Found bytes ->
                        Just bytes

                    _ ->
                        Nothing
            )


{-| Tells whether the monomorphizer may leave the nodes that it takes from the state file there until a step asks for them
(`SpecState.Input.leave`). That is so when `names.facts` is `partial` or `skip`: the steps after the monomorphizer then run on the parts that an
edit concerns (`partialRun`), and ask for the nodes of those. A build that makes everything reads the rest afterwards (`SpecState.withAll`). With
`mono.validate` the checks read every node, and `test.shuffle` renumbers every node, so nothing is left then.
-}
leavesNodes : Config.EcoConfig -> Bool
leavesNodes ecoConfig =
    let
        mode : Config.FactsUse
        mode =
            FactsMode.modeFor ecoConfig
    in
    (mode == Config.FactsPartial || mode == Config.FactsSkip) && not ecoConfig.mono.validate && ecoConfig.test.shuffle == 0


{-| Writes the state file and the definitions file the monomorphizer made, each if
it made one, and under
`--stats` the `STATE` line with its counts. Returns whether a state file was written: a
write that fails is not an error. When no state file is in use it writes nothing.
-}
writeStateFile : FEStats.Handle -> StateFile -> SpecState.Output -> Task Exit.Generate Bool
writeStateFile stats stateFile output =
    case stateFile.place of
        Just place ->
            let
                write : String -> Maybe Bytes -> Task Exit.Generate Bool
                write key maybeBytes =
                    case maybeBytes of
                        Just bytes ->
                            Task.io (Store.writeEntry place.store Store.StateEntry key bytes)

                        Nothing ->
                            Task.succeed False

                stateLine : Bool -> Task Exit.Generate ()
                stateLine written =
                    if FEStats.isEnabled stats then
                        Task.io
                            (System.IO.writeLn System.IO.stderr
                                ("STATE "
                                    ++ SpecState.outputLine output
                                    ++ (if written then
                                            " written=1"

                                        else
                                            " written=0"
                                       )
                                    ++ Maybe.withDefault "" (Maybe.map ((++) "\n") (SpecState.computedLine output))
                                )
                            )

                    else
                        Task.succeed ()
            in
            write place.definitions output.definitions
                |> Task.andThen (\_ -> write place.state output.bytes)
                |> Task.andThen
                    (\written ->
                        Maybe.withDefault (Task.succeed ()) (Maybe.map (fellBackLine stats) output.fellBack)
                            |> Task.andThen (\_ -> stateLine written)
                            |> Task.map (\_ -> written)
                    )

        Nothing ->
            Task.succeed False


{-| Has the facts of the last build name the files that this build wrote, when it ends at check 2. It does so only when they are the facts for
the files that this build read. The build that left those can have left no facts, and then the index is that of an older program.
-}
renameFacts : Config.EcoConfig -> FEStats.Handle -> ModuleName.Canonical -> StateFile -> SpecState.Output -> Task Exit.Generate ()
renameFacts ecoConfig stats entryHome stateFile output =
    case ( FactsMode.modeFor ecoConfig, stateFile.place ) of
        ( Config.FactsOff, _ ) ->
            Task.succeed ()

        ( _, Nothing ) ->
            Task.succeed ()

        ( _, Just place ) ->
            let
                hashOf : Maybe Bytes -> String
                hashOf maybeBytes =
                    Maybe.withDefault "" (Maybe.map Slices.hashBytes maybeBytes)

                read : IndexFile.FileHashes
                read =
                    { state = hashOf stateFile.input.bytes, definitions = hashOf (Maybe.andThen .bytes stateFile.input.definitions) }
            in
            case ( isJust output.bytes || isJust output.definitions, stateFilesOf stateFile.input output ) of
                ( True, Just files ) ->
                    FEStats.withPhaseLazy stats
                        FEStats.PhaseFacts
                        (\() -> Task.io (FactFiles.renamed { from = read, to = { state = files.state, definitions = files.definitions } } (factsKey entryHome) place.store))
                        |> Task.map (\_ -> ())

                _ ->
                    Task.succeed ()


{-| Writes the LSS census and the `keys` and `loop` dumps, where the engine returned
them, runs the checks of the monomorphized graph, and returns the graph with the
rows for the names dump.

Stage arity, Dynamic types and port types are checked in every build, and layout
and the homes of lambdas under `mono.validate`. A failed check fails with
`GenerateMonomorphizationError`. `timings` are the engine's stages, to which the
checks' times are added for `--stats`.

-}
monoChecks : Config.EcoConfig -> FEStats.Handle -> ( Mono.MonoGraph, Maybe String, MonoSolver.Dumps ) -> List ( String, Int ) -> Task Exit.Generate ( Mono.MonoGraph, List String )
monoChecks ecoConfig stats ( monoGraph0, maybeLssReport, dumps ) timings0 =
    (case maybeLssReport of
        Just report ->
            Task.io (System.IO.writeLn System.IO.stderr report)

        Nothing ->
            Task.succeed ()
    )
        |> Task.andThen (\_ -> writeOptionalDump ecoConfig.names.monoKeysDump dumps.keys)
        |> Task.andThen (\_ -> writeOptionalDump ecoConfig.test.loopDump dumps.loop)
        |> Task.andThen (\_ -> timedCheck stats "check: stage arity" Steps.checkStageArity ( monoGraph0, timings0 ))
        |> Task.andThen (timedCheck stats "check: Dynamic" Steps.checkDynamic)
        |> Task.andThen (timedCheck stats "check: port types" Steps.checkPortTypes)
        |> Task.andThen (timedCheck stats "check: kernels and managers" Steps.checkNatives)
        |> Task.andThen (timedCheck stats "check: layout" (Steps.checkLayout ecoConfig))
        |> Task.andThen (timedCheck stats "check: lambda homes" (Steps.checkLambdaHomes ecoConfig))
        |> Task.andThen
            (\( g, timings ) ->
                FEStats.recordDetails stats FEStats.PhaseMono timings
                    |> Task.mapError never
                    |> Task.map (\_ -> ( g, dumps.names ))
            )


{-| Writes the text to the file `path`, when there is a text.
-}
writeOptionalDump : String -> Maybe String -> Task Exit.Generate ()
writeOptionalDump path maybeText =
    case maybeText of
        Just text ->
            File.writeBinary Bytes.Encode.string path text
                |> Task.mapError never

        Nothing ->
            Task.succeed ()


{-| Runs one check of the monomorphized graph, adding its time to the list under
`--stats`. A failed check fails with `GenerateMonomorphizationError`.
-}
timedCheck : FEStats.Handle -> String -> (Mono.MonoGraph -> Result String Mono.MonoGraph) -> ( Mono.MonoGraph, List ( String, Int ) ) -> Task Exit.Generate ( Mono.MonoGraph, List ( String, Int ) )
timedCheck stats label check ( g, timings ) =
    if FEStats.isEnabled stats then
        Task.io Time.now
            |> Task.andThen
                (\t0 ->
                    case check g of
                        Ok g1 ->
                            Task.io Time.now
                                |> Task.map (\t1 -> ( g1, timings ++ [ ( label, Time.posixToMillis t1 - Time.posixToMillis t0 ) ] ))

                        Err message ->
                            Task.throw (Exit.GenerateMonomorphizationError message)
                )

    else
        case check g of
            Ok g1 ->
                Task.succeed ( g1, timings )

            Err message ->
                Task.throw (Exit.GenerateMonomorphizationError message)


{-| How a run of the monomorphizer ended: with an outcome, or stopped after the work
loop because the program is that of the kept output.
-}
type StagesEnd
    = Ran MonoSolver.Outcome
    | Stopped SpecState.Output KeptOutput.Entry


{-| Runs the stages of the monomorphizer (`MonoSolver.Staged`) and returns how it
ended with, under `--stats`, the milliseconds of each stage in order. The
work items `test.itemTimes` makes stages of are summed up (`itemLines`). The run stops
where it can when `isLast` gives the kept output for what it has found.
-}
runMonoStages : FEStats.Handle -> (SpecState.Output -> Task Never (Maybe KeptOutput.Entry)) -> MonoSolver.Staged -> Task Exit.Generate ( StagesEnd, List ( String, Int ) )
runMonoStages stats isLast staged =
    if FEStats.isEnabled stats then
        Task.io Time.now
            |> Task.andThen (\t0 -> runMonoStagesTimed isLast { stages = [], items = Dict.empty, histogram = Dict.empty } (Time.posixToMillis t0) staged)

    else
        Task.succeed ()
            |> Task.andThen (\_ -> Task.io (runMonoStagesPlain isLast staged))
            |> Task.map (\ended -> ( ended, [] ))


runMonoStagesPlain : (SpecState.Output -> Task Never (Maybe KeptOutput.Entry)) -> MonoSolver.Staged -> Task Never StagesEnd
runMonoStagesPlain isLast staged =
    case staged of
        MonoSolver.Finished outcome ->
            Task.succeed (Ran outcome)

        MonoSolver.Unchanged output rest ->
            isLast output
                |> Task.andThen
                    (\maybeEntry ->
                        case maybeEntry of
                            Just entry ->
                                Task.succeed (Stopped output entry)

                            Nothing ->
                                runMonoStagesPlain isLast (rest ())
                    )

        MonoSolver.Stage _ work ->
            runMonoStagesPlain isLast (work ())


{-| What `runMonoStagesTimed` gathers: the stages, newest first; the count, sum
and maximum of the milliseconds of the work items under each label; and the count
and sum of the items by the power of two their milliseconds are below.
-}
type alias StageTimes =
    { stages : List ( String, Int )
    , items : Dict String ( Int, Int, Int )
    , histogram : Dict Int ( Int, Int )
    }


{-| Runs `staged` as `runMonoStages` does, reading the clock after each stage. Returns the end
with the times in `acc` and those of the stages run here, in order, followed by
`itemLines`. `before` is when the last stage ended, in milliseconds since the
epoch.
-}
runMonoStagesTimed : (SpecState.Output -> Task Never (Maybe KeptOutput.Entry)) -> StageTimes -> Int -> MonoSolver.Staged -> Task Exit.Generate ( StagesEnd, List ( String, Int ) )
runMonoStagesTimed isLast acc before staged =
    case staged of
        MonoSolver.Finished outcome ->
            Task.succeed ( Ran outcome, List.reverse acc.stages ++ itemLines acc )

        MonoSolver.Unchanged output rest ->
            Task.io (isLast output)
                |> Task.andThen
                    (\maybeEntry ->
                        case maybeEntry of
                            Just entry ->
                                Task.succeed ( Stopped output entry, List.reverse acc.stages ++ itemLines acc )

                            Nothing ->
                                runMonoStagesTimed isLast acc before (rest ())
                    )

        MonoSolver.Stage label work ->
            Task.succeed ()
                |> Task.map work
                |> Task.andThen
                    (\next ->
                        Task.io Time.now
                            |> Task.andThen
                                (\t1 ->
                                    let
                                        after : Int
                                        after =
                                            Time.posixToMillis t1
                                    in
                                    runMonoStagesTimed isLast (addStageTime label (after - before) acc) after next
                                )
                    )


{-| Returns `acc` with the time of one stage added: to `items` and `histogram` when the
label starts with the word `item` and a space, and to `stages` otherwise.
-}
addStageTime : String -> Int -> StageTimes -> StageTimes
addStageTime label ms acc =
    if String.startsWith "item " label then
        { acc
            | items =
                Dict.update label
                    (\v ->
                        case v of
                            Just ( n, total, most ) ->
                                Just ( n + 1, total + ms, max most ms )

                            Nothing ->
                                Just ( 1, ms, ms )
                    )
                    acc.items
            , histogram =
                Dict.update (powerAbove 1 ms)
                    (\v ->
                        case v of
                            Just ( n, total ) ->
                                Just ( n + 1, total + ms )

                            Nothing ->
                                Just ( 1, ms )
                    )
                    acc.histogram
        }

    else
        { acc | stages = ( label, ms ) :: acc.stages }


{-| Returns the first of `p`, `2 * p`, `4 * p` and so on that is above `ms`.
-}
powerAbove : Int -> Int -> Int
powerAbove p ms =
    if ms < p then
        p

    else
        powerAbove (p * 2) ms


{-| Returns the detail lines of the timed work items: their total, the histogram and
the 40 labels whose items took longest together. There are none when no item was
timed. The clock counts whole milliseconds, so a single short item reads 0 or 1;
the sums are right on average.
-}
itemLines : StageTimes -> List ( String, Int )
itemLines acc =
    if Dict.isEmpty acc.items then
        []

    else
        let
            totals : ( Int, Int )
            totals =
                Dict.foldl (\_ ( n, ms, _ ) ( n0, ms0 ) -> ( n0 + n, ms0 + ms )) ( 0, 0 ) acc.items
        in
        ( "items: " ++ String.fromInt (Tuple.first totals) ++ " of " ++ String.fromInt (Dict.size acc.items) ++ " globals", Tuple.second totals )
            :: List.map (\( p, ( n, ms ) ) -> ( "items under " ++ String.fromInt p ++ " ms: " ++ String.fromInt n, ms )) (Dict.toList acc.histogram)
            ++ List.map
                (\( label, ( n, ms, most ) ) -> ( label ++ " n=" ++ String.fromInt n ++ " max=" ++ String.fromInt most, ms ))
                (List.take 40 (List.sortBy (\( _, ( _, ms, _ ) ) -> 0 - ms) (Dict.toList acc.items)))


{-| Runs the representation passes (`Compiler.Pipeline.Steps.representation`)
as their own `--stats` phase, writing their report lines to stderr under
`inline.report`. Fails with `GenerateMonomorphizationError` when the step returns
an error.
-}
runRepresentationPhase : Maybe Load.Given -> Config.EcoConfig -> FEStats.Handle -> TypeEnv.GlobalTypeEnv -> Mono.MonoGraph -> Task Exit.Generate ( Mono.MonoGraph, Maybe Gather.Gathered )
runRepresentationPhase given ecoConfig stats globalTypeEnv g =
    startFacts ecoConfig stats g
        |> Task.andThen (\facts -> runRepresentation given ecoConfig stats globalTypeEnv g |> Task.map (\g1 -> ( g1, facts )))


{-| Starts to collect the facts for the next build, if this build keeps some.
-}
startFacts : Config.EcoConfig -> FEStats.Handle -> Mono.MonoGraph -> Task x (Maybe Gather.Gathered)
startFacts ecoConfig stats g =
    if FactsMode.modeFor ecoConfig == Config.FactsOff then
        Task.succeed Nothing

    else
        FEStats.withPhaseLazy stats
            FEStats.PhaseFacts
            (\() -> Task.io (Gather.timed "rows: source" (\() -> Gather.source (LambdaFacts.markComplete g)) |> Task.map Just))


{-| Adds a step to the facts, if this build collects some. The time is the step's own and that of the phase it is in.
-}
addFacts : String -> (Gather.Gathered -> Gather.Gathered) -> Maybe Gather.Gathered -> Task x (Maybe Gather.Gathered)
addFacts label step maybeFacts =
    case maybeFacts of
        Just facts ->
            Task.io (Gather.timed label (\() -> step facts) |> Task.map Just)

        Nothing ->
            Task.succeed Nothing


runRepresentation : Maybe Load.Given -> Config.EcoConfig -> FEStats.Handle -> TypeEnv.GlobalTypeEnv -> Mono.MonoGraph -> Task Exit.Generate Mono.MonoGraph
runRepresentation given ecoConfig stats globalTypeEnv g =
    FEStats.withPhaseLazy stats
        FEStats.PhaseRepresentation
        (\() ->
            case Steps.representationWith (Maybe.map .source given) ecoConfig globalTypeEnv g of
                Ok ( g1, reports ) ->
                    (if ecoConfig.inline.report && not (List.isEmpty reports) then
                        Task.io (System.IO.writeLn System.IO.stderr (String.join "\n" reports))

                     else
                        Task.succeed ()
                    )
                        |> Task.andThen (\_ -> stageRows ecoConfig ".items" (\() -> mentionRows ecoConfig globalTypeEnv g g1))
                        |> Task.map (\_ -> g1)

                Err message ->
                    Task.throw (Exit.GenerateMonomorphizationError message)
        )


{-| Writes rows of `Compiler.Pipeline.StageDump` to the file named by `test.loopDump` and
`suffix`, when they are asked for.
-}
stageRows : Config.EcoConfig -> String -> (() -> List String) -> Task Exit.Generate ()
stageRows ecoConfig suffix rows =
    if StageDump.isOn ecoConfig then
        writeOptionalDump (ecoConfig.test.loopDump ++ suffix) (Just (String.join "\n" (rows ()) ++ "\n"))

    else
        Task.succeed ()


{-| Returns the rows of what the nodes of a monomorphized graph mention, and of what the
representation passes, which made `after` from it, decided on the types mentioned.
-}
mentionRows : Config.EcoConfig -> TypeEnv.GlobalTypeEnv -> Mono.MonoGraph -> Mono.MonoGraph -> List String
mentionRows ecoConfig globalTypeEnv before after =
    let
        ( rows, mentioned ) =
            StageDump.items before
    in
    rows ++ StageDump.unions before ++ StageDump.types ecoConfig globalTypeEnv before after mentioned


{-| Returns the graph, or fails with a `STAGE ARITY LIMIT` error listing every
closure with more parameters plus captured variables than a closure stage can
hold (`Compiler.Pipeline.Steps.checkStageArity`). This check does not depend on
`mono.validate`. The error is a limit of the program, which
`Builder.Reporting.Exit.toGenerateReport` reports under its own title, not as a
compiler bug.
-}
validateStageArityLimit : Mono.MonoGraph -> Task Exit.Generate Mono.MonoGraph
validateStageArityLimit g =
    case Steps.checkStageArity g of
        Ok g1 ->
            Task.succeed g1

        Err message ->
            Task.throw (Exit.GenerateMonomorphizationError message)


{-| Runs the post-monomorphization inliner (`Compiler.Pipeline.Steps.inline`) and the
folding of `case`s on known constructors (`knownCtorCase` there), then the prune
and its census, then global optimization. The prune and global optimization are
steps of their own, so that their input graphs can be collected.

It also writes the known-constructor census, under `inline.report`, and the file
of `copiesDump`.

-}
runInlineSimplifyPhase : Maybe GivenRows.Rows -> Config.EcoConfig -> FEStats.Handle -> ( Mono.MonoGraph, Maybe Gather.Gathered ) -> Task Exit.Generate MonoBuildResult
runInlineSimplifyPhase rows ecoConfig stats ( monoGraph0, facts0 ) =
    FEStats.withPhaseLazy stats
        FEStats.PhaseInlineSimplify
        (\() ->
            let
                input : Steps.InlineInput
                input =
                    Steps.prepareInline rows monoGraph0

                ( inlinedGraph0, inlineMetrics ) =
                    Steps.inlinePrepared rows ecoConfig input

                ( inlinedGraph, knownCtorReport ) =
                    Steps.knownCtorCase rows ecoConfig inlinedGraph0
            in
            -- The prune runs in the next step: this callback captures
            -- `monoGraph0`, which stays alive until the callback returns.
            (if ecoConfig.inline.report && knownCtorReport /= "" then
                Task.io (System.IO.writeLn System.IO.stderr knownCtorReport)

             else
                Task.succeed ()
            )
                |> Task.andThen (\_ -> writeOptionalDump (ecoConfig.test.loopDump ++ ".copies") (copiesDump ecoConfig inlinedGraph inlineMetrics))
                |> Task.andThen (\_ -> stageRows ecoConfig ".seen" (\() -> StageDump.summaries ecoConfig.inline monoGraph0))
                |> Task.andThen
                    (\_ ->
                        addFacts "rows: inliner"
                            (Gather.inlined (Steps.inlineConfigOf ecoConfig)
                                { before = input.graph, given = specCount monoGraph0, after = inlinedGraph, copies = inlineMetrics.copies, loops = Nothing }
                            )
                            facts0
                    )
                |> Task.map (\facts -> ( ( inlinedGraph, inlineMetrics ), facts ))
                |> Task.andThen (\( inlined, facts ) -> pruneAndReportInline ecoConfig inlined |> Task.map (\pruned -> ( pruned, facts )))
        )
        |> Task.andThen (runGlobalOptPhase rows ecoConfig ecoConfig.mono.lss.report ecoConfig.list.report ecoConfig.borrow ecoConfig.cafMemo ecoConfig.cse stats)


specCount : Mono.MonoGraph -> Int
specCount (Mono.MonoGraph g) =
    Array.length g.nodes


{-| Returns the text of the inliner's copies when `test.loopCheck` has the bit of
value 8 and `test.loopDump` is set, and `Nothing` otherwise. It has a row
`copy <into> <from>`, by their symbols, for each pair in `Metrics.copies`.
-}
copiesDump : Config.EcoConfig -> Mono.MonoGraph -> MonoInlineSimplify.Metrics -> Maybe String
copiesDump ecoConfig (Mono.MonoGraph g) metrics =
    if ecoConfig.test.loopDump /= "" && modBy 2 (ecoConfig.test.loopCheck // 8) == 1 then
        Dict.keys metrics.copies
            |> List.map (\( into, from ) -> "copy\t" ++ StableNames.symbolOf g.registry into ++ "\t" ++ StableNames.symbolOf g.registry from ++ "\n")
            |> List.sort
            |> String.concat
            |> Just

    else
        Nothing


{-| Returns the graph without the specializations the inliner left unreferenced
(`Compiler.Pipeline.Steps.prune`) under `inline.pruneDead`, and unchanged
otherwise. It checks the result with `validatePruned`.

Under `inline.report` it writes, before the check, the inline and prune census
lines and a warning for each bare whitelist or blacklist name that matches only
another package's definition (`InlineRun.unmatchedBareNames`).

-}
pruneAndReportInline : Config.EcoConfig -> ( Mono.MonoGraph, MonoInlineSimplify.Metrics ) -> Task Exit.Generate Mono.MonoGraph
pruneAndReportInline ecoConfig ( inlinedGraph, inlineMetrics ) =
    let
        simplifiedGraph =
            Steps.prune ecoConfig inlinedGraph
    in
    if ecoConfig.inline.report then
        Task.io
            (System.IO.writeLn System.IO.stderr
                (renderInlineReportWith ecoConfig.inline inlineMetrics simplifiedGraph
                    ++ "\n"
                    ++ renderPruneReport inlinedGraph simplifiedGraph
                    ++ String.concat
                        (List.map (\w -> "\n" ++ w)
                            (InlineRun.unmatchedBareNames ecoConfig.inline inlinedGraph)
                        )
                )
            )
            |> Task.andThen (\_ -> validatePruned ecoConfig simplifiedGraph)
            |> Task.map (\_ -> simplifiedGraph)

    else
        validatePruned ecoConfig simplifiedGraph
            |> Task.map (\_ -> simplifiedGraph)


{-| Renders the alias forwarding census line, ending with the 20 targets with the
largest counts. The line opens `pre-afwd:` when `enabled`, and
`pre-afwd-census:` when not, in which case the counts are of what the pass
would have rewritten.
-}
renderPreAliasForwardReport : Bool -> AliasForward.Metrics -> String
renderPreAliasForwardReport enabled m =
    let
        topTargets =
            Dict.toList m.byTarget
                |> List.sortBy (\( _, n ) -> negate n)
                |> List.take 20
                |> List.map (\( name, n ) -> name ++ "=" ++ String.fromInt n)
                |> String.join " "

        prefix =
            if enabled then
                "pre-afwd: "

            else
                "pre-afwd-census: "
    in
    prefix
        ++ "aliases="
        ++ String.fromInt m.aliases
        ++ " globalTargets="
        ++ String.fromInt m.globalTargets
        ++ " kernelTargets="
        ++ String.fromInt m.kernelTargets
        ++ " chainsMax="
        ++ String.fromInt m.chainsMax
        ++ " cycles="
        ++ String.fromInt m.cycles
        ++ " callsRewritten="
        ++ String.fromInt m.callsRewritten
        ++ " callsRewrittenKernel="
        ++ String.fromInt m.callsRewrittenKernel
        ++ " callsKeptKernelPartial="
        ++ String.fromInt m.callsKeptKernelPartial
        ++ " callsKeptKernelPoly="
        ++ String.fromInt m.callsKeptKernelPoly
        ++ " callsKeptKernelMeta="
        ++ String.fromInt m.callsKeptKernelMeta
        ++ " argRefsRewritten="
        ++ String.fromInt m.argRefsRewritten
        ++ " argRefsKeptKernel="
        ++ String.fromInt m.argRefsKeptKernel
        ++ " depsExtended="
        ++ String.fromInt m.depsExtended
        ++ " bodiesSeen="
        ++ String.fromInt m.bodiesSeen
        ++ "\n  top: "
        ++ topTargets


{-| Renders the η-expansion census line, with the 20 names expanded most often and the
20 most often declined as not cheap. The line opens `pre-eta:` when `enabled`,
and `pre-eta-census:` when not, in which case the counts are of what the pass
would have rewritten.
-}
renderPreEtaReport : Bool -> EtaExpand.Metrics -> String
renderPreEtaReport enabled m =
    let
        topExpanded =
            Dict.toList m.byName
                |> List.sortBy (\( _, n ) -> negate n)
                |> List.take 20
                |> List.map (\( name, n ) -> name ++ "=" ++ String.fromInt n)
                |> String.join " "

        topDeclined =
            Dict.toList m.notCheapByName
                |> List.sortBy (\( _, n ) -> negate n)
                |> List.take 20
                |> List.map (\( name, n ) -> name ++ "=" ++ String.fromInt n)
                |> String.join " "

        prefix =
            if enabled then
                "pre-eta: "

            else
                "pre-eta-census: "
    in
    prefix
        ++ "defs="
        ++ String.fromInt m.defs
        ++ " cycleDefs="
        ++ String.fromInt m.cycleDefs
        ++ " conts="
        ++ String.fromInt m.conts
        ++ " merged="
        ++ String.fromInt m.merged
        ++ " pushed="
        ++ String.fromInt m.pushed
        ++ " declined.notCheap="
        ++ String.fromInt m.notCheap
        ++ " declined.noDeficit="
        ++ String.fromInt m.noDeficit
        ++ " declined.noSpine="
        ++ String.fromInt m.noSpine
        ++ " declined.tailDef="
        ++ String.fromInt m.tailDef
        ++ " declined.cycleValue="
        ++ String.fromInt m.cycleValue
        ++ " declined.kernelAlias="
        ++ String.fromInt m.kernelAlias
        ++ " declined.ctorAlias="
        ++ String.fromInt m.ctorAlias
        ++ " declined.noPeel="
        ++ String.fromInt m.noPeel
        ++ " declined.arityCap="
        ++ String.fromInt m.declinedArityCap
        ++ " bodiesSeen="
        ++ String.fromInt m.bodiesSeen
        ++ "\n  deficit: 1="
        ++ String.fromInt m.deficit1
        ++ " 2="
        ++ String.fromInt m.deficit2
        ++ " 3+="
        ++ String.fromInt m.deficit3
        ++ "   cheapShare="
        ++ String.fromInt m.cheapYes
        ++ "/"
        ++ String.fromInt m.cheapSeen
        ++ "\n  top: "
        ++ topExpanded
        ++ "\n  topDeclined: "
        ++ topDeclined


{-| Renders the closed-lambda-argument census line, `pre-lift-census:`, with the
20 callees with the largest liftable and loopifiable counts. No transform
stands behind it.
-}
renderPreLiftReport : LiftClosedArgs.Metrics -> String
renderPreLiftReport m =
    let
        topBy d =
            Dict.toList d
                |> List.sortBy (\( _, n ) -> negate n)
                |> List.take 20
                |> List.map (\( name, n ) -> name ++ "=" ++ String.fromInt n)
                |> String.join " "
    in
    "pre-lift-census: candidates="
        ++ String.fromInt m.candidates
        ++ " closed="
        ++ String.fromInt m.closed
        ++ " capturing="
        ++ String.fromInt m.capturing
        ++ " liftable="
        ++ String.fromInt m.liftable
        ++ " declined.cycle="
        ++ String.fromInt m.declinedCycle
        ++ " declined.tailDef="
        ++ String.fromInt m.declinedTailDef
        ++ " declined.varCycle="
        ++ String.fromInt m.declinedVarCycle
        ++ " declined.loopifiableCallee="
        ++ String.fromInt m.declinedLoopifiable
        ++ " lambdasSeen="
        ++ String.fromInt m.lambdasSeen
        ++ " callsSeen="
        ++ String.fromInt m.callsSeen
        ++ " recursiveGlobals="
        ++ String.fromInt m.recursiveGlobals
        ++ " loopifiableGlobals="
        ++ String.fromInt m.loopifiableGlobals
        ++ "\n  liftable by callee: "
        ++ topBy m.byCallee
        ++ "\n  loopifiable by callee: "
        ++ topBy m.byCalleeLoopifiable


{-| Renders the pre-mono inliner's census: the `pre-inline-simplify:` line with its
counts and most inlined callees, followed by breakdowns of the calls and
candidates it declined.
-}
renderPreInlineReport : InlineSimplify.Metrics -> String
renderPreInlineReport m =
    let
        topCallees =
            Dict.toList m.inlinedByCallee
                |> List.sortBy (\( _, n ) -> negate n)
                |> List.take 20
                |> List.map (\( callee, n ) -> callee ++ "=" ++ String.fromInt n)
                |> String.join " "
    in
    "pre-inline-simplify: inlined="
        ++ String.fromInt m.inlineCount
        ++ " candidates="
        ++ String.fromInt m.candidates
        ++ " recursiveSkipped="
        ++ String.fromInt m.recursiveSkipped
        ++ " overBudget="
        ++ String.fromInt m.overBudget
        ++ " polymorphic="
        ++ String.fromInt m.polymorphic
        ++ " polyKernel="
        ++ String.fromInt m.polyKernel
        ++ " rowPoly="
        ++ String.fromInt m.rowPoly
        ++ " superVar="
        ++ String.fromInt m.superVar
        ++ " hofParam="
        ++ String.fromInt m.hofParam
        ++ " undetermined="
        ++ String.fromInt m.undetermined
        ++ " bodiesSeen="
        ++ String.fromInt m.bodiesSeen
        ++ "\n  top: "
        ++ topCallees
        ++ "\npre-inline Q1: undCallerPoly="
        ++ String.fromInt m.undCallerPoly
        ++ " undLocal="
        ++ String.fromInt m.undLocal
        ++ " undBodyOnly="
        ++ String.fromInt m.undBodyOnly
        ++ " undLeak(annBinders=0)="
        ++ String.fromInt m.undLeak
        ++ " overBudget(11-15,16-25,26-50,>50)="
        ++ (case m.overBudgetBuckets of
                ( b1, b2, ( b3, b4 ) ) ->
                    String.join "," (List.map String.fromInt [ b1, b2, b3, b4 ])
           )
        ++ " hofArg(lambda,global,other)="
        ++ String.join "," (List.map String.fromInt [ m.hofArgLambda, m.hofArgGlobal, m.hofArgOther ])
        ++ "\n  undeterminedByCallee: "
        ++ top 40 m.undeterminedByCallee
        ++ "\n  undCallerPolyByCallee: "
        ++ top 40 m.undCallerPolyByCallee
        ++ "\n  undLocalByCallee: "
        ++ top 60 m.undLocalByCallee
        ++ "\n  undBodyOnlyByCallee: "
        ++ top 40 m.undBodyOnlyByCallee
        ++ "\n  hofNames: "
        ++ String.join " " m.hofNames
        ++ "\n  polyKernelNames: "
        ++ String.join " " m.polyKernelNames
        ++ "\n  superVarNames: "
        ++ String.join " " m.superVarNames
        ++ "\n  overBudgetCosts: "
        ++ (m.overBudgetCosts
                |> List.sortBy Tuple.second
                |> List.map (\( n, c ) -> n ++ "=" ++ String.fromInt c)
                |> String.join " "
           )


{-| Returns the `n` entries of `d` with the largest counts, largest first, as
space-separated `k=v` tokens.
-}
top : Int -> Dict String Int -> String
top n d =
    Dict.toList d
        |> List.sortBy (\( _, v ) -> negate v)
        |> List.take n
        |> List.map (\( k, v ) -> k ++ "=" ++ String.fromInt v)
        |> String.join " "


{-| Renders the prune census line from the graph `before` and `after` the prune:
how many specializations were removed and kept, and the 20 globals that lost the
most. A removed specialization is counted under its global in `before`'s
registry, or under `?` when it has none.
-}
renderPruneReport : Mono.MonoGraph -> Mono.MonoGraph -> String
renderPruneReport (Mono.MonoGraph before) (Mono.MonoGraph after) =
    let
        ( prunedCount, keptCount, byGlobal ) =
            Array.foldl
                (\entry ( specId, ( nPruned, nKept, acc ) ) ->
                    case entry of
                        Nothing ->
                            ( specId + 1, ( nPruned, nKept, acc ) )

                        Just _ ->
                            case Array.get specId after.nodes |> Maybe.andThen identity of
                                Just _ ->
                                    ( specId + 1, ( nPruned, nKept + 1, acc ) )

                                Nothing ->
                                    let
                                        name =
                                            case Registry.globalAt specId before.registry of
                                                Just g ->
                                                    Mono.toComparableGlobal g

                                                Nothing ->
                                                    "?"
                                    in
                                    ( specId + 1
                                    , ( nPruned + 1
                                      , nKept
                                      , Dict.update name (\v -> Just (1 + Maybe.withDefault 0 v)) acc
                                      )
                                    )
                )
                ( 0, ( 0, 0, Dict.empty ) )
                before.nodes
                |> Tuple.second

        topPruned =
            Dict.toList byGlobal
                |> List.sortBy (\( _, n ) -> negate n)
                |> List.take 20
                |> List.map (\( name, n ) -> name ++ "=" ++ String.fromInt n)
                |> String.join " "
    in
    "post-inline-prune: pruned="
        ++ String.fromInt prunedCount
        ++ " kept="
        ++ String.fromInt keptCount
        ++ "\n  top pruned globals: "
        ++ (if String.isEmpty topPruned then
                "(none)"

            else
                topPruned
           )


{-| Renders the post-mono inliner's census lines: every inlined callee, the pass
metrics, the identity-clearing reshapes, the uids of returned reshapes, the
inline redundancy counts, the top 20 callees, the residual closures and the
function results.

Most counts are the metrics `m`. The number of closures remaining, the places
where reshaped closures are found, the residual closures and the function results
are taken of `graph`.

-}
renderInlineReportWith : Config.InlineConfig -> MonoInlineSimplify.Metrics -> Mono.MonoGraph -> String
renderInlineReportWith inlineConfig m graph =
    let
        topCallees =
            Dict.toList m.inlinedByCallee
                |> List.sortBy (\( _, n ) -> negate n)
                |> List.take 20
                |> List.map (\( callee, n ) -> callee ++ "=" ++ String.fromInt n)
                |> String.join " "

        taxonomy =
            InlineCensus.residualTaxonomy inlineConfig graph
                |> List.map (\( bucket, n ) -> bucket ++ "=" ++ String.fromInt n)
                |> String.join " "

        fnResults =
            InlineCensus.functionResultCensus graph
                |> List.map (\( bucket, n ) -> bucket ++ "=" ++ String.fromInt n)
                |> String.join " "
    in
    String.join "\n"
        [ "inline all callees: "
            ++ (Dict.toList m.inlinedByCallee
                    |> List.sortBy (\( _, n ) -> negate n)
                    |> List.map (\( callee, n ) -> callee ++ "=" ++ String.fromInt n)
                    |> String.join " "
               )
        , "inline-simplify: inlined="
            ++ String.fromInt m.inlineCount
            ++ " beta="
            ++ String.fromInt m.betaReductions
            ++ " betaForwards="
            ++ String.fromInt m.betaForwards
            ++ " partialMerges="
            ++ String.fromInt m.partialMerges
            ++ " loopified="
            ++ String.fromInt m.hofLoopified
            ++ "/"
            ++ String.fromInt m.loopifiable
            ++ " letDCE="
            ++ String.fromInt m.letEliminations
            ++ " kernelLetDCE="
            ++ String.fromInt m.kernelLetDCE
            ++ " deadLets="
            ++ String.fromInt m.deadLets
            ++ " deadBareKernelVar="
            ++ String.fromInt m.deadBareKernelVar
            ++ " deadDroppableKernelLets="
            ++ String.fromInt m.deadDroppableKernelLets
            ++ " closureDCE="
            ++ String.fromInt m.closureDCE
            ++ " raised="
            ++ String.fromInt m.arityRaised
            ++ " raiseSkipped="
            ++ String.fromInt m.arityRaiseSkipped
            ++ " declinedPreserveSets="
            ++ String.fromInt m.declinedPreserveSets
            ++ " declinedArityCap="
            ++ String.fromInt m.declinedArityCap
            ++ " closuresRemaining="
            ++ String.fromInt (InlineCensus.countClosures graph)
        , "inline reshapes (P0 axis 1: identity-clearing reshapes; axis 2: residual use shape): cleared="
            ++ String.fromInt
                (Dict.foldl
                    (\k c a ->
                        if String.startsWith "RESHAPES|" k then
                            a

                        else
                            a + c
                    )
                    0
                    m.clearedMembers
                )
            ++ " reshapesTotal="
            ++ String.fromInt
                (Dict.foldl
                    (\k c a ->
                        if String.startsWith "RESHAPES|" k then
                            a + c

                        else
                            a
                    )
                    0
                    m.clearedMembers
                )
            ++ " bySite="
            ++ (Dict.toList m.clearedMembers
                    |> List.filter (\( k, _ ) -> String.startsWith "RESHAPES|" k)
                    |> List.map (\( k, c ) -> String.dropLeft 9 k ++ ":" ++ String.fromInt c)
                    |> String.join ","
               )
            ++ " | "
            ++ (let
                    axis2 =
                        InlineCensus.reshapeCensus m.clearedMembers graph

                    shown =
                        Dict.toList axis2
                            |> List.map (\( k, c ) -> k ++ "=" ++ String.fromInt c)
                            |> String.join " "
                in
                if String.isEmpty shown then
                    "(no residuals located)"

                else
                    shown
               )
        , "inline reshapes RETURNED uids (P0 §7.3 join key for ECO_DISPATCH_STATS): "
            ++ (let
                    us =
                        InlineCensus.reshapeReturnedUids m.clearedMembers graph
                in
                if List.isEmpty us then
                    "(none)"

                else
                    String.join "," (List.map String.fromInt us)
               )
        , "inline P0 redundancy (plans/pre-mono-inline-simplify.md §8): inlines="
            ++ String.fromInt m.inlineCount
            ++ " distinctSourceSites="
            ++ String.fromInt (Dict.size m.inlineSourceSites)
            ++ " distinctCallees="
            ++ String.fromInt (Dict.size m.inlinedByCallee)
        , "inline top callees: "
            ++ (if String.isEmpty topCallees then
                    "(none)"

                else
                    topCallees
               )
        , "residual closures: "
            ++ (if String.isEmpty taxonomy then
                    "(none)"

                else
                    taxonomy
               )
        , "function results: "
            ++ (if String.isEmpty fnResults then
                    "(none)"

                else
                    fnResults
               )
        ]


{-| Runs global optimization (`Compiler.Pipeline.Steps.globalOptCore`, then `cse`,
`dedupe` and `hoist`) and writes its census lines, returning the final graph.

Each piece is its own step, so that its input graph can be collected once the
next piece has its output. A census that needs an intermediate graph is
rendered in the step where that graph is alive, and every line is written by
the last step. `mapTemplateCfg` is the whole build configuration; the other
configuration arguments are parts of it.

-}
runGlobalOptPhase : Maybe GivenRows.Rows -> Config.EcoConfig -> Bool -> Bool -> Config.BorrowConfig -> Config.CafMemoConfig -> Config.CseConfig -> FEStats.Handle -> ( Mono.MonoGraph, Maybe Gather.Gathered ) -> Task Exit.Generate MonoBuildResult
runGlobalOptPhase rows mapTemplateCfg lssReport listReport borrowCfg cafMemo cseCfg stats ( simplifiedGraph, facts0 ) =
    let
        cfg : GlobalOptCfg
        cfg =
            { mapTemplateCfg = mapTemplateCfg
            , lssReport = lssReport
            , listReport = listReport
            , borrowCfg = borrowCfg
            , cafMemo = cafMemo
            , cseCfg = cseCfg
            }
    in
    FEStats.withPhaseLazy stats
        FEStats.PhaseGlobalOpt
        (\() ->
            stageRows mapTemplateCfg ".results" (\() -> StageDump.results simplifiedGraph)
                |> Task.andThen (\_ -> globalOptCoreStep rows mapTemplateCfg simplifiedGraph facts0)
                |> Task.andThen
                    (\( optimized, facts ) ->
                        globalOptCseStep cfg optimized
                            |> Task.andThen (globalOptDedupeStep cfg)
                            |> Task.andThen (globalOptHoistStep cfg)
                            |> Task.andThen (globalOptReportStep cfg)
                            |> Task.map (\result -> { result | facts = facts })
                    )
        )


{-| Runs the core of global optimization as a step, with its rows of the facts.
-}
globalOptCoreStep : Maybe GivenRows.Rows -> Config.EcoConfig -> Mono.MonoGraph -> Maybe Gather.Gathered -> Task x ( ( Mono.MonoGraph, MonoGlobalOptimize.GlobalOptStats ), Maybe Gather.Gathered )
globalOptCoreStep rows ecoConfig graph facts0 =
    case Steps.globalOptCoreWithStages rows ecoConfig graph of
        ( optimized, goStats, stages ) ->
            addFacts "rows: optimizer" (Gather.optimized { given = graph, before = stages.before, stamped = stages.stamped }) facts0
                |> Task.map (\facts -> ( ( optimized, goStats ), facts ))


{-| The configuration the global optimization steps read, kept apart from any graph
so that no step captures one. `mapTemplateCfg` is the whole `EcoConfig`.
-}
type alias GlobalOptCfg =
    { mapTemplateCfg : Config.EcoConfig
    , lssReport : Bool
    , listReport : Bool
    , borrowCfg : Config.BorrowConfig
    , cafMemo : Config.CafMemoConfig
    , cseCfg : Config.CseConfig
    }


{-| What the global optimization steps carry besides the current graph: each
piece's statistics and the census text already rendered. A name for
`Compiler.Pipeline.Steps.GlobalOptResult`.
-}
type alias GlobalOptCarry =
    Steps.GlobalOptResult


{-| Runs common subexpression elimination (`Compiler.Pipeline.Steps.cse`) as a step.
-}
globalOptCseStep : GlobalOptCfg -> ( Mono.MonoGraph, MonoGlobalOptimize.GlobalOptStats ) -> Task x ( Mono.MonoGraph, GlobalOptCarry )
globalOptCseStep cfg goResult =
    Task.succeed (Steps.cse cfg.mapTemplateCfg goResult)


{-| Runs CAF dedupe and the pre-hoist CAF census (`Compiler.Pipeline.Steps.dedupe`) as a step.
-}
globalOptDedupeStep : GlobalOptCfg -> ( Mono.MonoGraph, GlobalOptCarry ) -> Task x ( Mono.MonoGraph, GlobalOptCarry )
globalOptDedupeStep cfg cseResult =
    Task.succeed (Steps.dedupe cfg.mapTemplateCfg cseResult)


{-| Runs CAF hoisting (`Compiler.Pipeline.Steps.hoist`), in the mode the
configuration selects, as a step.
-}
globalOptHoistStep : GlobalOptCfg -> ( Mono.MonoGraph, GlobalOptCarry ) -> Task x ( Mono.MonoGraph, GlobalOptCarry )
globalOptHoistStep cfg dedupeResult =
    Task.succeed (Steps.hoist cfg.mapTemplateCfg dedupeResult)


{-| Writes the global optimization census lines to stderr and returns the final
graph, with no `namesRows`.

The lines come in this order: CAF dedupe statistics, when that pass is on; CSE
statistics (`cse.report`, with the pass or its hash merging on); the CSE census;
the pre-hoist CAF census; CAF hoist statistics, when full hoisting is on; the
post-hoist CAF census, when both `cafMemo.census` and full hoisting are on; the
list combinator, list template and callback censuses (`list.report`); the
`lss globalopt:` line with the AbiCloning census (`mono.lss.report`); the
generic-call census (`mono.stagingReport`) and the borrow census
(`borrow.report`).

-}
globalOptReportStep : GlobalOptCfg -> ( Mono.MonoGraph, GlobalOptCarry ) -> Task Exit.Generate MonoBuildResult
globalOptReportStep cfg ( hoistedGraph, carry ) =
    let
        { lssReport, listReport, borrowCfg, cafMemo, cseCfg, mapTemplateCfg } =
            cfg

        { goStats, cseStats, dedupeStats, hoistStats } =
            carry

        censusCfg =
            { minNodes = cafMemo.hoist.minNodes }

        result =
            { monoGraph = hoistedGraph

            -- `monoPipelineFrom` sets these two.
            , facts = Nothing
            , files = Nothing
            , before = Nothing
            , again = Nothing
            , partial = Nothing
            , namesRows = []
            , reuse = { identity = Nothing, fallback = Nothing, work = SpecState.noWork }
            , entryHome = ModuleName.Canonical ( "", "" ) ""
            }

        writeLnErr line =
            Task.io (System.IO.writeLn System.IO.stderr line)

        writeMaybe maybeLine =
            case maybeLine of
                Just line ->
                    writeLnErr line

                Nothing ->
                    Task.succeed ()

        cseCensus =
            carry.cseCensus

        cafCensusPre =
            carry.cafCensusPre
    in
    (if cafMemo.dedupe then
        writeLnErr (CafDedupeRun.renderStats dedupeStats)

     else
        Task.succeed ()
    )
        |> Task.andThen
            (\_ ->
                if cseCfg.report && (cseCfg.enabled || cseCfg.hashMerge) then
                    writeLnErr (MonoCse.renderStats cseStats)

                else
                    Task.succeed ()
            )
        |> Task.andThen (\_ -> writeMaybe cseCensus)
        |> Task.andThen (\_ -> writeMaybe cafCensusPre)
        |> Task.andThen
            (\_ ->
                if cafMemo.hoist.enabled then
                    writeLnErr (CafHoist.renderStats hoistStats)

                else
                    Task.succeed ()
            )
        |> Task.andThen
            (\_ ->
                if cafMemo.census && cafMemo.hoist.enabled then
                    writeLnErr (CafCensus.report "caf-census(post-hoist)" censusCfg hoistedGraph)

                else
                    Task.succeed ()
            )
        |> Task.andThen
            (\_ ->
                if listReport then
                    writeLnErr (ListCombinatorsRun.report hoistedGraph)

                else
                    Task.succeed ()
            )
        |> Task.andThen
            (\_ ->
                if listReport then
                    -- Derived here from the final graph rather than taken
                    -- from the backend, which derives it again for emission.
                    writeLnErr
                        (ListTemplateRun.report mapTemplateCfg hoistedGraph)
                        |> Task.andThen (\_ -> writeLnErr (AbiCloning.renderCallbackCensus goStats.abiCloning))

                else
                    Task.succeed ()
            )
        |> Task.andThen
            (\_ ->
                if lssReport then
                    Task.io
                        (System.IO.writeLn System.IO.stderr
                            ("lss globalopt: dispatchUpgraded="
                                ++ String.fromInt goStats.abiCloning.dispatchUpgraded
                                ++ " stampedPapPrefix="
                                ++ String.fromInt goStats.abiCloning.stampedPapPrefix
                                ++ " stampedPapGlobal="
                                ++ String.fromInt goStats.abiCloning.stampedPapGlobal
                                ++ " stampedStaged="
                                ++ String.fromInt goStats.abiCloning.stampedStaged
                                ++ " declinedBlocked="
                                ++ String.fromInt goStats.abiCloning.declinedBlocked
                                ++ " declinedNoInstance="
                                ++ String.fromInt goStats.abiCloning.declinedNoInstance
                                ++ " declinedShape="
                                ++ String.fromInt goStats.abiCloning.declinedShape
                                ++ " (arity="
                                ++ String.fromInt goStats.abiCloning.declinedShapeArity
                                ++ " [under="
                                ++ String.fromInt goStats.abiCloning.declinedShapeArityUnder
                                ++ " over="
                                ++ String.fromInt goStats.abiCloning.declinedShapeArityOver
                                ++ "] bucketMiss="
                                ++ String.fromInt goStats.abiCloning.declinedShapeBucketMiss
                                ++ " layout="
                                ++ String.fromInt goStats.abiCloning.declinedShapeLayout
                                ++ " char="
                                ++ String.fromInt goStats.abiCloning.declinedShapeChar
                                ++ ") declinedAbiMismatch="
                                ++ String.fromInt goStats.abiCloning.declinedAbiMismatch
                                ++ " declinedBodyMismatch="
                                ++ String.fromInt goStats.abiCloning.declinedBodyMismatch
                                ++ " devirtPost(fn/ctor/noSpec/ambiguous)="
                                ++ String.fromInt goStats.abiCloning.devirtPost.fn
                                ++ "/"
                                ++ String.fromInt goStats.abiCloning.devirtPost.ctor
                                ++ "/"
                                ++ String.fromInt goStats.abiCloning.devirtPost.noSpec
                                ++ "/"
                                ++ String.fromInt goStats.abiCloning.devirtPost.ambiguous
                                ++ " multiInstanceGroups="
                                ++ String.fromInt goStats.abiCloning.multiInstanceGroups
                                ++ "\n"
                                ++ abiCensusLines goStats.abiCloning
                            )
                        )
                        |> Task.map (\_ -> result)

                else
                    Task.succeed result
            )
        |> Task.andThen
            (\_ ->
                if mapTemplateCfg.mono.stagingReport then
                    writeLnErr (stagingCensusLine goStats)
                        |> Task.map (\_ -> result)

                else
                    Task.succeed result
            )
        |> Task.andThen
            (\_ ->
                if borrowCfg.report then
                    writeLnErr (Borrow.renderStats goStats.borrow)
                        |> Task.map (\_ -> result)

                else
                    Task.succeed result
            )


{-| Renders the generic-call census line, `lss gencall:`.
-}
stagingCensusLine : MonoGlobalOptimize.GlobalOptStats -> String
stagingCensusLine goStats =
    "lss gencall: " ++ GenCallCensus.render goStats.genCalls


{-| Renders the AbiCloning census lines that follow the `lss globalopt:` line:
declines and blocked members by member, call sites with several candidate
members, callee shapes, and the instance-qualified tables.

Two labels state a smaller count than their line can hold:
`noInstance by host+guard top80` takes up to 400,000 entries, and
`declines by host top60` up to 4,000.

-}
abiCensusLines : AbiCloning.AbiCloningStats -> String
abiCensusLines abi =
    let
        lambdaSym lid =
            case lid of
                Mono.AnonymousLambda home uid ->
                    MLIRNames.canonicalToMLIRName home ++ "_lambda_" ++ String.fromInt uid

        repsFor mid =
            Dict.get mid abi.memberReps
                |> Maybe.withDefault []
                |> List.take 4
                |> List.map lambdaSym
                |> String.join ","

        topOf d n =
            Dict.toList d
                |> List.sortBy (\( _, c ) -> negate c)
                |> List.take n

        declineTop =
            topOf abi.declineByMember 20
                |> List.map (\( mid, c ) -> String.fromInt mid ++ ":" ++ String.fromInt c ++ ":" ++ repsFor mid)
                |> String.join " "

        multiHist =
            Dict.toList abi.multiSetSiteHist
                |> List.map (\( k, c ) -> String.fromInt k ++ "->" ++ String.fromInt c)
                |> String.join " "

        multiTop =
            topOf abi.multiSetMembers 12
                |> List.map (\( mid, c ) -> String.fromInt mid ++ ":" ++ String.fromInt c ++ ":" ++ repsFor mid)
                |> String.join " "

        shapes =
            Dict.toList abi.topSiteShapes
                |> List.sortBy (\( _, c ) -> negate c)
                |> List.map (\( k, c ) -> k ++ "=" ++ String.fromInt c)
                |> String.join " "

        unknownShapes =
            Dict.toList abi.varSiteShapes
                |> List.sortBy (\( _, c ) -> negate c)
                |> List.map (\( k, c ) -> k ++ "=" ++ String.fromInt c)
                |> String.join " "

        iqHosts =
            Dict.toList abi.instQual.byHost
                |> List.filter (\( k, _ ) -> not (String.endsWith "|stamped" k))
                |> List.sortBy (\( _, c ) -> negate c)
                |> List.take 4000
                |> List.map (\( k, c ) -> k ++ "=" ++ String.fromInt c)
                |> String.join " "

        iqArityOverHosts =
            byReason "|arityOver" 80

        iqNoInstanceHosts =
            byReason "|noInstance" 40

        byReason suffix n =
            Dict.toList abi.instQual.byHost
                |> List.filter (\( k, _ ) -> String.endsWith suffix k)
                |> List.sortBy (\( _, c ) -> negate c)
                |> List.take n
                |> List.map (\( k, c ) -> k ++ "=" ++ String.fromInt c)
                |> String.join " "

        blockedLine =
            abi.blockedMembers
                |> List.map
                    (\( mid, maybeBlocker ) ->
                        String.fromInt mid
                            ++ ":"
                            ++ (case maybeBlocker of
                                    Just lid ->
                                        lambdaSym lid

                                    Nothing ->
                                        "(mu-tie)"
                               )
                    )
                |> String.join " "
    in
    String.join "\n"
        [ "lss census declineByMember top20 (member:count:repSyms): " ++ declineTop
        , "lss census blockedMembers (member:blockerSym): "
            ++ (if String.isEmpty blockedLine then
                    "(none)"

                else
                    blockedLine
               )
        , "lss census multiSetSites |set|->sites: "
            ++ (if String.isEmpty multiHist then
                    "(none)"

                else
                    multiHist
               )
        , "lss census multiSiteShapes (one MSITE line per shape; sites<TAB>size|kinds|nIds|identities):\n"
            ++ (let
                    rows =
                        List.sortBy (\( _, n ) -> -n) (Dict.toList abi.instQual.multiSites)
                in
                if List.isEmpty rows then
                    "MSITE\t(none)\t0"

                else
                    String.join "\n"
                        (List.map
                            (\( k, n ) -> "MSITE\t" ++ String.fromInt n ++ "\t" ++ k)
                            rows
                        )
               )
        , "lss census multiSetMembers top12 (member:count:repSyms): "
            ++ (if String.isEmpty multiTop then
                    "(none)"

                else
                    multiTop
               )
        , "lss census topSiteShapes (LTop callee shapes): "
            ++ (if String.isEmpty shapes then
                    "(none)"

                else
                    shapes
               )
        , "lss census instQual noInstance GUARD TOTALS (UNTRUNCATED - a take ranked by site count silently hides fragmented hosts): "
            ++ (let
                    -- A key is `<host>|<why>`, and `why` may itself contain `|`.
                    whyOf k =
                        String.join "|" (List.drop 1 (String.split "|" k))

                    tot =
                        Dict.foldl
                            (\k c acc -> Dict.update (whyOf k) (\v -> Just (Maybe.withDefault 0 v + c)) acc)
                            Dict.empty
                            abi.instQual.niGuard
                in
                Dict.toList tot
                    |> List.sortBy (\( _, c ) -> negate c)
                    |> List.map (\( k, c ) -> k ++ "=" ++ String.fromInt c)
                    |> String.join " "
               )
        , "lss census instQual noInstance by host+guard top80: "
            ++ (let
                    g =
                        Dict.toList abi.instQual.niGuard
                            |> List.sortBy (\( _, c ) -> negate c)
                            |> List.take 400000
                            |> List.map (\( k, c ) -> k ++ "=" ++ String.fromInt c)
                            |> String.join " "
                in
                if String.isEmpty g then
                    "(none)"

                else
                    g
               )
        , "lss census instQual g1absentl SHAPE (callee shape|argCount) + distinct members: "
            ++ (let
                    pick pre =
                        Dict.toList abi.instQual.absentL
                            |> List.filter (\( k, _ ) -> String.startsWith pre k)

                    members =
                        pick "M|"

                    sites =
                        List.foldl (\( _, c ) a -> a + c) 0 members

                    render rows =
                        rows
                            |> List.sortBy (\( _, c ) -> negate c)
                            |> List.take 40
                            |> List.map (\( k, c ) -> String.dropLeft 2 k ++ "=" ++ String.fromInt c)
                            |> String.join " "
                in
                "sites="
                    ++ String.fromInt sites
                    ++ " distinctMembers="
                    ++ String.fromInt (List.length members)
                    ++ "  shapes: "
                    ++ render (pick "S|")
                    ++ "\n  by host+shape: "
                    ++ render (pick "H|")
                    ++ "\n  key shape: "
                    ++ render (pick "K|")
                    ++ "\n  source lambda's closures now: "
                    ++ render (pick "R|")
                    ++ "\n  members (id=sites): "
                    ++ (members
                            |> List.sortBy (\( _, c ) -> negate c)
                            |> List.take 2000
                            |> List.map (\( k, c ) -> String.dropLeft 2 k ++ "=" ++ String.fromInt c)
                            |> String.join " "
                       )
                    ++ "\n  sites (T|host|spec|member|outcome): "
                    ++ (pick "T|"
                            |> List.take 60000
                            |> List.map (\( k, c ) -> String.dropLeft 2 k ++ "=" ++ String.fromInt c)
                            |> String.join " "
                       )
                    ++ "\n  indexed members (I|id|rep uids|n): "
                    ++ (pick "I|"
                            |> List.take 6000
                            |> List.map (\( k, _ ) -> String.dropLeft 2 k)
                            |> String.join " "
                       )
               )
        , "lss census instQual flatStamped: " ++ String.fromInt abi.instQual.flatStamped
        , "lss census instQual overApply shape (firstStage->argCount|peel|reason): "
            ++ (let
                    sh =
                        Dict.toList abi.instQual.shape
                            |> List.sortBy (\( _, c ) -> negate c)
                            |> List.take 4000
                            |> List.map (\( k, c ) -> k ++ "=" ++ String.fromInt c)
                            |> String.join " "
                in
                if String.isEmpty sh then
                    "(none)"

                else
                    sh
               )
        , "lss census instQual arityOver by host top80: "
            ++ (if String.isEmpty iqArityOverHosts then
                    "(none)"

                else
                    iqArityOverHosts
               )
        , "lss census instQual noInstance by host top40: "
            ++ (if String.isEmpty iqNoInstanceHosts then
                    "(none)"

                else
                    iqNoInstanceHosts
               )
        , "lss census instQual declines by host top60: "
            ++ (if String.isEmpty iqHosts then
                    "(none)"

                else
                    iqHosts
               )
        , "lss census varSiteShapes (LVar callee shapes): "
            ++ (if String.isEmpty unknownShapes then
                    "(none)"

                else
                    unknownShapes
               )
        ]


{-| Monomorphizes and optimizes the program of the build's artifacts and writes it to
`target` as MLIR text, in chunks as it is generated.

`debugPolicy` says whether the project may use `Debug`. `localPackages` must be
the linked local packages the details were made with. The censuses and dumps the
configuration asks for are written on the way.

-}
writeMonoMlirStreaming :
    DebugPolicy
    -> Config.EcoConfig
    -> FEStats.Handle
    -> FilePath
    -> Maybe String
    -> List ( Pkg.Name, FilePath )
    -> Details.Details
    -> Build.Artifacts
    -> FilePath
    -> Task Exit.Generate ()
writeMonoMlirStreaming =
    writeProgram Text


{-| Builds the program as `writeMonoMlirStreaming` does and writes it to `target`
as MLIR bytecode. When nothing has changed since the last build that kept its output,
that output is written instead.
-}
writeMonoMlirStreamingBytecode :
    DebugPolicy
    -> Config.EcoConfig
    -> FEStats.Handle
    -> FilePath
    -> Maybe String
    -> List ( Pkg.Name, FilePath )
    -> Details.Details
    -> Build.Artifacts
    -> FilePath
    -> Task Exit.Generate ()
writeMonoMlirStreamingBytecode =
    writeProgram Bytecode


{-| The form MLIR is written in. Only bytecode uses the fragment cache and is kept for
the next build.
-}
type Form
    = Text
    | Bytecode


writeProgram :
    Form
    -> DebugPolicy
    -> Config.EcoConfig
    -> FEStats.Handle
    -> FilePath
    -> Maybe String
    -> List ( Pkg.Name, FilePath )
    -> Details.Details
    -> Build.Artifacts
    -> FilePath
    -> Task Exit.Generate ()
writeProgram form debugPolicy ecoConfig stats root maybeBuildDir localPackages details ((Build.Artifacts { pkg, roots, modules }) as artifacts) target =
    let
        cacheRoot : FilePath
        cacheRoot =
            Stuff.unitCacheWithBuildDir root maybeBuildDir

        program : KeptOutput.Program
        program =
            { config = ecoConfig
            , debugAllowed = debugPolicy == AllowDebug
            , entryHome = ModuleName.Canonical pkg (rootModuleName (firstRoot roots))
            , roots = List.map rootModuleName (NE.toList roots)
            }

        -- Computed only from the list of modules, so that the closures below do not hold the modules.
        ( moduleCount, compiledCount ) =
            ( List.length modules, List.length (List.filter isFresh modules) )

        printStats : IncrementalStats.EndedAt -> Maybe String -> SpecState.Work -> Int -> { u | replayed : Int, built : Int, pool : MLIR.PoolLookup } -> Task Exit.Generate ()
        printStats endedAt fallback work decoded units =
            if FEStats.isEnabled stats then
                Task.io
                    (System.IO.writeLn System.IO.stderr
                        (IncrementalStats.line
                            { endedAt = endedAt
                            , fallback = fallback
                            , modulesCompiled = compiledCount
                            , modulesDecoded = decoded
                            , unitsReplayed = units.replayed
                            , unitsBuilt = units.built
                            , descriptorPool = units.pool
                            , work = work
                            }
                        )
                    )

            else
                Task.succeed ()

        noUnits : { replayed : Int, built : Int, pool : MLIR.PoolLookup }
        noUnits =
            { replayed = 0, built = 0, pool = MLIR.PoolNotAsked }
    in
    lookForKept form stats cacheRoot root maybeBuildDir localPackages details program modules
        |> Task.andThen
            (\looked ->
                case looked of
                    SameInputs kept entry ->
                        endAtCheck1 stats kept entry program.entryHome target
                            |> Task.andThen (\_ -> printStats IncrementalStats.Check1 Nothing SpecState.noWork 0 noUnits)

                    OtherInputs look ->
                        let
                            -- Not `look` itself, which has the artefacts of the compiled modules.
                            ( maybeKept, fallback ) =
                                ( look.kept, look.fallback )

                            -- A build that leaves work out goes by the output that the last one kept, and keeps its own for the next. One that keeps none
                            -- makes everything, and its facts would be of no use to the next build, which makes everything too. So it writes none.
                            withoutFacts : Bool
                            withoutFacts =
                                FactsMode.modeFor ecoConfig == Config.FactsSkip && not (isJust maybeKept)

                            config : Config.EcoConfig
                            config =
                                if withoutFacts then
                                    let
                                        names : Config.NamesConfig
                                        names =
                                            ecoConfig.names
                                    in
                                    { ecoConfig | names = { names | facts = Config.FactsOff } }

                                else
                                    ecoConfig
                        in
                        (if withoutFacts then
                            factsLine stats "written=0 reason=output-not-kept"

                         else
                            Task.succeed ()
                        )
                            |> Task.andThen (\_ -> buildMonoGraph look debugPolicy config stats root maybeBuildDir localPackages details artifacts)
                            |> Task.andThen
                                (\step ->
                                    case step of
                                        SameProgram entry ->
                                            endAtCheck2 stats maybeKept entry program.entryHome target
                                                |> Task.andThen (\_ -> printStats IncrementalStats.Check2 Nothing SpecState.noWork moduleCount noUnits)

                                        Built result ->
                                            writeBuilt form config stats cacheRoot (isJust maybeKept) result target
                                                |> Task.andThen
                                                    (\written ->
                                                        keepOutput stats maybeKept program.entryHome result.reuse.identity written.output
                                                            |> Task.andThen (\_ -> printStats IncrementalStats.NotEarly (firstJust fallback result.reuse.fallback) result.reuse.work moduleCount written)
                                                    )

                                        FromParts made ->
                                            writeSkipped config stats cacheRoot (isJust maybeKept) made target
                                                |> Task.andThen
                                                    (\written ->
                                                        keepOutput stats maybeKept program.entryHome made.reuse.identity written.output
                                                            |> Task.andThen (\_ -> printStats IncrementalStats.NotEarly (firstJust fallback made.reuse.fallback) made.reuse.work moduleCount written)
                                                    )
                                )
            )


{-| Generates the MLIR of a program and writes it to `target`, with the reports and dumps
that belong to it. In bytecode, the store is swept too; `keeps` is as in `sweepStore`, and
with it the bytes that were written are returned in `output`.
-}
writeBuilt : Form -> Config.EcoConfig -> FEStats.Handle -> FilePath -> Bool -> MonoBuildResult -> FilePath -> Task Exit.Generate { replayed : Int, built : Int, pool : MLIR.PoolLookup, output : Maybe Bytes }
writeBuilt form ecoConfig stats cacheRoot keeps { monoGraph, facts, files, before, again, partial, namesRows, entryHome } target =
    postOptCensus ecoConfig stats monoGraph
        |> Task.andThen
            (\( namesLine, dumpGraphRows ) ->
                FEStats.withPhaseLazy stats
                    FEStats.PhaseMlir
                    (\() ->
                        case form of
                            Text ->
                                File.withStreamingWriter target
                                    (\writeChunk ->
                                        MLIR.streamMlirToWriter ecoConfig monoGraph writeChunk
                                    )
                                    |> Task.map (Tuple.pair Nothing)
                                    |> Task.mapError never

                            Bytecode ->
                                MLIR.streamMlirBytecode ecoConfig (Maybe.withDefault MLIR.WithoutFacts (Maybe.map MLIR.CollectFacts facts)) monoGraph cacheRoot (entryKey entryHome) target
                                    |> Task.map (Tuple.mapFirst Just)
                                    |> Task.mapError never
                    )
                    |> Task.andThen
                        (\( output, generated ) ->
                            writeFacts ecoConfig stats cacheRoot entryHome files before generated.facts
                                |> Task.andThen (\wrote -> checkPartial ecoConfig stats cacheRoot entryHome target partial wrote.index wrote.predicted output |> Task.map (\_ -> wrote))
                                |> Task.andThen (\wrote -> verifyFacts ecoConfig stats cacheRoot entryHome target again generated.facts wrote.names wrote.index output |> Task.map (\_ -> wrote.names))
                                |> Task.map (\names -> ( Maybe.andThen (keptIf keeps) output, { generated | facts = Nothing, cacheUse = Maybe.map (withEntries names) generated.cacheUse } ))
                        )
                    |> Task.andThen
                        (\( output, generated ) ->
                            writeCodegenReports ecoConfig stats generated
                                |> Task.andThen
                                    (\census ->
                                        case form of
                                            Text ->
                                                Task.succeed census

                                            Bytecode ->
                                                sweepStore keeps ecoConfig stats cacheRoot entryHome census
                                    )
                                |> Task.andThen (writeNamesDump ecoConfig namesRows dumpGraphRows)
                                |> Task.andThen
                                    (\census ->
                                        writeNamesCensus namesLine census
                                            |> Task.map (\_ -> { replayed = census.replayed, built = census.built, pool = census.pool, output = output })
                                    )
                        )
            )


{-| Writes what a build made that left out the parts that the edit does not concern (`Skipped`): the output to `target`, then the facts, and then the
manifest of the store with a sweep, as `writeBuilt` does for a build that makes everything. The units that were generated are in the fragment cache
already. When the facts cannot be written the store has those of the last build, which name another state file than this build wrote, so the next
build makes everything.
-}
writeSkipped : Config.EcoConfig -> FEStats.Handle -> FilePath -> Bool -> Skipped -> FilePath -> Task Exit.Generate { replayed : Int, built : Int, pool : MLIR.PoolLookup, output : Maybe Bytes }
writeSkipped ecoConfig stats cacheRoot keeps made target =
    FEStats.withPhaseLazy stats
        FEStats.PhaseMlir
        (\() -> MLIR.writeWhole target made.output.census made.output.bytes |> Task.mapError never)
        |> Task.andThen
            (\generated ->
                FEStats.withPhaseLazy stats
                    FEStats.PhaseFacts
                    (\() ->
                        Task.io
                            (Store.open cacheRoot (Slices.stamp ecoConfig)
                                |> Task.andThen
                                    (\maybeStore ->
                                        case maybeStore of
                                            Just store ->
                                                FactFiles.writeBack store
                                                    (factsKey made.entryHome)
                                                    { parts = List.map (\part -> ( part.file, part.bytes )) made.facts.parts, index = made.facts.index }
                                                    |> Task.map Just

                                            Nothing ->
                                                Task.succeed Nothing
                                    )
                            )
                            |> Task.andThen
                                (\maybeDone ->
                                    case maybeDone of
                                        Just done ->
                                            FEStats.recordDetails stats FEStats.PhaseFacts done.times
                                                |> Task.mapError never
                                                |> Task.andThen (\_ -> factsLine stats done.line)
                                                |> Task.map (\_ -> done.entries)

                                        Nothing ->
                                            factsLine stats "written=0 reason=no-store" |> Task.map (\_ -> [])
                                )
                    )
                    |> Task.map (\names -> { generated | cacheUse = Maybe.map (withEntries names) generated.cacheUse })
            )
        |> Task.andThen (writeCodegenReports ecoConfig stats)
        |> Task.andThen (sweepStore keeps ecoConfig stats cacheRoot made.entryHome)
        |> Task.map (\census -> { replayed = census.replayed, built = census.built, pool = census.pool, output = keptIf keeps made.output.bytes })


withEntries : List String -> StoreSweep.Use -> StoreSweep.Use
withEntries names use =
    { use | entries = names ++ use.entries, wrote = use.wrote || not (List.isEmpty names) }


{-| Writes the facts for the next build, if this build collected some: a file for each part, but for those that are there
from an earlier build, and then the index, which names them all. Returns the names of the files, the parts that the prediction
joined, if the build made one (`checkPrediction`), and the bytes of the index that it wrote, by which a later step knows it from the index of another
build that ran in the meantime (`FactFiles.readIndexOf`).
-}
writeFacts : Config.EcoConfig -> FEStats.Handle -> FilePath -> ModuleName.Canonical -> Maybe Assemble.StateFiles -> Maybe PredictRun.Before -> Maybe Gather.Gathered -> Task Exit.Generate { names : List String, predicted : Maybe (Dict String ( Int, String )), index : Maybe Bytes }
writeFacts ecoConfig stats cacheRoot entryHome maybeFiles maybeBefore maybeFacts =
    case ( maybeFiles, maybeFacts ) of
        ( Just files, Just facts ) ->
            FEStats.withPhaseLazy stats
                FEStats.PhaseFacts
                (\() ->
                    Task.io (Store.open cacheRoot (Slices.stamp ecoConfig) |> Task.andThen (FactFiles.write files facts (factsKey entryHome)))
                        |> Task.andThen
                            (\done ->
                                FEStats.recordDetails stats FEStats.PhaseFacts (List.reverse facts.times ++ done.times)
                                    |> Task.mapError never
                                    |> Task.andThen (\_ -> factsLine stats done.line)
                                    |> Task.andThen (\_ -> checkPrediction ecoConfig stats cacheRoot entryHome done.whole done.index maybeBefore)
                                    |> Task.map (\predicted -> { names = done.entries, predicted = predicted, index = done.index })
                            )
                )

        _ ->
            (case ( ecoConfig.names.facts, FactsMode.refusal ecoConfig ) of
                ( Config.FactsOff, _ ) ->
                    Task.succeed ()

                ( _, Just "incremental-off" ) ->
                    -- A build that keeps nothing for the next one has nothing to say of facts.
                    Task.succeed ()

                ( _, Just reason ) ->
                    factsLine stats ("written=0 reason=" ++ reason)

                ( _, Nothing ) ->
                    factsLine stats "written=0 reason=no-state-file"
            )
                |> Task.map (\_ -> { names = [], predicted = Nothing, index = Nothing })


{-| Works out what the edit can have changed, from the facts of the last build, and fails when this build made something else for a part that was
called unchanged. `maybeIndex` has the bytes of the index that this build wrote.
-}
checkPrediction : Config.EcoConfig -> FEStats.Handle -> FilePath -> ModuleName.Canonical -> Maybe Assemble.Whole -> Maybe Bytes -> Maybe PredictRun.Before -> Task Exit.Generate (Maybe (Dict String ( Int, String )))
checkPrediction ecoConfig stats cacheRoot entryHome maybeWhole maybeIndex maybeBefore =
    case ( maybeWhole, maybeIndex, maybeBefore ) of
        ( Just whole, Just written, Just before ) ->
            Task.io (Store.open cacheRoot (Slices.stamp ecoConfig))
                |> Task.andThen
                    (\maybeStore ->
                        case maybeStore of
                            Just store ->
                                Task.io (PredictRun.run ecoConfig store (factsKey entryHome) written whole before)
                                    |> Task.andThen
                                        (\report ->
                                            factsLine stats report.line
                                                |> Task.andThen
                                                    (\_ ->
                                                        case report.wrong of
                                                            Just what ->
                                                                -- The facts of a build whose check failed do not serve the next build.
                                                                Task.io (FactFiles.spoil store (factsKey entryHome))
                                                                    |> Task.andThen (\_ -> Task.throw (Exit.GenerateMonomorphizationError ("names.facts: " ++ what)))

                                                            Nothing ->
                                                                Task.succeed report.joined
                                                    )
                                        )

                            Nothing ->
                                Task.succeed Nothing
                    )

        _ ->
            Task.succeed Nothing


{-| Compares what the partial run made with what the build made and wrote, and fails when it is not the same. `output` has the bytes of the output that the
build wrote, if it wrote bytecode, and `written` those of the index that it wrote. What the run read and made is written to a file next to `target`.
-}
checkPartial : Config.EcoConfig -> FEStats.Handle -> FilePath -> ModuleName.Canonical -> FilePath -> Maybe Partial -> Maybe Bytes -> Maybe (Dict String ( Int, String )) -> Maybe Bytes -> Task Exit.Generate ()
checkPartial ecoConfig stats cacheRoot entryHome target maybePartial written predicted output =
    case maybePartial of
        Nothing ->
            Task.succeed ()

        Just (Err reason) ->
            factsLine stats ("partial=0 reason=" ++ reason)

        Just (Ok ( begun, run )) ->
            Task.io (Store.open cacheRoot (Slices.stamp ecoConfig))
                |> Task.andThen
                    (\maybeStore ->
                        case maybeStore of
                            Just store ->
                                Task.io (PartialRun.check store (factsKey entryHome) written begun run predicted output) |> Task.map (Tuple.pair maybeStore)

                            Nothing ->
                                Task.succeed ( maybeStore, { lines = [ "partial=1 compared=0 reason=no-store" ], compared = False, wrong = Nothing, files = [] } )
                    )
                |> Task.andThen
                    (\( maybeStore, report ) ->
                        List.foldl (\line -> Task.andThen (\_ -> factsLine stats line)) (Task.succeed ()) report.lines
                            |> Task.andThen (\_ -> writeOptionalDump (target ++ ".partial") (Just (PartialRun.logOf run predicted)))
                            |> Task.andThen
                                (\_ ->
                                    -- The parts that differ, as the partial run made them, for `test/scripts/partial_parts.py`.
                                    List.foldl
                                        (\( i, ( _, bytes ) ) ->
                                            Task.andThen (\_ -> File.writeBinary Bytes.Encode.bytes (target ++ ".partial." ++ String.fromInt i) bytes |> Task.mapError never)
                                        )
                                        (Task.succeed ())
                                        (List.indexedMap Tuple.pair report.files)
                                )
                            |> Task.andThen
                                (\_ ->
                                    case report.wrong of
                                        Just what ->
                                            -- The facts of a build whose check failed do not serve the next build.
                                            (case maybeStore of
                                                Just store ->
                                                    Task.io (FactFiles.spoil store (factsKey entryHome)) |> Task.map (\_ -> ())

                                                Nothing ->
                                                    Task.succeed ()
                                            )
                                                |> Task.andThen (\_ -> Task.throw (Exit.GenerateMonomorphizationError ("names.facts: " ++ what)))

                                        Nothing ->
                                            if report.compared then
                                                factsLine stats "partial=1 compared=1 same=1"

                                            else
                                                Task.succeed ()
                                )
                    )


{-| Reads what the last build left of the facts, when `names.facts` is `predict`, `verify`, `partial` or `skip`, before this build writes its own.
-}
lastFacts : Config.EcoConfig -> FEStats.Handle -> ModuleName.Canonical -> StateFile -> SpecState.Input -> SpecState.Output -> SpecState.Left -> Mono.MonoGraph -> Task x (Maybe PredictRun.Before)
lastFacts ecoConfig stats entryHome stateFile state output left graph =
    case ( List.member (FactsMode.modeFor ecoConfig) [ Config.FactsPredict, Config.FactsVerify, Config.FactsPartial, Config.FactsSkip ], stateFile.place ) of
        ( True, Just { store } ) ->
            FEStats.withPhaseLazy stats
                FEStats.PhaseFacts
                (\() ->
                    Task.io
                        (PredictRun.before store
                            (factsKey entryHome)
                            { state = state.bytes
                            , definitions = Maybe.andThen .bytes state.definitions
                            , now = firstJust output.bytes state.bytes
                            , left = left
                            }
                            graph
                            |> Task.map Just
                        )
                )

        _ ->
            Task.succeed Nothing


{-| Reads the facts that this build has written and makes the output again, with the tables of every step after the monomorphizer made from
them, and fails when it is not the same. The other output stays next to `target` then.

`written` has the bytes of the index that the build wrote. When the index of another build is in its place by now, nothing is made again, and a line says
so (`FactFiles.readIndexOf`).

-}
verifyFacts : Config.EcoConfig -> FEStats.Handle -> FilePath -> ModuleName.Canonical -> FilePath -> Maybe Again -> Maybe Gather.Gathered -> List String -> Maybe Bytes -> Maybe Bytes -> Task Exit.Generate ()
verifyFacts ecoConfig stats cacheRoot entryHome target maybeAgain maybeFacts names written maybeOutput =
    case ( ( maybeAgain, maybeFacts ), ( names, maybeOutput ) ) of
        ( ( Just again, Just gathered ), ( _ :: _, Just output ) ) ->
            let
                settings : Config.NamesConfig
                settings =
                    ecoConfig.names

                config : Config.EcoConfig
                config =
                    { ecoConfig | names = { settings | facts = Config.FactsOff, unitCache = Config.CacheOff } }

                other : FilePath
                other =
                    target ++ ".facts"

                wrong : String -> Task Exit.Generate a
                wrong message =
                    Task.throw (Exit.GenerateMonomorphizationError ("names.facts: " ++ message))

                numbers : Load.Numbers
                numbers =
                    Load.numbersOf gathered

                clock : Task Never Int
                clock =
                    Time.now |> Task.map Time.posixToMillis

                read : Task Never (Result String FactFiles.Facts)
                read =
                    Store.open cacheRoot (Slices.stamp ecoConfig)
                        |> Task.andThen
                            (\maybeStore ->
                                case maybeStore of
                                    Just store ->
                                        case written of
                                            Just bytes ->
                                                FactFiles.readOf store (factsKey entryHome) bytes

                                            Nothing ->
                                                FactFiles.read store (factsKey entryHome)

                                    Nothing ->
                                        Task.succeed (Err "no-store")
                            )
            in
            FEStats.withPhaseLazy stats
                FEStats.PhaseFacts
                (\() ->
                    Task.io (Task.map3 (\t0 found t1 -> ( found, t0, t1 )) clock read clock)
                        |> Task.andThen
                            (\( found, t0, t1 ) ->
                                Task.succeed ()
                                    |> Task.map
                                        (\_ ->
                                            Result.andThen
                                                (\facts ->
                                                    case FactsSound.problem facts of
                                                        Just what ->
                                                            Err what

                                                        Nothing ->
                                                            Load.rowsOf numbers facts
                                                                |> Result.andThen
                                                                    (\rows ->
                                                                        case FactsSound.sameRows gathered rows facts of
                                                                            Just what ->
                                                                                Err what

                                                                            Nothing ->
                                                                                Ok ( Load.givenOf GivenRows.Whole (Load.fixedOf numbers.count (Load.linksIn rows) rows) rows, facts.index )
                                                                    )
                                                )
                                                found
                                        )
                                    |> Task.andThen (\loaded -> Task.io clock |> Task.map (\t2 -> ( loaded, String.concat [ "readMs=", String.fromInt (t1 - t0), " rowsMs=", String.fromInt (t2 - t1) ] )))
                            )
                        |> Task.andThen
                            (\( loaded, times ) ->
                                case loaded of
                                    Err "another-index" ->
                                        factsLine stats "verified=0 reason=another-index"

                                    Err reason ->
                                        wrong ("the facts cannot be read: " ++ reason)

                                    Ok ( given, index ) ->
                                        runRepresentationPhase (Just given) config FEStats.disabled again.typeEnv again.graph
                                            |> Task.andThen (runInlineSimplifyPhase (Just given.rows) config FEStats.disabled)
                                            |> Task.andThen
                                                (\result ->
                                                    let
                                                        (Mono.MonoGraph again1) =
                                                            result.monoGraph
                                                    in
                                                    if FactsSound.sameForms gathered again1.repr index then
                                                        MLIR.streamMlirBytecode config (MLIR.FromFacts given) result.monoGraph cacheRoot (entryKey entryHome) other
                                                            |> Task.mapError never

                                                    else
                                                        wrong "the representations chosen from the facts are not those in the index"
                                                )
                                            |> Task.andThen
                                                (\( bytes, _ ) ->
                                                    if Slices.hashBytes bytes == Slices.hashBytes output then
                                                        Task.io (Utils.dirRemoveFileIfPossible other)
                                                            |> Task.andThen (\_ -> factsLine stats ("verified=1 " ++ times))

                                                    else
                                                        wrong ("the output made from the facts differs, see " ++ other)
                                                )
                            )
                )

        _ ->
            Task.succeed ()


{-| Reads the facts of the last build, when `names.facts` is `verify`, and prints whether a build could use them: `last=ok`, or why not. They are of no
use when they were made with other files of the monomorphizer than there are now.
-}
checkLastFacts : Config.EcoConfig -> FEStats.Handle -> ModuleName.Canonical -> StateFile -> Task x ()
checkLastFacts ecoConfig stats entryHome { input, place } =
    let
        sameHash : String -> Maybe Bytes -> Bool
        sameHash hash maybeBytes =
            Maybe.map Slices.hashBytes maybeBytes == Just hash

        verdict : Result String FactFiles.Facts -> String
        verdict found =
            case found of
                Err reason ->
                    reason

                Ok { index } ->
                    if not (sameHash index.state input.bytes) then
                        "other-state-file"

                    else if not (sameHash index.definitions (Maybe.andThen .bytes input.definitions)) then
                        "other-definitions-file"

                    else
                        "ok"
    in
    case ( FactsMode.modeFor ecoConfig, place ) of
        ( Config.FactsVerify, Just { store } ) ->
            Task.io (FactFiles.read store (factsKey entryHome))
                |> Task.andThen (\found -> factsLine stats ("last=" ++ verdict found))

        _ ->
            Task.succeed ()


{-| Prints under `--stats` that a build does not use the last build's state file, or went on without it: `from=` the step that
found something wrong, and `reason=` what. Its output is right, so nothing else shows it. The tests fail on the line.
-}
fellBackLine : FEStats.Handle -> String -> Task x ()
fellBackLine stats what =
    if FEStats.isEnabled stats then
        Task.io (System.IO.writeLn System.IO.stderr ("FELL-BACK " ++ String.join " " (String.words what)))

    else
        Task.succeed ()


{-| The text of a failure for `fellBackLine`.
-}
failureText : Exit.Generate -> String
failureText failure =
    case failure of
        Exit.GenerateMonomorphizationError message ->
            message

        _ ->
            "a failure that is not one of the monomorphizer"


{-| Prints under `--stats` what became of the facts.
-}
factsLine : FEStats.Handle -> String -> Task x ()
factsLine stats line =
    if FEStats.isEnabled stats then
        Task.io (System.IO.writeLn System.IO.stderr ("FACTS " ++ line))

    else
        Task.succeed ()


{-| Gives the output when it is to be kept, so that it is not held in memory otherwise.
-}
keptIf : Bool -> Bytes -> Maybe Bytes
keptIf keeps output =
    if keeps then
        Just output

    else
        Nothing



-- ====== THE KEPT OUTPUT ======


{-| Where this build's output is to be kept, under the hash `settings`, and in `last` the
hashes of what the last build kept there, if it had the same settings. The kept output
itself is not here, since this is held for the whole build: check 2 reads it again
(`readLast`).
-}
type alias Kept =
    { store : Store.Store
    , settings : String
    , last : Maybe KeptOutput.Hashes
    }


{-| What was found before anything was loaded. `kept` is `Nothing` for a build that
neither ends early nor keeps its output, and `fallback` says why check 1 was not made.
`encoded` has the typed artefacts of fresh modules that were made for their hashes, and
`countAs` gives the hashes of the project's modules, by `DefFacts.moduleKey`, that they count
as (`MovedModule`).
-}
type alias Look =
    { kept : Maybe Kept
    , fallback : Maybe String
    , encoded : Dict ModuleName.Raw Bytes
    , countAs : Dict String String -> Task Never (Dict String String)
    }


type Looked
    = SameInputs Kept KeptOutput.Entry
    | OtherInputs Look


{-| Makes check 1: looks whether the last build kept its output and had the same
inputs as this one. A module compiled in this build is hashed as it is in memory. Of any
other the entry in the details has the hash of what its source was compiled to, so its file
is not read here. If that is another now, the output of this check does not depend on it, and
a load finds out.

Without a kept output nothing is hashed. A file of a package that cannot be read makes the
inputs differ, and the load then reports it.

-}
lookForKept : Form -> FEStats.Handle -> FilePath -> FilePath -> Maybe String -> List ( Pkg.Name, FilePath ) -> Details.Details -> KeptOutput.Program -> List Build.Module -> Task x Looked
lookForKept form stats cacheRoot root maybeBuildDir localPackages details program modules =
    let
        neither : String -> Looked
        neither reason =
            OtherInputs { kept = Nothing, fallback = Just reason, encoded = Dict.empty, countAs = Task.succeed }
    in
    case ( form, KeptOutput.refusal program.config ) of
        ( Text, _ ) ->
            Task.succeed (neither "text")

        ( Bytecode, Just reason ) ->
            Task.succeed (neither reason)

        ( Bytecode, Nothing ) ->
            FEStats.withPhaseLazy stats
                FEStats.PhaseEndEarly
                (\() ->
                    Task.io (Store.open cacheRoot (Slices.stamp program.config))
                        |> Task.andThen
                            (\maybeStore ->
                                case maybeStore of
                                    Nothing ->
                                        Task.succeed (neither "no-store")

                                    Just store ->
                                        Task.io (Store.readEntry store Store.OutputEntry (keptKey program.entryHome) KeptOutput.decode)
                                            |> Task.andThen (compareInputs root maybeBuildDir localPackages details program modules store)
                            )
                )


compareInputs : FilePath -> Maybe String -> List ( Pkg.Name, FilePath ) -> Details.Details -> KeptOutput.Program -> List Build.Module -> Store.Store -> Store.Found KeptOutput.Entry -> Task x Looked
compareInputs root maybeBuildDir localPackages details program modules store found =
    let
        settings : String
        settings =
            KeptOutput.settingsHash program

        without : String -> Task x Looked
        without reason =
            Task.succeed (OtherInputs { kept = Just { store = store, settings = settings, last = Nothing }, fallback = Just reason, encoded = Dict.empty, countAs = countAs })

        (ModuleName.Canonical pkg _) =
            program.entryHome

        keyOf : ModuleName.Raw -> String
        keyOf name =
            DefFacts.moduleKey (ModuleName.Canonical pkg name)

        names : Dict String ModuleName.Raw
        names =
            Dict.fromList (List.map (\modul -> ( keyOf (nameOf modul), nameOf modul )) modules)

        countAs : Dict String String -> Task Never (Dict String String)
        countAs hashes =
            Utils.dictTraverseWithKey
                (\key hash ->
                    case Dict.get key names of
                        Just name ->
                            MovedModule.countedAs root maybeBuildDir name hash

                        Nothing ->
                            Task.succeed hash
                )
                hashes
    in
    case found of
        Store.Missing ->
            without "no-kept-output"

        Store.Damaged ->
            without "damaged-kept-output"

        Store.Found entry ->
            if entry.hashes.settings /= settings then
                without "settings"

            else
                let
                    kept : Kept
                    kept =
                        { store = store, settings = settings, last = Just entry.hashes }
                in
                Task.io (Task.map2 Tuple.pair (Details.hashTypedObjects localPackages details) (hashModules keyOf countAs modules))
                    |> Task.map
                        (\( packages, hashed ) ->
                            if Maybe.map2 (KeptOutput.inputsHash settings) packages hashed.hashes == Just entry.hashes.inputs then
                                SameInputs kept entry

                            else
                                OtherInputs { kept = Just kept, fallback = Nothing, encoded = hashed.encoded, countAs = countAs }
                        )


{-| Returns the hash that each module's typed artefact counts as, by `keyOf` of its name, or
`Nothing` when there is none for a module, and the bytes made for those that were compiled in
this build.
-}
hashModules : (ModuleName.Raw -> String) -> (Dict String String -> Task Never (Dict String String)) -> List Build.Module -> Task Never { hashes : Maybe (Dict String String), encoded : Dict ModuleName.Raw Bytes }
hashModules keyOf countAs modules =
    let
        hashOne : Build.Module -> Task Never ( String, Maybe String, Maybe ( ModuleName.Raw, Bytes ) )
        hashOne modul =
            case modul of
                Build.Fresh name _ _ (Just typed) ->
                    Task.succeed { graph = typed.typedGraph, env = typed.typeEnv, encoded = typed.encoded }
                        |> Task.map
                            (\moduleTyped ->
                                let
                                    bytes : Bytes
                                    bytes =
                                        encodeTyped moduleTyped
                                in
                                ( keyOf name, Just (Slices.hashBytes bytes), Just ( name, bytes ) )
                            )

                Build.Fresh name _ _ Nothing ->
                    Task.succeed ( keyOf name, Nothing, Nothing )

                Build.Cached name _ recorded _ ->
                    Task.succeed ( keyOf name, Just recorded, Nothing )
    in
    Utils.listTraverse hashOne modules
        |> Task.andThen
            (\results ->
                (case List.foldl (\( key, hash, _ ) acc -> Maybe.map2 (Dict.insert key) hash acc) (Just Dict.empty) results of
                    Just hashes ->
                        Task.map Just (countAs hashes)

                    Nothing ->
                        Task.succeed Nothing
                )
                    |> Task.map
                        (\counted ->
                            { hashes = counted
                            , encoded = Dict.fromList (List.filterMap (\( _, _, made ) -> made) results)
                            }
                        )
            )


nameOf : Build.Module -> ModuleName.Raw
nameOf modul =
    case modul of
        Build.Fresh name _ _ _ ->
            name

        Build.Cached name _ _ _ ->
            name


isFresh : Build.Module -> Bool
isFresh modul =
    case modul of
        Build.Fresh _ _ _ _ ->
            True

        Build.Cached _ _ _ _ ->
            False


{-| Ends a build at check 1: writes the kept output to `target`, and marks it and the
manifest of the entry point as used, so that no sweep takes the project for one that is
not built any more.
-}
endAtCheck1 : FEStats.Handle -> Kept -> KeptOutput.Entry -> ModuleName.Canonical -> FilePath -> Task x ()
endAtCheck1 stats kept entry entryHome target =
    FEStats.withPhaseLazy stats
        FEStats.PhaseKeep
        (\() ->
            Task.io
                (File.writeOutput target entry.output
                    |> Task.andThen (\_ -> Store.touchEntry kept.store Store.OutputEntry (keptKey entryHome))
                    |> Task.andThen (\_ -> Store.touchEntry kept.store Store.ManifestEntry (entryKey entryHome))
                )
        )


{-| Ends a build at check 2: writes the kept output to `target`, and then the entry again
with the inputs of this build, so that the next one can end at check 1.
-}
endAtCheck2 : FEStats.Handle -> Maybe Kept -> KeptOutput.Entry -> ModuleName.Canonical -> FilePath -> Task x ()
endAtCheck2 stats maybeKept entry entryHome target =
    FEStats.withPhaseLazy stats
        FEStats.PhaseKeep
        (\() ->
            Task.io
                (File.writeOutput target entry.output
                    |> Task.andThen
                        (\_ ->
                            case maybeKept of
                                Just kept ->
                                    Store.writeEntry kept.store Store.OutputEntry (keptKey entryHome) (KeptOutput.encode entry)
                                        |> Task.andThen (\_ -> Store.touchEntry kept.store Store.ManifestEntry (entryKey entryHome))

                                Nothing ->
                                    Task.succeed ()
                        )
                )
        )


{-| Keeps the output of a build that is done, `maybeOutput`, which are the bytes that were
generated and not what the target file holds. This is the last thing
a build writes. When it keeps nothing, because the build has no identity, the entry of an
earlier build stays; its hashes still say which one it belongs to.
-}
keepOutput : FEStats.Handle -> Maybe Kept -> ModuleName.Canonical -> Maybe Identity -> Maybe Bytes -> Task x ()
keepOutput stats maybeKept entryHome maybeIdentity maybeOutput =
    case Maybe.map3 (\kept identity output -> ( kept, identity, output )) maybeKept maybeIdentity maybeOutput of
        Just ( kept, identity, output ) ->
            FEStats.withPhaseLazy stats
                FEStats.PhaseKeep
                (\() ->
                    { hashes = { inputs = identity.inputs, settings = kept.settings, state = identity.state, program = identity.program }
                    , output = output
                    }
                        |> KeptOutput.encode
                        |> Store.writeEntry kept.store Store.OutputEntry (keptKey entryHome)
                        |> Task.map (\_ -> ())
                        |> Task.io
                )

        Nothing ->
            Task.succeed ()


{-| Writes the reports that `constThunkCensus` writes of the final graph, and returns
the start of the `NAMES` line (`namesCensusLine`) and the graph rows of the names
dump (`namesDumpGraphRows`), which are written after code generation. It is timed
as a phase of its own.
-}
postOptCensus : Config.EcoConfig -> FEStats.Handle -> Mono.MonoGraph -> Task x ( Maybe String, List String )
postOptCensus ecoConfig stats monoGraph =
    FEStats.withPhaseLazy stats
        FEStats.PhaseCensus
        (\() ->
            constThunkCensus ecoConfig monoGraph
                |> Task.andThen
                    (\_ ->
                        Task.succeed ( namesCensusLine ecoConfig stats monoGraph, namesDumpGraphRows ecoConfig monoGraph )
                    )
        )


{-| Writes what code generation reports about its output units, and returns `census`
as it was.

Under `--stats` the step times become the MLIR phase's detail lines, and the
`UNITS` line is written to stderr, with a `CACHE` line when the fragment cache was
on and a `LAYOUTS` line when the reads of layouts were checked. `names.unitsDump` and `names.slicesDump` name the files for the unit dump and
the slice dump; the second is written only when there are rows for it.

-}
writeCodegenReports : Config.EcoConfig -> FEStats.Handle -> MLIR.TypeCensus -> Task x MLIR.TypeCensus
writeCodegenReports ecoConfig stats census =
    FEStats.recordDetails stats FEStats.PhaseMlir census.timings
        |> Task.andThen
            (\_ ->
                if FEStats.isEnabled stats then
                    Task.io
                        (System.IO.writeLn System.IO.stderr
                            ("UNITS "
                                ++ census.unitsLine
                                ++ (if String.isEmpty census.cacheLine then
                                        ""

                                    else
                                        "\nCACHE " ++ census.cacheLine
                                   )
                                ++ (if String.isEmpty census.guardLine then
                                        ""

                                    else
                                        "\nLAYOUTS " ++ census.guardLine
                                   )
                                ++ (if String.isEmpty census.readsLine then
                                        ""

                                    else
                                        "\nREADS " ++ census.readsLine
                                   )
                            )
                        )

                else
                    Task.succeed ()
            )
        |> Task.andThen
            (\_ ->
                if String.isEmpty ecoConfig.names.unitsDump then
                    Task.succeed ()

                else
                    File.writeBinary Bytes.Encode.string ecoConfig.names.unitsDump (String.join "\n" census.unitsDump ++ "\n")
                        |> Task.mapError never
            )
        |> Task.andThen
            (\_ ->
                if String.isEmpty ecoConfig.names.slicesDump || List.isEmpty census.slicesDump then
                    Task.succeed ()

                else
                    File.writeBinary Bytes.Encode.string ecoConfig.names.slicesDump (String.join "\n" census.slicesDump ++ "\n")
                        |> Task.mapError never
            )
        |> Task.mapError never
        |> Task.map (\_ -> census)


{-| Returns the rows of the names dump (`names.dump`) that come from the final graph
(`NamesDump.graphRows`), and none when `names.dump` is not set. They are computed
before code generation, so that the graph need not be held through it.
-}
namesDumpGraphRows : Config.EcoConfig -> Mono.MonoGraph -> List String
namesDumpGraphRows ecoConfig monoGraph =
    if String.isEmpty ecoConfig.names.dump then
        []

    else
        NamesDump.graphRows monoGraph


{-| Writes the names dump (`names.dump`), when it is set, from the
monomorphization rows, the graph rows and the rows code generation returned
in the type census, and returns the census as it was.
-}
writeNamesDump : Config.EcoConfig -> List String -> List String -> MLIR.TypeCensus -> Task x MLIR.TypeCensus
writeNamesDump ecoConfig monoRows graphRows typeCensus =
    if String.isEmpty ecoConfig.names.dump then
        Task.succeed typeCensus

    else
        File.writeBinary Bytes.Encode.string ecoConfig.names.dump (NamesDump.render monoRows (graphRows ++ typeCensus.dumpRows))
            |> Task.mapError never
            |> Task.map (\_ -> typeCensus)


{-| Writes three reports of the final graph: the constant-thunk census
(`Compiler.GenerateMlir.Backend.constThunkReport`) to stderr when
`constThunksReport` is on, then what `ctorCensusTable` and `hashedCensus` write.
-}
constThunkCensus : Config.EcoConfig -> Mono.MonoGraph -> Task x ()
constThunkCensus ecoConfig monoGraph =
    (if ecoConfig.constThunksReport then
        Task.io (System.IO.writeLn System.IO.stderr (MLIR.constThunkReport ecoConfig monoGraph))

     else
        Task.succeed ()
    )
        |> Task.andThen (\_ -> ctorCensusTable ecoConfig monoGraph)
        |> Task.andThen (\_ -> hashedCensus ecoConfig monoGraph)


{-| Returns the start of the `NAMES` line, a report on the names of emitted entities,
or `Nothing` without `--stats`.

It says whether stable names are on, and in `typeDescs` whether types are emitted
as descriptors (`names.typeDescs`). `legacySymbols` counts the specs with a node
that have no stable symbol (`StableNames.legacySymbolCount`). Then come the
counters of the graph's `nameCensus` and the lambda counts (`lambdaNamesCensus`).
It is computed from the graph before code generation, and `writeNamesCensus`
writes it after, with the type counts code generation returns.

-}
namesCensusLine : Config.EcoConfig -> FEStats.Handle -> Mono.MonoGraph -> Maybe String
namesCensusLine ecoConfig stats (Mono.MonoGraph g) =
    if FEStats.isEnabled stats then
        Just
            ("NAMES stable="
                ++ (if ecoConfig.names.stable then
                        "1"

                    else
                        "0"
                   )
                ++ " typeDescs="
                ++ (if Config.typeDescsOn ecoConfig.names then
                        "1"

                    else
                        "0"
                   )
                ++ " legacySymbols="
                ++ String.fromInt (StableNames.legacySymbolCount g.nodes g.registry)
                ++ String.concat (List.map (\( k, v ) -> " " ++ k ++ "=" ++ String.fromInt v) (Dict.toList g.nameCensus))
                ++ lambdaNamesCensus ecoConfig g.registry g.nodes
            )

    else
        Nothing


{-| Writes the `NAMES` line (`namesCensusLine`) to stderr, when there is one, ending
with the type table's counts (`MLIR.TypeCensus`).

`typeKeys` counts the registered types. `typeKeyCollisions` counts, where types
are emitted as descriptors, those with a key whose first half another type's key
already had. `repSwaps` belongs to a probe: it is how many times
`test.permutePicks` changed a representative.

-}
writeNamesCensus : Maybe String -> MLIR.TypeCensus -> Task x ()
writeNamesCensus namesLine typeCensus =
    case namesLine of
        Just line ->
            Task.io
                (System.IO.writeLn System.IO.stderr
                    (line
                        ++ " typeKeys="
                        ++ String.fromInt typeCensus.typeKeys
                        ++ " typeKeyCollisions="
                        ++ String.fromInt typeCensus.typeKeyCollisions
                        ++ " repSwaps="
                        ++ String.fromInt typeCensus.repSwaps
                    )
                )

        Nothing ->
            Task.succeed ()


{-| Renders the lambda part of the `NAMES` line.

`lambdaSymbols` counts the closures that have a stable symbol
(`StableNames.lambdaSymbols`). `lambdaDupOwners` and `lambdaCrossOwners` count the
closures met again and those met again under another owner
(`StableNames.LambdaNaming`). `legacyLambdaSymbols` counts the closures without a
stable symbol (`StableNames.lambdaCensus`). With `names.stable` off no closure has
one.

-}
lambdaNamesCensus : Config.EcoConfig -> Mono.SpecializationRegistry -> Array.Array (Maybe Mono.MonoNode) -> String
lambdaNamesCensus ecoConfig registry nodes =
    let
        naming =
            if ecoConfig.names.stable then
                StableNames.lambdaSymbols registry nodes

            else
                { symbols = Dict.empty, dupOwners = 0, crossOwners = 0, owners = Dict.empty }
    in
    " lambdaSymbols="
        ++ String.fromInt (Dict.size naming.symbols)
        ++ " lambdaDupOwners="
        ++ String.fromInt naming.dupOwners
        ++ " lambdaCrossOwners="
        ++ String.fromInt naming.crossOwners
        ++ " legacyLambdaSymbols="
        ++ String.fromInt (StableNames.lambdaCensus naming.symbols nodes)


{-| Writes the `Hash.hashed` census (`Compiler.GenerateMlir.Backend.hashedCensusReport`)
to stderr when `hashedCensus` is on.
-}
hashedCensus : Config.EcoConfig -> Mono.MonoGraph -> Task x ()
hashedCensus ecoConfig monoGraph =
    if ecoConfig.hashedCensus then
        Task.io (System.IO.writeLn System.IO.stderr (MLIR.hashedCensusReport ecoConfig monoGraph))

    else
        Task.succeed ()


{-| Writes the constructor census table (`Compiler.GenerateMlir.CtorCensus`) to
the file `repr.census` names, when it is set.
-}
ctorCensusTable : Config.EcoConfig -> Mono.MonoGraph -> Task x ()
ctorCensusTable ecoConfig monoGraph =
    case ecoConfig.repr.census of
        Just path ->
            File.writeUtf8 path (MLIR.ctorCensusText ecoConfig monoGraph)
                |> Task.mapError never

        Nothing ->
            Task.succeed ()


{-| Returns the first of the build's roots.
-}
firstRoot : NE.Nonempty Build.Root -> Build.Root
firstRoot (NE.Nonempty first _) =
    first


{-| Returns the module name of a root.
-}
rootModuleName : Build.Root -> ModuleName.Raw
rootModuleName root =
    case root of
        Build.Inside name ->
            name

        Build.Outside name _ _ _ ->
            name
