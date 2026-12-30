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
dependencies' graph into one global graph. A module's file that is needed and
cannot be read fails generation with `GenerateCannotLoadArtifacts`.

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
import Builder.Elm.Outline as Outline
import Builder.File as File
import Builder.GraphAssembly as GA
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
import Compiler.IR.Mono.StableNames as StableNames
import Compiler.IR.Mono.Traverse as MonoTraverse
import Compiler.IR.Optimized as Opt
import Compiler.IR.Typed.ModuleArtifact as TMod
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.MonoOpt.AbiCloning as AbiCloning
import Compiler.MonoOpt.Borrow as Borrow
import Compiler.MonoOpt.CafCensus as CafCensus
import Compiler.MonoOpt.CafDedupe as CafDedupe
import Compiler.MonoOpt.CafHoist as CafHoist
import Compiler.MonoOpt.Cse as MonoCse
import Compiler.MonoOpt.CseCensus as CseCensus
import Compiler.MonoOpt.GenCallCensus as GenCallCensus
import Compiler.MonoOpt.GlobalOptimize as MonoGlobalOptimize
import Compiler.MonoOpt.InlineSimplify as MonoInlineSimplify
import Compiler.MonoOpt.ListCombinators as ListCombinators
import Compiler.MonoOpt.ListTemplate as ListTemplate
import Compiler.Monomorphize.Diff as MonoDiff
import Compiler.Monomorphize.Prune as Prune
import Compiler.Monomorphize.Solver.DefFacts as DefFacts
import Compiler.Monomorphize.Solver.Monomorphize as MonoSolver
import Compiler.Monomorphize.Solver.SpecState as SpecState
import Compiler.Monomorphize.Subst.Monomorphize as Monomorphize
import Compiler.Nitpick.Debug as Nitpick
import Compiler.Pipeline.StageDump as StageDump
import Compiler.Pipeline.Steps as Steps
import Compiler.PreMono.AliasForward as AliasForward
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

                        Build.Cached _ _ _ ->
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
        Build.Cached name _ _ ->
            Utils.newEmptyMVar
                |> Task.andThen (forkLoadCachedObject root maybeBuildDir name)

        Build.Fresh name _ _ _ ->
            Utils.newMVar (Utils.maybeEncoder Opt.localGraphEncoder) (Just (Opt.LocalGraph Nothing Data.Map.empty Dict.empty))
                |> Task.map (\mv -> ( name, mv ))


{-| Forks a thread that fills `mvar` from module `name`'s `.eco` file, and returns the
name and `mvar` without waiting for it.
-}
forkLoadCachedObject : FilePath -> Maybe String -> ModuleName.Raw -> MVar (Maybe Opt.LocalGraph) -> Task Never ( ModuleName.Raw, MVar (Maybe Opt.LocalGraph) )
forkLoadCachedObject root maybeBuildDir name mvar =
    Utils.forkIO (readAndStoreCachedObject root maybeBuildDir name mvar)
        |> Task.map (\_ -> ( name, mvar ))


{-| Reads module `name`'s `.eco` file into `mvar`, storing `Nothing` when it is
missing or cannot be decoded.
-}
readAndStoreCachedObject : FilePath -> Maybe String -> ModuleName.Raw -> MVar (Maybe Opt.LocalGraph) -> Task Never ()
readAndStoreCachedObject root maybeBuildDir name mvar =
    File.readBinary Opt.localGraphDecoder (Stuff.ecoWithBuildDir root maybeBuildDir name)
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
            Err Exit.GenerateCannotLoadArtifacts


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
interface is corrupt or its `.eci` file cannot be read.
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

                        Build.Cached _ _ _ ->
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
collectAndMergeTypes : Data.Map.Dict String ModuleName.Canonical I.DependencyInterface -> List Extract.Types -> List (MVar (Maybe Extract.Types)) -> Task Never (Result Exit.Generate Extract.Types)
collectAndMergeTypes ifaces freshTypes mvars =
    let
        foreigns : Extract.Types
        foreigns =
            Extract.mergeMany (Data.Map.values (Data.Map.map Extract.fromDependencyInterface ifaces))
    in
    Utils.listTraverse (Utils.takeMVar (BD.maybe Extract.typesDecoder)) mvars
        |> Task.map (mergeLoadedTypes foreigns freshTypes)


{-| Merges `foreigns`, `freshTypes` and the cached modules' types, or fails with
`GenerateCannotLoadArtifacts` when any cached module's types are missing.
-}
mergeLoadedTypes : Extract.Types -> List Extract.Types -> List (Maybe Extract.Types) -> Result Exit.Generate Extract.Types
mergeLoadedTypes foreigns freshTypes cachedResults =
    case Utils.sequenceListMaybe cachedResults of
        Just ts ->
            Ok (Extract.merge foreigns (Extract.mergeMany (freshTypes ++ ts)))

        Nothing ->
            Err Exit.GenerateCannotLoadArtifacts


{-| Returns an MVar that holds a cached module's types or will hold them, depending on
what the build did with its interface (`handleCachedInterfaceForTypes`). Given a
fresh module, which the caller has already set aside, it returns the types of its
interface.
-}
loadTypesFromCached : FilePath -> Maybe String -> Build.Module -> Task Never (MVar (Maybe Extract.Types))
loadTypesFromCached root maybeBuildDir modul =
    case modul of
        Build.Cached name _ ciMVar ->
            Utils.readMVar Build.cachedInterfaceDecoder ciMVar
                |> Task.andThen (handleCachedInterfaceForTypes root maybeBuildDir name)

        Build.Fresh name iface _ _ ->
            Utils.newMVar (Utils.maybeEncoder Extract.typesEncoder) (Just (Extract.fromInterface name iface))


{-| Returns an MVar for module `name`'s types, according to what the build did with
its interface. `Unneeded` forks a read of its `.eci` file, `Loaded` uses the
interface in hand, and `Corrupted` gives `Nothing`, which fails generation
later.
-}
handleCachedInterfaceForTypes : FilePath -> Maybe String -> ModuleName.Raw -> Build.CachedInterface -> Task Never (MVar (Maybe Extract.Types))
handleCachedInterfaceForTypes root maybeBuildDir name cachedInterface =
    case cachedInterface of
        Build.Unneeded ->
            Utils.newEmptyMVar
                |> Task.andThen (forkLoadInterfaceTypes root maybeBuildDir name)

        Build.Loaded iface ->
            Utils.newMVar (Utils.maybeEncoder Extract.typesEncoder) (Just (Extract.fromInterface name iface))

        Build.Corrupted ->
            Utils.newMVar (Utils.maybeEncoder Extract.typesEncoder) Nothing


{-| Forks a thread that fills `mvar` from module `name`'s `.eci` file, and returns
`mvar` without waiting for it.
-}
forkLoadInterfaceTypes : FilePath -> Maybe String -> ModuleName.Raw -> MVar (Maybe Extract.Types) -> Task Never (MVar (Maybe Extract.Types))
forkLoadInterfaceTypes root maybeBuildDir name mvar =
    Utils.forkIO (loadAndStoreInterfaceTypes root maybeBuildDir name mvar)
        |> Task.map (\_ -> mvar)


{-| Reads module `name`'s `.eci` file and stores its types in `mvar`, or `Nothing`
when it is missing or cannot be decoded.
-}
loadAndStoreInterfaceTypes : FilePath -> Maybe String -> ModuleName.Raw -> MVar (Maybe Extract.Types) -> Task Never ()
loadAndStoreInterfaceTypes root maybeBuildDir name mvar =
    File.readBinary I.interfaceDecoder (Stuff.eciWithBuildDir root maybeBuildDir name)
        |> Task.andThen (\maybeIface -> Utils.putMVar (Utils.maybeEncoder Extract.typesEncoder) mvar (Maybe.map (Extract.fromInterface name) maybeIface))



-- ====== TYPED OBJECTS LOADING ======


{-| The typed inputs to the MLIR path before they are merged.

It holds an MVar for the dependencies' typed artifacts, whose `Err` lists the
files that could not be read; the names of the modules whose `.ecot` file must
be read; the typed data of the fresh modules already in memory; and the root
and build directory those files are under.

-}
type TypedLoadingObjects
    = TypedLoadingObjects (MVar (Result (List FilePath) Details.PackageTypedArtifacts)) (List ModuleName.Raw) (Dict ModuleName.Raw ModuleTyped) FilePath (Maybe String)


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
be read from its `.ecot` file.
-}
loadTypedModuleObjects : FilePath -> Maybe String -> List Build.Module -> MVar (Result (List FilePath) Details.PackageTypedArtifacts) -> Task Never TypedLoadingObjects
loadTypedModuleObjects root maybeBuildDir modules mvar =
    let
        partition : List Build.Module -> ( List ( ModuleName.Raw, ModuleTyped ), List ModuleName.Raw ) -> ( List ( ModuleName.Raw, ModuleTyped ), List ModuleName.Raw )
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
                                ( ( name, { graph = typed.typedGraph, env = typed.typeEnv } ) :: fresh
                                , cached
                                )

                        Build.Fresh name _ _ Nothing ->
                            let
                                ( fresh, cached ) =
                                    acc
                            in
                            partition rest
                                ( fresh
                                , name :: cached
                                )

                        Build.Cached name _ _ ->
                            let
                                ( fresh, cached ) =
                                    acc
                            in
                            partition rest
                                ( fresh
                                , name :: cached
                                )

        ( freshPairs, cachedNames ) =
            partition modules ( [], [] )

        freshDict =
            Dict.fromList freshPairs
    in
    Task.succeed (TypedLoadingObjects mvar cachedNames freshDict root maybeBuildDir)



-- ====== FINALIZE TYPED OBJECTS ======


{-| One module's typed graph and type env.
-}
type alias ModuleTyped =
    { graph : TOpt.LocalGraph Name
    , env : TypeEnv.ModuleTypeEnv
    }


{-| The typed global graph and the global type env, with the build's modules and the
dependencies merged in. The graph has its repeated types marked as shared, for id
assignment. `artefacts` holds the hashes of what they were read from.
-}
type MergedTypedData
    = MergedTypedData (TOpt.GlobalGraph SharedType.Var) TypeEnv.GlobalTypeEnv Artefacts


{-| The hash of the files of all the packages, and that of the `.ecot` file of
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
could not.

-}
finalizeAndMergeTypedObjects : Bool -> TypedLoadingObjects -> Task Exit.Generate MergedTypedData
finalizeAndMergeTypedObjects hashed (TypedLoadingObjects mvar cachedModulesList freshModules root maybeBuildDir) =
    Task.eio identity
        (Utils.takeMVar (BD.result (BD.list BD.string) Details.packageTypedArtifactsDecoder) mvar
            |> Task.andThen (streamLoadAndMerge hashed cachedModulesList freshModules root maybeBuildDir)
        )


{-| Merges the fresh modules' typed data into the dependencies' typed artifacts,
then the cached modules' data one `.ecot` file at a time.

A fresh module's data is encoded as its `.ecot` file would be and read back, so that
its types are shared like those of a cached module, and the rest of the build gets
the same graph whether a module was compiled now or before (ECOT\_001). The bytes are
made here because a build does not always write the file.

When the dependencies' artifacts are an `Err`, fails with
`GenerateCannotLoadPackageArtifacts` naming the unreadable files.

-}
streamLoadAndMerge :
    Bool
    -> List ModuleName.Raw
    -> Dict ModuleName.Raw ModuleTyped
    -> FilePath
    -> Maybe String
    -> Result (List FilePath) Details.PackageTypedArtifacts
    -> Task Never (Result Exit.Generate MergedTypedData)
streamLoadAndMerge hashed cachedNames freshModules root maybeBuildDir loadedGlobalArtifacts =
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
                                    Bytes.Encode.encode (TMod.typedModuleArtifactEncoder { typedGraph = typed.graph, typeEnv = typed.env })

                                artifact : TMod.SharedModuleArtifact
                                artifact =
                                    readBack name bytes
                            in
                            ( GA.addTypedLocalGraph artifact.typedGraph g
                            , Data.Map.insert ModuleName.toComparableCanonical artifact.typeEnv.home artifact.typeEnv e
                            , if hashed then
                                -- The hash that the module's `.ecot` file will have when a later build reads it.
                                Dict.insert (DefFacts.moduleKey artifact.typeEnv.home) (Slices.hashBytes bytes) hashes

                              else
                                hashes
                            )
                        )
                        ( globalArtifacts.typedGraph, globalArtifacts.typeEnv, Dict.empty )
                        freshModules
            in
            streamLoadAndMergeCached cachedNames root maybeBuildDir mergedGraph mergedEnv { packages = globalArtifacts.hash, modules = freshHashes }


{-| Decodes the typed artifact of the module `name`, which was encoded just before.
Crashes if it cannot be decoded, which is a fault of the encoder or the decoder.
-}
readBack : ModuleName.Raw -> Bytes -> TMod.SharedModuleArtifact
readBack name bytes =
    case Bytes.Decode.decode TMod.sharedModuleArtifactDecoder bytes of
        Just artifact ->
            artifact

        Nothing ->
            crash ("Builder.Generate: the typed artifact of module " ++ name ++ " cannot be read back")


{-| Reads each module in `remaining` from its `.ecot` file and merges it into
`graph` and `env`, one at a time. Fails with `GenerateCannotLoadArtifacts` at the
first file that cannot be read.
-}
streamLoadAndMergeCached :
    List ModuleName.Raw
    -> FilePath
    -> Maybe String
    -> TOpt.GlobalGraph SharedType.Var
    -> TypeEnv.GlobalTypeEnv
    -> Artefacts
    -> Task Never (Result Exit.Generate MergedTypedData)
streamLoadAndMergeCached remaining root maybeBuildDir graph env artefacts =
    case remaining of
        [] ->
            Task.succeed (Ok (MergedTypedData graph env artefacts))

        name :: rest ->
            File.readBinaryHashed TMod.sharedModuleArtifactDecoder (Stuff.ecotWithBuildDir root maybeBuildDir name)
                |> Task.andThen
                    (\maybeArtifact ->
                        case maybeArtifact of
                            Nothing ->
                                Task.succeed (Err Exit.GenerateCannotLoadArtifacts)

                            Just ( hash, artifact ) ->
                                let
                                    graph2 =
                                        GA.addTypedLocalGraph artifact.typedGraph graph

                                    env2 =
                                        Data.Map.insert ModuleName.toComparableCanonical artifact.typeEnv.home artifact.typeEnv env
                                in
                                streamLoadAndMergeCached rest root maybeBuildDir graph2 env2 { artefacts | modules = Dict.insert (DefFacts.moduleKey artifact.typeEnv.home) hash artefacts.modules }
                    )



-- ====== MONOMORPHIZED GENERATION ======


{-| The monomorphized and optimized program, ready for MLIR generation.

`namesRows` are the rows the monomorphizer gives for the names dump
(`names.dump`); there are none when it is off. `entryHome` is the module whose `main` the
program starts from.

-}
type alias MonoBuildResult =
    { monoGraph : Mono.MonoGraph
    , namesRows : List String
    , entryHome : ModuleName.Canonical
    }


{-| Returns the monomorphized and optimized program for the build's artifacts.

It drops the build's cached-interface MVars, clears the fresh modules' untyped
graphs, merges every module's typed data with the dependencies', and runs the
middle end with its validators and census lines.

-}
buildMonoGraph :
    DebugPolicy
    -> Config.EcoConfig
    -> FEStats.Handle
    -> FilePath
    -> Maybe String
    -> List ( Pkg.Name, FilePath )
    -> Details.Details
    -> Build.Artifacts
    -> Task Exit.Generate MonoBuildResult
buildMonoGraph debugPolicy ecoConfig stats root maybeBuildDir localPackages details (Build.Artifacts artifacts) =
    let
        roots =
            artifacts.roots

        -- Only the JavaScript path reads the untyped graphs; clearing them lets them be collected.
        modules =
            List.map stripUntypedGraph artifacts.modules
    in
    -- Nothing on this path reads the cached-interface MVars, and an MVar keeps
    -- its contents alive until it is dropped.
    FEStats.withPhaseLazy stats
        FEStats.PhaseLoad
        (\() ->
            Task.io (Utils.listTraverse_ dropCachedInterfaceMVar artifacts.modules)
                |> Task.andThen (\_ -> loadTypedObjects root maybeBuildDir localPackages details modules)
                |> Task.andThen (finalizeAndMergeTypedObjects (SpecState.modeFor ecoConfig /= Config.CacheOff))
        )
        |> Task.andThen (buildMonoGraphFromMerged debugPolicy ecoConfig stats (Stuff.unitCacheWithBuildDir root maybeBuildDir) artifacts.pkg roots)


{-| Drops a cached module's interface MVar, and does nothing for a fresh module.
-}
dropCachedInterfaceMVar : Build.Module -> Task Never ()
dropCachedInterfaceMVar modul =
    case modul of
        Build.Cached _ _ mvar ->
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

        Build.Cached _ _ _ ->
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
buildMonoGraphFromMerged : DebugPolicy -> Config.EcoConfig -> FEStats.Handle -> FilePath -> Pkg.Name -> NE.Nonempty Build.Root -> MergedTypedData -> Task Exit.Generate MonoBuildResult
buildMonoGraphFromMerged debugPolicy ecoConfig stats cacheRoot pkg roots ((MergedTypedData _ _ artefacts) as merged) =
    FEStats.withPhaseLazy stats
        FEStats.PhaseIds
        (\() -> assignIds debugPolicy ecoConfig pkg roots merged)
        |> Task.andThen (\( a, env ) -> runMonoOptPipeline ecoConfig stats cacheRoot (artefactOf pkg artefacts) env a)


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
runMonoOptPipeline : Config.EcoConfig -> FEStats.Handle -> FilePath -> (String -> String) -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> Task Exit.Generate MonoBuildResult
runMonoOptPipeline ecoConfig stats cacheRoot artefact globalTypeEnv assignedRaw =
    FEStats.withPhaseLazy stats
        FEStats.PhasePreMono
        (\() -> runPreMono ecoConfig artefact assignedRaw)
        |> Task.andThen (\( assigned, source ) -> monoPipelineFrom ecoConfig stats cacheRoot globalTypeEnv source assigned)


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
runPreMono : Config.EcoConfig -> (String -> String) -> EntryPrep.Assigned -> Task Exit.Generate ( EntryPrep.Assigned, Maybe DefFacts.Source )
runPreMono ecoConfig artefact assignedRaw =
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
                    Just { artefact = artefact, node = nodeIn assignedRaw.graph, eta = eta, bytes = Nothing }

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

-}
monoPipelineFrom : Config.EcoConfig -> FEStats.Handle -> FilePath -> TypeEnv.GlobalTypeEnv -> Maybe DefFacts.Source -> EntryPrep.Assigned -> Task Exit.Generate MonoBuildResult
monoPipelineFrom ecoConfig stats cacheRoot globalTypeEnv source assigned =
    FEStats.withPhaseLazy stats
        FEStats.PhaseMono
        (\() ->
            Task.io (openStateFile ecoConfig cacheRoot source assigned.entryHome)
                |> Task.andThen (monomorphizeWithState ecoConfig stats globalTypeEnv assigned)
        )
        |> Task.andThen
            (\( g, namesRows ) ->
                runRepresentationPhase ecoConfig stats globalTypeEnv g
                    -- A separate function, so that the monomorphizer's inputs can be collected.
                    |> Task.andThen (runInlineSimplifyPhase ecoConfig stats)
                    |> Task.map (\result -> { result | namesRows = namesRows, entryHome = assigned.entryHome })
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
                        Task.succeed result

                    Err message ->
                        Task.throw (Exit.GenerateMonomorphizationError message)
            )


{-| Runs the engine and the checks of `monoChecks` with the state file. With
`names.specState` at `CacheOn`, a build that had the last build's file and fails
is run once more without it: a node taken from the file has no source positions,
which the message of a failed check may name.
-}
monomorphizeWithState : Config.EcoConfig -> FEStats.Handle -> TypeEnv.GlobalTypeEnv -> EntryPrep.Assigned -> StateFile -> Task Exit.Generate ( Mono.MonoGraph, List String )
monomorphizeWithState ecoConfig stats globalTypeEnv assigned stateFile =
    let
        input : SpecState.Input
        input =
            stateFile.input

        run : SpecState.Input -> Task Exit.Generate ( Mono.MonoGraph, List String )
        run state =
            runMonoStages stats (Steps.monomorphizeStaged state ecoConfig globalTypeEnv assigned)
                |> Task.andThen (writeStateFile stats stateFile)
                |> Task.andThen (monoChecks ecoConfig stats)
    in
    case ( input.mode, input.bytes ) of
        ( Config.CacheOn, Just _ ) ->
            run input |> Task.onError (\_ -> run { input | bytes = Nothing, definitions = Maybe.map (\source -> { source | bytes = Nothing }) input.definitions })

        _ ->
            run input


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


keyFor : String -> ModuleName.Canonical -> String
keyFor what (ModuleName.Canonical ( author, project ) moduleName) =
    Slices.hashBytes (Bytes.Encode.encode (Bytes.Encode.string (String.join " " [ what, author, project, moduleName ])))


{-| Once the output is written, records what this build used of the store of the
MLIR fragment cache, which the state file is kept in too, and removes what no
build needs any more (`StoreSweep.sweep`). Under `--stats` it writes the counts
as the `SWEEP` line. Nothing happens when neither is on.
-}
sweepStore : Config.EcoConfig -> FEStats.Handle -> FilePath -> ModuleName.Canonical -> MLIR.TypeCensus -> Task x MLIR.TypeCensus
sweepStore ecoConfig stats cacheRoot entryHome census =
    let
        stateOn : Bool
        stateOn =
            SpecState.modeFor ecoConfig /= Config.CacheOff

        withState : StoreSweep.Use -> StoreSweep.Use
        withState use =
            if stateOn then
                { use | entries = entryKey entryHome :: definitionsKey entryHome :: use.entries }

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
counts as no file.
-}
openStateFile : Config.EcoConfig -> FilePath -> Maybe DefFacts.Source -> ModuleName.Canonical -> Task Never StateFile
openStateFile ecoConfig cacheRoot source entryHome =
    let
        none : StateFile
        none =
            { input = SpecState.noInput, place = Nothing }

        read : Store.Store -> String -> Task Never (Maybe Bytes)
        read store key =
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
                                            , definitions = Maybe.map (\s -> { s | bytes = definitions }) source
                                            }
                                        , place = Just { store = store, state = entryKey entryHome, definitions = definitionsKey entryHome }
                                        }
                                    )
                                    (read store (entryKey entryHome))
                                    (read store (definitionsKey entryHome))
                    )


{-| Writes the state file and the definitions file the monomorphizer made, each if
it made one, and under
`--stats` the `STATE` line with its counts. A write that fails is not an error.
The outcome is returned without the files' bytes. When no state file is in use,
or monomorphization failed, it writes nothing and returns the outcome as it is.
-}
writeStateFile : FEStats.Handle -> StateFile -> ( MonoSolver.Outcome, List ( String, Int ) ) -> Task Exit.Generate ( MonoSolver.Outcome, List ( String, Int ) )
writeStateFile stats stateFile ( outcome, timings ) =
    case ( outcome, stateFile.place ) of
        ( Ok ( graph, report, dumps ), Just place ) ->
            let
                write : String -> Maybe Bytes -> Task Exit.Generate Bool
                write key maybeBytes =
                    case maybeBytes of
                        Just bytes ->
                            Task.io (Store.writeEntry place.store Store.StateEntry key bytes)

                        Nothing ->
                            Task.succeed False
            in
            write place.definitions dumps.state.definitions
                |> Task.andThen (\_ -> write place.state dumps.state.bytes)
                |> Task.andThen
                    (\written ->
                        if FEStats.isEnabled stats then
                            Task.io
                                (System.IO.writeLn System.IO.stderr
                                    ("STATE "
                                        ++ SpecState.outputLine dumps.state
                                        ++ (if written then
                                                " written=1"

                                            else
                                                " written=0"
                                           )
                                        ++ Maybe.withDefault "" (Maybe.map ((++) "\n") (SpecState.computedLine dumps.state))
                                    )
                                )

                        else
                            Task.succeed ()
                    )
                -- Without the file's bytes, which nothing after this needs.
                |> Task.map (\_ -> ( Ok ( graph, report, { dumps | state = SpecState.noOutput } ), timings ))

        _ ->
            Task.succeed ( outcome, timings )


{-| Writes the LSS census and the `keys` and `loop` dumps, where the engine returned
them, runs the checks of the monomorphized graph, and returns the graph with the
rows for the names dump.

Stage arity, Dynamic types and port types are checked in every build, and layout
and the homes of lambdas under `mono.validate`. An error of the engine and a failed check both fail with
`GenerateMonomorphizationError`. `timings` are the engine's stages, to which the
checks' times are added for `--stats`.

-}
monoChecks : Config.EcoConfig -> FEStats.Handle -> ( MonoSolver.Outcome, List ( String, Int ) ) -> Task Exit.Generate ( Mono.MonoGraph, List String )
monoChecks ecoConfig stats ( outcome, timings0 ) =
    case outcome of
        Err err ->
            Task.throw (Exit.GenerateMonomorphizationError err)

        Ok ( monoGraph0, maybeLssReport, dumps ) ->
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


{-| Runs the stages of the monomorphizer (`MonoSolver.Staged`) and returns its
outcome with, under `--stats`, the milliseconds of each stage in order. The
work items `test.itemTimes` makes stages of are summed up (`itemLines`).
-}
runMonoStages : FEStats.Handle -> MonoSolver.Staged -> Task Exit.Generate ( MonoSolver.Outcome, List ( String, Int ) )
runMonoStages stats staged =
    if FEStats.isEnabled stats then
        Task.io Time.now
            |> Task.andThen (\t0 -> runMonoStagesTimed { stages = [], items = Dict.empty, histogram = Dict.empty } (Time.posixToMillis t0) staged)

    else
        Task.succeed () |> Task.map (\_ -> ( MonoSolver.runStaged staged, [] ))


{-| What `runMonoStagesTimed` gathers: the stages, newest first; the count, sum
and maximum of the milliseconds of the work items under each label; and the count
and sum of the items by the power of two their milliseconds are below.
-}
type alias StageTimes =
    { stages : List ( String, Int )
    , items : Dict String ( Int, Int, Int )
    , histogram : Dict Int ( Int, Int )
    }


{-| Runs `staged` to its end, reading the clock after each stage. Returns the outcome
with the times in `acc` and those of the stages run here, in order, followed by
`itemLines`. `before` is when the last stage ended, in milliseconds since the
epoch.
-}
runMonoStagesTimed : StageTimes -> Int -> MonoSolver.Staged -> Task Exit.Generate ( MonoSolver.Outcome, List ( String, Int ) )
runMonoStagesTimed acc before staged =
    case staged of
        MonoSolver.Finished outcome ->
            Task.succeed ( outcome, List.reverse acc.stages ++ itemLines acc )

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
                                    runMonoStagesTimed (addStageTime label (after - before) acc) after next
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
runRepresentationPhase : Config.EcoConfig -> FEStats.Handle -> TypeEnv.GlobalTypeEnv -> Mono.MonoGraph -> Task Exit.Generate Mono.MonoGraph
runRepresentationPhase ecoConfig stats globalTypeEnv g =
    FEStats.withPhaseLazy stats
        FEStats.PhaseRepresentation
        (\() ->
            case Steps.representation ecoConfig globalTypeEnv g of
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
runInlineSimplifyPhase : Config.EcoConfig -> FEStats.Handle -> Mono.MonoGraph -> Task Exit.Generate MonoBuildResult
runInlineSimplifyPhase ecoConfig stats monoGraph0 =
    FEStats.withPhaseLazy stats
        FEStats.PhaseInlineSimplify
        (\() ->
            let
                ( inlinedGraph0, inlineMetrics ) =
                    Steps.inline ecoConfig monoGraph0

                ( inlinedGraph, knownCtorReport ) =
                    Steps.knownCtorCase ecoConfig inlinedGraph0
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
                |> Task.map (\_ -> ( inlinedGraph, inlineMetrics ))
                |> Task.andThen (pruneAndReportInline ecoConfig)
        )
        |> Task.andThen (runGlobalOptPhase ecoConfig ecoConfig.mono.lss.report ecoConfig.list.report ecoConfig.borrow ecoConfig.cafMemo ecoConfig.cse stats)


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
another package's definition (`MonoInlineSimplify.unmatchedBareNames`).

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
                            (MonoInlineSimplify.unmatchedBareNames ecoConfig.inline inlinedGraph)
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
                                            case Array.get specId before.registry.reverseMapping |> Maybe.andThen identity of
                                                Just ( g, _ ) ->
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
            MonoInlineSimplify.residualTaxonomy inlineConfig graph
                |> List.map (\( bucket, n ) -> bucket ++ "=" ++ String.fromInt n)
                |> String.join " "

        fnResults =
            MonoInlineSimplify.functionResultCensus graph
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
            ++ String.fromInt (MonoInlineSimplify.countClosures graph)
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
                        MonoInlineSimplify.reshapeCensus m.clearedMembers graph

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
                        MonoInlineSimplify.reshapeReturnedUids m.clearedMembers graph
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
runGlobalOptPhase : Config.EcoConfig -> Bool -> Bool -> Config.BorrowConfig -> Config.CafMemoConfig -> Config.CseConfig -> FEStats.Handle -> Mono.MonoGraph -> Task Exit.Generate MonoBuildResult
runGlobalOptPhase mapTemplateCfg lssReport listReport borrowCfg cafMemo cseCfg stats simplifiedGraph =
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
                |> Task.map (\_ -> Steps.globalOptCore mapTemplateCfg simplifiedGraph)
                |> Task.andThen (globalOptCseStep cfg)
                |> Task.andThen (globalOptDedupeStep cfg)
                |> Task.andThen (globalOptHoistStep cfg)
                |> Task.andThen (globalOptReportStep cfg)
        )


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
            , namesRows = []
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
        writeLnErr (CafDedupe.renderStats dedupeStats)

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
                    writeLnErr (ListCombinators.report hoistedGraph)

                else
                    Task.succeed ()
            )
        |> Task.andThen
            (\_ ->
                if listReport then
                    -- Derived here from the final graph rather than taken
                    -- from the backend, which derives it again for emission.
                    writeLnErr
                        (ListTemplate.report
                            (ListTemplate.derive mapTemplateCfg hoistedGraph)
                        )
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
writeMonoMlirStreaming debugPolicy ecoConfig stats root maybeBuildDir localPackages details artifacts target =
    buildMonoGraph debugPolicy ecoConfig stats root maybeBuildDir localPackages details artifacts
        |> Task.andThen
            (\{ monoGraph, namesRows } ->
                postOptCensus ecoConfig stats monoGraph
                    |> Task.andThen
                        (\( namesLine, dumpGraphRows ) ->
                            FEStats.withPhaseLazy stats
                                FEStats.PhaseMlir
                                (\() ->
                                    File.withStreamingWriter target
                                        (\writeChunk ->
                                            MLIR.streamMlirToWriter ecoConfig monoGraph writeChunk
                                        )
                                        |> Task.mapError never
                                )
                                |> Task.andThen (writeCodegenReports ecoConfig stats)
                                |> Task.andThen (writeNamesDump ecoConfig namesRows dumpGraphRows)
                                |> Task.andThen (writeNamesCensus namesLine)
                        )
            )


{-| Builds the program as `writeMonoMlirStreaming` does and writes it to `target`
as MLIR bytecode.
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
writeMonoMlirStreamingBytecode debugPolicy ecoConfig stats root maybeBuildDir localPackages details artifacts target =
    buildMonoGraph debugPolicy ecoConfig stats root maybeBuildDir localPackages details artifacts
        |> Task.andThen
            (\{ monoGraph, namesRows, entryHome } ->
                postOptCensus ecoConfig stats monoGraph
                    |> Task.andThen
                        (\( namesLine, dumpGraphRows ) ->
                            FEStats.withPhaseLazy stats
                                FEStats.PhaseMlir
                                (\() ->
                                    MLIR.streamMlirBytecode ecoConfig monoGraph (Stuff.unitCacheWithBuildDir root maybeBuildDir) (entryKey entryHome) target
                                        |> Task.mapError never
                                )
                                |> Task.andThen (writeCodegenReports ecoConfig stats)
                                |> Task.andThen (sweepStore ecoConfig stats (Stuff.unitCacheWithBuildDir root maybeBuildDir) entryHome)
                                |> Task.andThen (writeNamesDump ecoConfig namesRows dumpGraphRows)
                                |> Task.andThen (writeNamesCensus namesLine)
                        )
            )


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
