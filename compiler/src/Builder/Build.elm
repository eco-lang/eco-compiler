module Builder.Build exposing
    ( Artifacts(..), ArtifactsData, BResult, Module(..), Root(..), TypedModule, encodedTyped
    , CachedInterface(..), Dependencies
    , DocsGoal, keepDocs, ignoreDocs, writeDocs
    , fromExposed, fromPaths, fromPathsWith, CacheMode(..)
    , getRootNames, cachedInterfaceDecoder
    )

{-| Compiles a project's own modules, reusing what earlier builds left on disk
wherever it can. Packages are compiled elsewhere: this module starts from the
project details that `Builder.Deps.Details` loads, which hold the dependencies'
interfaces and entries for project modules, each recording what the build that
saved it saw.

A build is asked for in one of two ways. `fromExposed` names modules, and can
return their documentation or write it to a file; it uses the erased pipeline
and writes caches. `fromPaths` and `fromPathsWith` name `.elm` files and
produce `Artifacts` for code generation. A file named this way is a _root_. An
_inside root_ lies in one of the project's source directories and is the module
its path there names. An _outside root_ lies outside every source directory. It
is never reused from an earlier build, and nothing about it is cached.

A build has two phases, and both work on many modules at once, on threads of
their own.

The _crawl_ discovers the modules. Starting from the named modules or files, it
finds each module's file in the source directories, decides the module's
`Status`, and crawls the modules it imports. A module that no source directory
has is looked for among the _foreign_ modules, those a direct dependency
exposes, and, in a project that may contain kernel code
(`Compiler.Parse.Module.isKernel`), among kernel `.js` files. Between the phases
the build stops if it finds an import cycle, or one of certain clashes between a
root's module name and another module's.

The _check_ decides each module's `BResult` once its imports have theirs. A
module's details entry records, among other things, the hash of its source, the
hash of its interface (its `.eci` file), the hash of its artifact (its `.eco` or `.ecot`
file), and for each import from the project the
hash of its interface and the hash of the part of it that the module asks for. A
module is compiled against those parts only, not against the whole interfaces
(CANON\_007). A module is reused from disk when all of these hold:

  - the crawl found one file for it, wherever it is, and the hash of its bytes is
    the recorded one;
  - no documentation is needed for it;
  - none of its imports is missing or ambiguous, has errors, or is blocked;
  - the interface of each of its imports from the project has the hash its entry
    records, whichever build compiled it, or else the part the module asks for has;
  - the artifact this kind of build reads is on disk: the `.ecot` file for a
    typed build, the `.eco` file for an untyped one;
  - each of its files that is read has the hash that its entry records.

The last is not known until a file is read, and `Builder.Generate` reads the artifacts.
Several builds can work in one project at a time, and none waits for another, so a file
can be replaced after the entries were loaded. When one with another hash is found, the
build is done again without the entry of that module (`Details.withoutStale`).

Otherwise an Elm module of the project is compiled, unless the crawl found a
problem with it or its imports prevent it.

A module is _blocked_, and not compiled, when one of its imports has errors or
is blocked, or when a cached import's interface was needed, to compile the module
or to compare the part it asks for, and could not be read. If an import
was not found or is ambiguous, the importing module has an error instead, whatever
its other imports are.

For a module it compiles without errors that is not an outside root, a build that
writes caches writes the `.eci` file when the interface changed, then the `.eco` or `.ecot`
file. It finally writes `d.dat` with the new entries of those modules, and of the
modules reused although an import's interface has another hash. A build that is
killed before that leaves files that the entries do not describe, which a later build
finds by their hashes. A `OneShot` build writes none of these files.

Threads hand values to each other through MVars (see `Eco.MVar`). The functions
that take, read and put a value ask for a byte encoder or decoder and do not use
it; the codecs at the end of the file are for those arguments. An MVar keeps its
value alive until the value is taken or the MVar is dropped, so the tables of
status and result MVars are dropped once their values have been read.


# Build Results

@docs Artifacts, ArtifactsData, BResult, Module, Root, TypedModule, encodedTyped


# Module Status

@docs CachedInterface, Dependencies


# Documentation Generation

@docs DocsGoal, keepDocs, ignoreDocs, writeDocs


# Build Entry Points

@docs fromExposed, fromPaths, fromPathsWith, CacheMode


# Utilities

@docs getRootNames, cachedInterfaceDecoder

-}

import Basics.Extra exposing (flip)
import Builder.Deps.Details as Details
import Builder.Eco.FEStats as FEStats
import Builder.Elm.Outline as Outline
import Builder.File as File
import Builder.MovedModule as MovedModule
import Builder.Reporting as Reporting
import Builder.Reporting.Exit as Exit
import Builder.Reporting.ModuleError as ModuleError
import Builder.Stuff as Stuff
import Bytes exposing (Bytes)
import Bytes.Decode
import Bytes.Encode
import Codec.Utf8 as Utf8
import Compiler.Canonicalize.ImportError as Import
import Compiler.Canonicalize.ImportUse as ImportUse
import Compiler.Compile as Compile
import Compiler.Core.Annotation as A
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Docs as Docs
import Compiler.Docs.Error as EDocs
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.Error as Error
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.Interface as I
import Compiler.IR.Kernel.Chunk as Chunk
import Compiler.IR.Optimized as Opt
import Compiler.IR.Source as Src
import Compiler.IR.Typed.ModuleArtifact as TMod
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.Json.Encode as E
import Compiler.Parse.Error as Syntax
import Compiler.Parse.Kernel as Kernel
import Compiler.Parse.Module as Parse
import Data.Graph as Graph
import Data.Map
import Data.NonEmptyList as NE
import Data.OneOrMore as OneOrMore
import Data.Set as EverySet
import Dict exposing (Dict)
import Eco.Hash
import System.Crash exposing (crash)
import System.IO exposing (FilePath, MVar(..))
import Task exposing (Task)
import Utils.Bytes.Decode as BD
import Utils.Bytes.Encode as BE
import Utils.Main as Utils
import Utils.Task.Extra as Task



-- ====== ENVIRONMENT ======


{-| Settings and inputs that the threads of one build share: where the project is,
how it is laid out, what its details record, and the options the build was
started with.

`projectType` is a `KernelApplication` when an application is built with a
kernel package name. `needsTypedOpt` selects the typed pipeline, whose
per-module artifact is `.ecot`, over the erased one, whose artifact is `.eco`.
`locals` and `foreigns` are the details' entries for the project's modules and
for the modules the direct dependencies expose.

-}
type alias EnvData =
    { key : Reporting.BKey
    , root : String
    , maybeBuildDir : Maybe String
    , projectType : Parse.ProjectType
    , srcDirs : List AbsoluteSrcDir
    , locals : Dict ModuleName.Raw Details.Local
    , foreigns : Dict ModuleName.Raw Details.Foreign
    , needsTypedOpt : Bool
    , stats : FEStats.Handle
    , cacheMode : CacheMode
    }


{-| The shared settings of one build (see `EnvData`), made by `makeEnv`.
-}
type Env
    = Env EnvData


{-| Whether a build writes its per-module caches.

`WriteCaches` writes a compiled module's `.eci` when its interface changed, then
its `.eco` or `.ecot`, and records the module in `d.dat`. It writes nothing for a
root outside the source directories.
`OneShot` writes none of these, so the build leaves them as they were. The
returned artifacts are the same in either mode.

-}
type CacheMode
    = WriteCaches
    | OneShot


{-| Builds the `Env` for one build from the project details, resolving the
source directories against `root` and canonicalizing them. A package's only
source directory is `src`. An application becomes a kernel application, with
its modules belonging to that package, when `maybeKernelPackage` names one; for
a package `maybeKernelPackage` is ignored.
-}
makeEnv : CacheMode -> Reporting.BKey -> FilePath -> Maybe String -> Maybe Pkg.Name -> Details.Details -> Bool -> FEStats.Handle -> Task Never Env
makeEnv cacheMode key root maybeBuildDir maybeKernelPackage (Details.Details detailsData) needsTypedOpt stats =
    case detailsData.outline of
        Details.ValidApp givenSrcDirs ->
            Utils.listTraverse (toAbsoluteSrcDir root) (NE.toList givenSrcDirs)
                |> Task.map
                    (\srcDirs ->
                        Env
                            { key = key
                            , root = root
                            , maybeBuildDir = maybeBuildDir
                            , projectType =
                                case maybeKernelPackage of
                                    Nothing ->
                                        Parse.Application

                                    Just pkg ->
                                        Parse.KernelApplication pkg
                            , srcDirs = srcDirs
                            , locals = detailsData.locals
                            , foreigns = detailsData.foreigns
                            , needsTypedOpt = needsTypedOpt
                            , stats = stats
                            , cacheMode = cacheMode
                            }
                    )

        Details.ValidPkg pkg _ _ ->
            toAbsoluteSrcDir root (Outline.RelativeSrcDir "src")
                |> Task.map
                    (\srcDir ->
                        Env
                            { key = key
                            , root = root
                            , maybeBuildDir = maybeBuildDir
                            , projectType = Parse.Package pkg
                            , srcDirs = [ srcDir ]
                            , locals = detailsData.locals
                            , foreigns = detailsData.foreigns
                            , needsTypedOpt = needsTypedOpt
                            , stats = stats
                            , cacheMode = cacheMode
                            }
                    )



-- ====== SOURCE DIRECTORY ======


{-| A source directory as a canonical absolute path. Values are made by
`toAbsoluteSrcDir`, and `dropPrefix` relies on the canonical form to compare a
root's path with the directory.
-}
type AbsoluteSrcDir
    = AbsoluteSrcDir FilePath


{-| Resolves a source directory from the outline against the project `root` and
canonicalizes it.
-}
toAbsoluteSrcDir : FilePath -> Outline.SrcDir -> Task Never AbsoluteSrcDir
toAbsoluteSrcDir root srcDir =
    Task.map AbsoluteSrcDir
        (Utils.dirCanonicalizePath
            (case srcDir of
                Outline.AbsoluteSrcDir dir ->
                    dir

                Outline.RelativeSrcDir dir ->
                    Utils.fpCombine root dir
            )
        )


{-| Returns `path` inside the source directory.
-}
addRelative : AbsoluteSrcDir -> FilePath -> FilePath
addRelative (AbsoluteSrcDir srcDir) path =
    Utils.fpCombine srcDir path



-- ====== FORK ======


{-| Starts `work` on a thread of its own and returns, without waiting for it, the
MVar its result will be put into. `encoder` is the argument `Utils.putMVar` asks
for.
-}
fork : (a -> Bytes.Encode.Encoder) -> Task Never a -> Task Never (MVar a)
fork encoder work =
    Utils.newEmptyMVar
        |> Task.andThen
            (\mvar ->
                Utils.forkIO (Task.andThen (Utils.putMVar encoder mvar) work)
                    |> Task.map (\_ -> mvar)
            )


{-| Forks `func` for every entry of `dict` and returns the MVars their results
will arrive in, under the same keys.
-}
dictForkWithKey : (b -> Bytes.Encode.Encoder) -> (comparable -> a -> Task Never b) -> Dict comparable a -> Task Never (Dict comparable (MVar b))
dictForkWithKey encoder func dict =
    Utils.dictTraverseWithKey (\k v -> fork encoder (func k v)) dict



-- ====== FROM EXPOSED ======


{-| Builds the named modules and the project modules they import, directly or
not, then produces what `docsGoal` asks for.

Documentation is generated only for the named modules, and when the goal needs
it none of them is reused from the cache. The erased pipeline is used, and
caches are written.

The build fails, in this order, with an import cycle, with
`BP_CannotLoadDependencies`, with the named modules that cannot be found or are
ambiguous (`BP_MissingExposed`), or with every module that has errors.

-}
fromExposed : Reporting.Style -> FilePath -> Maybe String -> Maybe Pkg.Name -> Details.Details -> DocsGoal docs -> FEStats.Handle -> NE.Nonempty ModuleName.Raw -> Task Never (Result Exit.BuildProblem docs)
fromExposed style root maybeBuildDir maybeKernelPackage storedDetails docsGoal stats ((NE.Nonempty e es) as exposed) =
    Reporting.trackBuild style <|
        \key ->
            withoutStale storedDetails <|
                \details ->
                    makeEnv WriteCaches key root maybeBuildDir maybeKernelPackage details False stats
                        |> Task.andThen (crawlExposed details docsGoal (e :: es))
                        |> Task.andThen (compileExposed root maybeBuildDir details docsGoal exposed)


{-| Performs `build` with the details, and again without the entries of the modules whose
interface could not be used (`BuildCorruptCache`), so that those are compiled.
-}
withoutStale : Details.Details -> (Details.Details -> Task Never (Result Exit.BuildProblem a)) -> Task Never (Result Exit.BuildProblem a)
withoutStale details build =
    let
        staleIn : Exit.BuildProblem -> List ModuleName.Raw
        staleIn problem =
            case problem of
                Exit.BuildCorruptCache names ->
                    names

                _ ->
                    []
    in
    Task.run (Details.withoutStale staleIn (\forgotten -> Task.eio identity (build (Details.forget forgotten details))))


{-| Crawls from `modules`, which need documentation when `docsGoal` does, and
returns every crawled module's status with the MVar of the dependency
interfaces.
-}
crawlExposed : Details.Details -> DocsGoal docs -> List ModuleName.Raw -> Env -> Task Never { dmvar : MVar (Maybe Dependencies), statuses : Dict ModuleName.Raw Status, env : Env }
crawlExposed details docsGoal modules env =
    let
        docsNeed : DocsNeed
        docsNeed =
            toDocsNeed docsGoal
    in
    Details.loadInterfaces details
        |> Task.andThen (crawlExposedModules env docsNeed modules)
        |> Task.map (buildCrawlResult env)


{-| Crawls from `modules` and pairs every crawled module's status with `dmvar`.
-}
crawlExposedModules : Env -> DocsNeed -> List ModuleName.Raw -> MVar (Maybe Dependencies) -> Task Never ( MVar (Maybe Dependencies), Dict ModuleName.Raw Status )
crawlExposedModules env docsNeed modules dmvar =
    Utils.newEmptyMVar
        |> Task.andThen (crawlAndCollectStatuses env docsNeed modules)
        |> Task.map (\statuses -> ( dmvar, statuses ))


{-| Forks a crawler for each of `modules` and returns the status of every
module crawled, the named ones and all they import.

The status dict MVar is still empty while the crawlers start, so any crawler
that reaches an import waits until the named modules' own MVars are in the
dict, and no import starts a second crawl of one of them.

-}
crawlAndCollectStatuses : Env -> DocsNeed -> List ModuleName.Raw -> MVar StatusDict -> Task Never (Dict ModuleName.Raw Status)
crawlAndCollectStatuses env docsNeed modules mvar =
    Utils.dictFromKeysA (fork statusEncoder << crawlModule env mvar docsNeed) modules
        |> Task.andThen (waitForCrawlResults mvar)


{-| Puts `roots` into the status dict MVar, waits for each of their statuses,
and returns every status in the dict, dropping the MVars (see
`takeAndDropStatuses`).
-}
waitForCrawlResults : MVar StatusDict -> StatusDict -> Task Never (Dict ModuleName.Raw Status)
waitForCrawlResults mvar roots =
    Utils.putMVar statusDictEncoder mvar roots
        |> Task.andThen (\_ -> Utils.dictMapM__ (Utils.readMVar statusDecoder) roots)
        |> Task.andThen (\_ -> takeAndDropStatuses mvar)


{-| Takes the status dict out of `smvar`, reads every status in it, then drops
every status MVar and `smvar` itself, and returns the statuses.

An `SChanged` status holds a module's source text and parsed module, which its
MVar would otherwise keep alive.

Call this only once the status of everything the crawl started from has been
read. A crawler waits for the statuses of the crawlers it forks before putting
its own, so the crawls they started have finished by then.

-}
takeAndDropStatuses : MVar StatusDict -> Task Never (Dict ModuleName.Raw Status)
takeAndDropStatuses smvar =
    Utils.takeMVar statusDictDecoder smvar
        |> Task.andThen
            (\sdict ->
                Utils.dictTraverse (Utils.readMVar statusDecoder) sdict
                    |> Task.andThen
                        (\statuses ->
                            Utils.dictMapM__ Utils.dropMVar sdict
                                |> Task.andThen (\_ -> Utils.dropMVar smvar)
                                |> Task.map (\_ -> statuses)
                        )
            )


{-| Packages the outcome of a crawl with `env` for the compile phase.
-}
buildCrawlResult : Env -> ( MVar (Maybe Dependencies), Dict ModuleName.Raw Status ) -> { dmvar : MVar (Maybe Dependencies), statuses : Dict ModuleName.Raw Status, env : Env }
buildCrawlResult env ( dmvar, statuses ) =
    { dmvar = dmvar, statuses = statuses, env = env }


{-| Returns the problem `checkMidpoint` finds or, if there is none, checks every
crawled module and produces the result for `exposed`.
-}
compileExposed : FilePath -> Maybe String -> Details.Details -> DocsGoal docs -> NE.Nonempty ModuleName.Raw -> { dmvar : MVar (Maybe Dependencies), statuses : Dict ModuleName.Raw Status, env : Env } -> Task Never (Result Exit.BuildProblem docs)
compileExposed root maybeBuildDir details docsGoal exposed { dmvar, statuses, env } =
    checkMidpoint dmvar statuses
        |> Task.andThen (handleExposedMidpoint root maybeBuildDir details docsGoal exposed statuses env)


{-| Returns the problem the midpoint check found, or checks every crawled module,
writes the details, and produces the result for `exposed`.
-}
handleExposedMidpoint : FilePath -> Maybe String -> Details.Details -> DocsGoal docs -> NE.Nonempty ModuleName.Raw -> Dict ModuleName.Raw Status -> Env -> Result Exit.BuildProjectProblem Dependencies -> Task Never (Result Exit.BuildProblem docs)
handleExposedMidpoint root maybeBuildDir details docsGoal exposed statuses env midpoint =
    case midpoint of
        Err problem ->
            Task.succeed (Err (Exit.BuildProjectProblem problem))

        Ok foreigns ->
            compileAndFinalize root maybeBuildDir details foreigns statuses env
                |> Task.andThen (finalizeExposed root docsGoal exposed)


{-| Checks every crawled module, writes `d.dat` with the compiled modules' new
entries, and returns every module's result. The details are written
whatever the build's `CacheMode`.
-}
compileAndFinalize : FilePath -> Maybe String -> Details.Details -> Dependencies -> Dict ModuleName.Raw Status -> Env -> Task Never (Dict ModuleName.Raw BResult)
compileAndFinalize root maybeBuildDir details foreigns statuses env =
    Utils.newEmptyMVar
        |> Task.andThen (compileAllModules env foreigns statuses)
        |> Task.andThen (collectResultsAndWriteDetails root maybeBuildDir details)


{-| Forks a check of every crawled module and returns their result MVars,
together with `rmvar`, the MVar the checks read them from, which is still
empty.
-}
compileAllModules : Env -> Dependencies -> Dict ModuleName.Raw Status -> MVar ResultDict -> Task Never ( MVar ResultDict, Dict ModuleName.Raw (MVar BResult) )
compileAllModules env foreigns statuses rmvar =
    dictForkWithKey bResultEncoder (checkModule env foreigns rmvar) statuses
        |> Task.map (\resultMVars -> ( rmvar, resultMVars ))


{-| Gives the checks the result MVars, waits for every result, drops the MVars,
then writes the details and returns the results.
-}
collectResultsAndWriteDetails : FilePath -> Maybe String -> Details.Details -> ( MVar (Dict ModuleName.Raw (MVar BResult)), Dict ModuleName.Raw (MVar BResult) ) -> Task Never (Dict ModuleName.Raw BResult)
collectResultsAndWriteDetails root maybeBuildDir details ( rmvar, resultMVars ) =
    Utils.putMVar dictRawMVarBResultEncoder rmvar resultMVars
        |> Task.andThen (\_ -> Utils.dictTraverse (Utils.readMVar bResultDecoder) resultMVars)
        |> Task.andThen
            (\results ->
                Utils.dictMapM__ Utils.dropMVar resultMVars
                    |> Task.andThen (\_ -> Utils.dropMVar rmvar)
                    |> Task.andThen (\_ -> writeDetailsAndReturn root maybeBuildDir details results)
            )


{-| Writes `d.dat` with the entries of the modules compiled in `results` and
returns `results`.
-}
writeDetailsAndReturn : FilePath -> Maybe String -> Details.Details -> Dict ModuleName.Raw BResult -> Task Never (Dict ModuleName.Raw BResult)
writeDetailsAndReturn root maybeBuildDir details results =
    writeDetails root maybeBuildDir details results
        |> Task.map (\_ -> results)



-- ====== FROM PATHS ======


{-| What a build from paths hands on: the package the project's modules belong
to, the dependency interfaces, the roots in the order they were given, and the
compiled modules.

`pkg` is a placeholder name for an application that is not a kernel
application. `modules` holds the project's modules that the build reached and
the outside roots, not foreign or kernel modules. `kernels` holds the kernel
modules the build found in the project's own source directories, with their
parsed code, for JavaScript output.

-}
type alias ArtifactsData =
    { pkg : Pkg.Name
    , deps : Dependencies
    , roots : NE.Nonempty Root
    , modules : List Module
    , kernels : List ( ModuleName.Raw, List Chunk.Chunk )
    }


{-| The result of a successful build from paths (see `ArtifactsData`).
-}
type Artifacts
    = Artifacts ArtifactsData


{-| One compiled project module, as the artifacts carry it.

`Fresh` is a module compiled in this build, including an outside root. It
carries its interface; its erased graph, which on a typed build is the stub
`Compiler.IR.Optimized.typedPathStub` returns; and its typed graph and type
environment together (`TypedModule`), `Nothing` on an untyped build.

`Cached` is a module reused from disk without compiling. Its `Bool` says
whether it defines `main`, its `String` is the hash that its artifact must have
(`Details.LocalData`), and its MVar holds what is known of its interface
(see `CachedInterface`).

-}
type Module
    = Fresh ModuleName.Raw I.Interface Opt.LocalGraph (Maybe TypedModule)
    | Cached ModuleName.Raw Bool String (MVar CachedInterface)


{-| The typed graph and type environment of a module compiled in this build.

`encoded` has the bytes of the module's `.ecot` file when this build has made them,
which it does where it writes the file (`writeObjects`): they are what
`TMod.typedModuleArtifactEncoder` gives for these very two fields. Whoever needs the
bytes later in the build takes them from here and does not encode the module again
(`encodedTyped`, BUILD\_007). So a record that is made with another graph or environment
has `Nothing` here.

-}
type alias TypedModule =
    { typedGraph : TOpt.LocalGraph Name
    , typeEnv : TypeEnv.ModuleTypeEnv
    , encoded : Maybe Bytes
    }


{-| The interfaces of the dependencies' modules, keyed by canonical module name.
This is the same type as `Builder.Deps.Details.Interfaces`, whose docstring says
which modules have one and which of those are reduced to their types.
-}
type alias Dependencies =
    Data.Map.Dict String ModuleName.Canonical I.DependencyInterface


{-| Builds the modules at `paths` and the project modules they import, directly
or not, writing caches, and returns the artifacts. `needsTypedOpt` selects the
typed pipeline over the erased one.

The build fails when a path cannot be a root: it does not lead to an `.elm`
file, it lies in two source directories, its path below a source directory is
not a module name, or another source directory has the same module. It fails
when two paths lead to one file, on an import cycle, when an outside root has
the module name of another root or of an Elm module the crawl found in the
project, and when a direct dependency exposes a module with an inside root's
name. It fails when the dependency interfaces cannot be loaded, and with
every module and outside root that has errors.

-}
fromPaths : Reporting.Style -> FilePath -> Maybe String -> Maybe Pkg.Name -> Details.Details -> Bool -> FEStats.Handle -> NE.Nonempty FilePath -> Task Never (Result Exit.BuildProblem Artifacts)
fromPaths =
    fromPathsWith WriteCaches


{-| Does what `fromPaths` does, writing caches only when `cacheMode` is
`WriteCaches`.
-}
fromPathsWith : CacheMode -> Reporting.Style -> FilePath -> Maybe String -> Maybe Pkg.Name -> Details.Details -> Bool -> FEStats.Handle -> NE.Nonempty FilePath -> Task Never (Result Exit.BuildProblem Artifacts)
fromPathsWith cacheMode style root maybeBuildDir maybeKernelPackage storedDetails needsTypedOpt stats paths =
    Reporting.trackBuild style <|
        \key ->
            withoutStale storedDetails <|
                \details ->
                    makeEnv cacheMode key root maybeBuildDir maybeKernelPackage details needsTypedOpt stats
                        |> Task.andThen (findAndBuildFromPaths root maybeBuildDir details paths)


{-| Locates the roots at `paths` and, when they are all valid, crawls and
compiles from them.
-}
findAndBuildFromPaths : FilePath -> Maybe String -> Details.Details -> NE.Nonempty FilePath -> Env -> Task Never (Result Exit.BuildProblem Artifacts)
findAndBuildFromPaths root maybeBuildDir details paths env =
    findRoots env paths
        |> Task.andThen (handleFoundRoots root maybeBuildDir details env)


{-| Returns the problem found while locating the roots, or crawls and compiles
from them.
-}
handleFoundRoots : FilePath -> Maybe String -> Details.Details -> Env -> Result Exit.BuildProjectProblem (NE.Nonempty RootLocation) -> Task Never (Result Exit.BuildProblem Artifacts)
handleFoundRoots root maybeBuildDir details env elroots =
    case elroots of
        Err problem ->
            Task.succeed (Err (Exit.BuildProjectProblem problem))

        Ok lroots ->
            crawlPaths details env lroots
                |> Task.andThen (compilePaths root maybeBuildDir details env)


{-| What the crawl of a build from paths passes on: the MVar of the dependency
interfaces, every crawled module's status, and each root's status in the order
the roots were given.
-}
type alias PathsBuildContext =
    { dmvar : MVar (Maybe Dependencies)
    , statuses : Dict ModuleName.Raw Status
    , sroots : NE.Nonempty RootStatus
    }


{-| Crawls from the roots, and returns the outcome with the MVar of the
dependency interfaces.
-}
crawlPaths : Details.Details -> Env -> NE.Nonempty RootLocation -> Task Never PathsBuildContext
crawlPaths details env lroots =
    Details.loadInterfaces details
        |> Task.andThen (crawlPathRoots env lroots)


{-| Crawls from the roots, starting from an empty status dict.
-}
crawlPathRoots : Env -> NE.Nonempty RootLocation -> MVar (Maybe Dependencies) -> Task Never PathsBuildContext
crawlPathRoots env lroots dmvar =
    Utils.newMVar statusDictEncoder Dict.empty
        |> Task.andThen (crawlRootsAndCollect env lroots dmvar)


{-| Forks a crawler for each root and returns the roots' statuses and every
crawled module's status.
-}
crawlRootsAndCollect : Env -> NE.Nonempty RootLocation -> MVar (Maybe Dependencies) -> MVar StatusDict -> Task Never PathsBuildContext
crawlRootsAndCollect env lroots dmvar smvar =
    Utils.nonEmptyListTraverse (fork rootStatusEncoder << crawlRoot env smvar) lroots
        |> Task.andThen readAndDropRootStatuses
        |> Task.andThen (collectPathStatuses dmvar smvar)


{-| Waits for every root's status, then drops the roots' MVars and returns the
statuses. An `SOutsideOk` status holds the root's source text and parsed
module, which the MVar would otherwise keep alive.
-}
readAndDropRootStatuses : NE.Nonempty (MVar RootStatus) -> Task Never (NE.Nonempty RootStatus)
readAndDropRootStatuses rootMVars =
    Utils.nonEmptyListTraverse (Utils.readMVar rootStatusDecoder) rootMVars
        |> Task.andThen
            (\sroots ->
                Utils.nonEmptyListTraverse Utils.dropMVar rootMVars
                    |> Task.map (\_ -> sroots)
            )


{-| Reads every crawled module's status (see `takeAndDropStatuses`) and returns
it with `dmvar` and `sroots` for the compile phase.
-}
collectPathStatuses : MVar (Maybe Dependencies) -> MVar StatusDict -> NE.Nonempty RootStatus -> Task Never PathsBuildContext
collectPathStatuses dmvar smvar sroots =
    takeAndDropStatuses smvar
        |> Task.map (\statuses -> { dmvar = dmvar, statuses = statuses, sroots = sroots })


{-| Returns the problem `checkMidpointAndRoots` finds or, if there is none,
finishes the build (see `compilePathModules`).
-}
compilePaths : FilePath -> Maybe String -> Details.Details -> Env -> PathsBuildContext -> Task Never (Result Exit.BuildProblem Artifacts)
compilePaths root maybeBuildDir details env { dmvar, statuses, sroots } =
    checkMidpointAndRoots dmvar statuses sroots
        |> Task.andThen (handlePathsMidpoint root maybeBuildDir details env statuses sroots)


{-| Returns the problem the midpoint check found, or finishes the build (see
`compilePathModules`).
-}
handlePathsMidpoint : FilePath -> Maybe String -> Details.Details -> Env -> Dict ModuleName.Raw Status -> NE.Nonempty RootStatus -> Result Exit.BuildProjectProblem Dependencies -> Task Never (Result Exit.BuildProblem Artifacts)
handlePathsMidpoint root maybeBuildDir details env statuses sroots midpoint =
    case midpoint of
        Err problem ->
            Task.succeed (Err (Exit.BuildProjectProblem problem))

        Ok foreigns ->
            compilePathModules root maybeBuildDir details env foreigns statuses sroots


{-| Checks every crawled module and every root, writes the details unless the
build is `OneShot`, and turns the results into the artifacts or a problem.
-}
compilePathModules : FilePath -> Maybe String -> Details.Details -> Env -> Dependencies -> Dict ModuleName.Raw Status -> NE.Nonempty RootStatus -> Task Never (Result Exit.BuildProblem Artifacts)
compilePathModules root maybeBuildDir details env foreigns statuses sroots =
    Utils.newEmptyMVar
        |> Task.andThen (compilePathsWithMVar env foreigns statuses sroots)
        |> Task.andThen (finalizePathBuild root maybeBuildDir details env foreigns)


{-| Forks a check of every crawled module, then a check of every root.
-}
compilePathsWithMVar : Env -> Dependencies -> Dict ModuleName.Raw Status -> NE.Nonempty RootStatus -> MVar ResultDict -> Task Never PathCompileState
compilePathsWithMVar env foreigns statuses sroots rmvar =
    dictForkWithKey bResultEncoder (checkModule env foreigns rmvar) statuses
        |> Task.andThen (checkRootsAndCollect env sroots rmvar)


{-| The MVars of the check phase of a build from paths: the one the checks read
the result MVars from, each module's result MVar, and each root's result MVar.
-}
type alias PathCompileState =
    { rmvar : MVar ResultDict
    , resultsMVars : Dict ModuleName.Raw (MVar BResult)
    , rrootMVars : NE.Nonempty (MVar RootResult)
    }


{-| Gives the module checks the result MVars, then forks a check of every root.
-}
checkRootsAndCollect : Env -> NE.Nonempty RootStatus -> MVar ResultDict -> Dict ModuleName.Raw (MVar BResult) -> Task Never PathCompileState
checkRootsAndCollect env sroots rmvar resultsMVars =
    Utils.putMVar resultDictEncoder rmvar resultsMVars
        |> Task.andThen (\_ -> Utils.nonEmptyListTraverse (checkRoot env resultsMVars >> fork rootResultEncoder) sroots)
        |> Task.map (\rrootMVars -> { rmvar = rmvar, resultsMVars = resultsMVars, rrootMVars = rrootMVars })


{-| Waits for every module's result and every root's result, writes the details
unless the build is `OneShot`, drops all those MVars and `rmvar`, and builds
the artifacts or the problem.

The module result MVars are dropped only after every root's result has been
read, because the check of an outside root reads them and would fail to find
one that had already been dropped. Once every root's result is in, every check
has finished and nothing reads these MVars again.

-}
finalizePathBuild : FilePath -> Maybe String -> Details.Details -> Env -> Dependencies -> PathCompileState -> Task Never (Result Exit.BuildProblem Artifacts)
finalizePathBuild root maybeBuildDir details env foreigns { rmvar, resultsMVars, rrootMVars } =
    Utils.dictTraverse (Utils.readMVar bResultDecoder) resultsMVars
        |> Task.andThen (writeDetailsAndCollectRoots (envCacheMode env) root maybeBuildDir details rrootMVars)
        |> Task.andThen
            (\collected ->
                Utils.dictMapM__ Utils.dropMVar resultsMVars
                    |> Task.andThen (\_ -> Utils.nonEmptyListTraverse Utils.dropMVar rrootMVars)
                    |> Task.andThen (\_ -> Utils.dropMVar rmvar)
                    |> Task.map (\_ -> collected)
            )
        |> Task.andThen (\(( results, _ ) as collected) -> nameStale results (toArtifactsFromResults env foreigns collected))


{-| Writes `d.dat` with the entries of the modules compiled in `results`, unless
`cacheMode` is `OneShot`, then waits for every root's result.
-}
writeDetailsAndCollectRoots : CacheMode -> FilePath -> Maybe String -> Details.Details -> NE.Nonempty (MVar RootResult) -> Dict ModuleName.Raw BResult -> Task Never ( Dict ModuleName.Raw BResult, NE.Nonempty RootResult )
writeDetailsAndCollectRoots cacheMode root maybeBuildDir details rrootMVars results =
    (case cacheMode of
        WriteCaches ->
            writeDetails root maybeBuildDir details results

        OneShot ->
            -- No local entries may claim artifacts this build did not write.
            Task.succeed ()
    )
        |> Task.andThen (\_ -> Utils.nonEmptyListTraverse (Utils.readMVar rootResultDecoder) rrootMVars)
        |> Task.map (\rroots -> ( results, rroots ))


{-| Returns the build's `CacheMode`.
-}
envCacheMode : Env -> CacheMode
envCacheMode (Env envData) =
    envData.cacheMode


{-| Builds the artifacts, or the problem, from the module results and the root
results (see `toArtifacts`).
-}
toArtifactsFromResults : Env -> Dependencies -> ( Dict ModuleName.Raw BResult, NE.Nonempty RootResult ) -> Result Exit.BuildProblem Artifacts
toArtifactsFromResults env foreigns ( results, rroots ) =
    toArtifacts env foreigns results rroots



-- ====== GET ROOT NAMES ======


{-| Returns the module name of every root, in the order the roots were given.
-}
getRootNames : Artifacts -> NE.Nonempty ModuleName.Raw
getRootNames (Artifacts a) =
    NE.map getRootName a.roots


{-| Returns the module name of a root.
-}
getRootName : Root -> ModuleName.Raw
getRootName root =
    case root of
        Inside name ->
            name

        Outside name _ _ _ ->
            name



-- ====== CRAWL ======


{-| The crawl's shared table: for each module a crawler has taken on, the MVar
its status will arrive in.

A crawler takes the table's MVar, forks a crawl for each import not yet in it,
and puts the table back with those imports added, so two crawlers do not both
fork a crawl for one import. `crawlRoot` adds an inside root without that check.

-}
type alias StatusDict =
    Dict ModuleName.Raw (MVar Status)


{-| What the crawl found out about one module.

`SCached` is a module whose file has the contents its details entry records, by
their hash, and which needs no documentation. It carries that entry.

`SChanged` is a module that cannot be reused, because its details entry is
missing or does not match its file, or because it needs documentation. It
carries a new details entry, the source text, the parsed module, and whether it
needs documentation. The entry's `interface` and `imports` are empty: the check
fills them in.

Both also carry the file's path and modification time in this build, which the
entry does not have. They are for error messages.

`SBadImport` is a module that cannot be found, or that is ambiguous: two
source directories have it, a source directory has it and a direct dependency
exposes it, or two direct dependencies expose it.

`SBadSyntax` is a module that does not parse, that has no header, or whose
header names a different module from the one its path names, or a kernel module
whose `.js` file does not parse. It carries the file's path, modification time
and text.

`SForeign` is a module that one direct dependency exposes, the one named.

`SKernel` is a kernel module whose `.js` file a source directory of a kernel
project has, with the file's code parsed into chunks.

-}
type Status
    = SCached FilePath File.Time Details.Local
    | SChanged FilePath File.Time Details.Local String Src.Module DocsNeed
    | SBadImport Import.Problem
    | SBadSyntax FilePath File.Time String Syntax.Error
    | SForeign Pkg.Name
    | SKernel (List Chunk.Chunk)


{-| Forks a crawler for each of `deps` that no crawler has yet taken on, waits
for the statuses of those it forked, and then returns `blockedValue`.
-}
crawlDeps : Env -> MVar StatusDict -> List ModuleName.Raw -> a -> Task Never a
crawlDeps env mvar deps blockedValue =
    Utils.takeMVar statusDictDecoder mvar
        |> Task.andThen (crawlNewDeps env mvar deps)
        |> Task.map (\_ -> blockedValue)


{-| Forks a crawler for each of `deps` not already in `statusDict`, puts the
enlarged dict back into `mvar`, and waits for the new crawls. The imports are
crawled without documentation.
-}
crawlNewDeps : Env -> MVar StatusDict -> List ModuleName.Raw -> StatusDict -> Task Never ()
crawlNewDeps env mvar deps statusDict =
    let
        crawlNew : ModuleName.Raw -> () -> Task Never (MVar Status)
        crawlNew name () =
            fork statusEncoder (crawlModule env mvar (DocsNeed False) name)

        depsDict : Dict ModuleName.Raw ()
        depsDict =
            Dict.fromList (List.map (\k -> ( k, () )) deps)

        newsDict : Dict ModuleName.Raw ()
        newsDict =
            Dict.diff depsDict statusDict
    in
    Utils.dictTraverseWithKey crawlNew newsDict
        |> Task.andThen (updateStatusDictAndWait mvar statusDict)


{-| Puts `statusDict` with `statuses` added back into `mvar` and waits until
each MVar in `statuses` has its status.
-}
updateStatusDictAndWait : MVar StatusDict -> StatusDict -> StatusDict -> Task Never ()
updateStatusDictAndWait mvar statusDict statuses =
    Utils.putMVar statusDictEncoder mvar (Dict.union statuses statusDict)
        |> Task.andThen (\_ -> Utils.dictMapM__ (Utils.readMVar statusDecoder) statuses)


{-| Crawls the module `name`: finds its file in the source directories, decides
its status, and crawls its imports. The time taken, including waiting for the
crawls it starts, is recorded under the crawl stage of `FEStats`.
-}
crawlModule : Env -> MVar StatusDict -> DocsNeed -> ModuleName.Raw -> Task Never Status
crawlModule ((Env envData) as env) mvar ((DocsNeed needsDocs) as docsNeed) name =
    let
        elmFileName : String
        elmFileName =
            ModuleName.toFilePath name ++ ".elm"
    in
    FEStats.withModuleStage envData.stats FEStats.Crawl name <|
        (findModulePaths envData.srcDirs elmFileName
            |> Task.andThen (crawlFoundPaths env mvar docsNeed name needsDocs envData.root envData.projectType envData.locals envData.foreigns)
        )


{-| Returns the paths of the source directories' files named `elmFileName` that
exist.
-}
findModulePaths : List AbsoluteSrcDir -> String -> Task Never (List FilePath)
findModulePaths srcDirs elmFileName =
    Utils.filterM File.exists (List.map (flip addRelative elmFileName) srcDirs)


{-| Returns the status of `name` given the files found for it. One file is left to
`crawlSinglePath`; two or more are an ambiguous import, with paths relative to
`root`; none means the module is looked for among foreign and kernel modules.
-}
crawlFoundPaths : Env -> MVar StatusDict -> DocsNeed -> ModuleName.Raw -> Bool -> FilePath -> Parse.ProjectType -> Dict ModuleName.Raw Details.Local -> Dict ModuleName.Raw Details.Foreign -> List FilePath -> Task Never Status
crawlFoundPaths env mvar docsNeed name needsDocs root projectType locals foreigns paths =
    case paths of
        [ path ] ->
            crawlSinglePath env mvar docsNeed name needsDocs locals foreigns path

        p1 :: p2 :: ps ->
            Import.AmbiguousLocal (Utils.fpMakeRelative root p1) (Utils.fpMakeRelative root p2) (List.map (Utils.fpMakeRelative root) ps) |> SBadImport |> Task.succeed

        [] ->
            let
                (Env envData) =
                    env
            in
            crawlNoLocalPath name projectType foreigns envData.srcDirs


{-| Returns the status of a module whose file is at `path`. When a direct
dependency also exposes the name, the import is ambiguous; otherwise
`crawlSource` decides, given the file's bytes and their hash. The file's
modification time is read for the messages about it.
-}
crawlSinglePath : Env -> MVar StatusDict -> DocsNeed -> ModuleName.Raw -> Bool -> Dict ModuleName.Raw Details.Local -> Dict ModuleName.Raw Details.Foreign -> FilePath -> Task Never Status
crawlSinglePath ((Env envData) as env) mvar docsNeed name needsDocs locals foreigns path =
    case Dict.get name foreigns of
        Just (Details.Foreign dep deps) ->
            Import.Ambiguous (Utils.fpMakeRelative envData.root path) [] dep deps |> SBadImport |> Task.succeed

        Nothing ->
            File.readHashed path
                |> Task.andThen
                    (\( sourceHash, bytes ) ->
                        File.getTime path
                            |> Task.andThen (\time -> crawlSource env mvar docsNeed name needsDocs locals path time sourceHash bytes)
                    )


{-| Returns `SCached`, after crawling the recorded imports, when the module's
details entry has `sourceHash`, the hash of `bytes`, and no documentation is
needed; otherwise parses `bytes`, the contents of the file (see `crawlFile`).
-}
crawlSource : Env -> MVar StatusDict -> DocsNeed -> ModuleName.Raw -> Bool -> Dict ModuleName.Raw Details.Local -> FilePath -> File.Time -> String -> Bytes -> Task Never Status
crawlSource env mvar docsNeed name needsDocs locals path time sourceHash bytes =
    case Dict.get name locals of
        Nothing ->
            crawlFile env mvar docsNeed name path time sourceHash bytes

        Just ((Details.Local localData) as local) ->
            if localData.source /= sourceHash || needsDocs then
                crawlFile env mvar docsNeed name path time sourceHash bytes

            else
                crawlDeps env mvar localData.deps (SCached path time local)


{-| Returns the status of a module that no source directory has: `SForeign`
when exactly one direct dependency exposes it, an ambiguous import when several
do, and, for a kernel module name in a kernel project, whatever
`checkKernelExistsInDirs` finds. Anything else is not found.
-}
crawlNoLocalPath : ModuleName.Raw -> Parse.ProjectType -> Dict ModuleName.Raw Details.Foreign -> List AbsoluteSrcDir -> Task Never Status
crawlNoLocalPath name projectType foreigns srcDirs =
    case Dict.get name foreigns of
        Just (Details.Foreign dep deps) ->
            case deps of
                [] ->
                    SForeign dep |> Task.succeed

                d :: ds ->
                    Import.AmbiguousForeign dep d ds |> SBadImport |> Task.succeed

        Nothing ->
            if Name.isKernel name && Parse.isKernel projectType then
                let
                    pkg =
                        projectTypeToPkg projectType

                    foreignHomes : Dict ModuleName.Raw Pkg.Name
                    foreignHomes =
                        Dict.map (\_ (Details.Foreign home _) -> home) foreigns
                in
                checkKernelExistsInDirs name pkg foreignHomes srcDirs

            else
                SBadImport Import.NotFound |> Task.succeed


{-| Looks for the kernel module's `.js` file in `srcDirs` and parses the first one
found. Returns `SKernel` with the parsed code, `SBadSyntax` with the file's
problem when it does not parse, and a not-found import when no source directory
has the file.

A kernel module has no details entry, so its file is read again in each build
that reaches it, and the modules it imports are not crawled.

-}
checkKernelExistsInDirs : ModuleName.Raw -> Pkg.Name -> Dict ModuleName.Raw Pkg.Name -> List AbsoluteSrcDir -> Task Never Status
checkKernelExistsInDirs name pkg foreignHomes srcDirs =
    case srcDirs of
        [] ->
            SBadImport Import.NotFound |> Task.succeed

        (AbsoluteSrcDir dir) :: rest ->
            let
                jsPath =
                    dir ++ "/" ++ ModuleName.toFilePath name ++ ".js"
            in
            File.exists jsPath
                |> Task.andThen
                    (\exists ->
                        if exists then
                            File.readUtf8 jsPath
                                |> Task.andThen
                                    (\bytes ->
                                        case Kernel.fromByteString pkg foreignHomes bytes of
                                            Ok (Chunk.Content _ chunks) ->
                                                Task.succeed (SKernel chunks)

                                            Err problem ->
                                                File.getTime jsPath
                                                    |> Task.map (\time -> SBadSyntax jsPath time bytes (Syntax.BadKernel problem))
                                    )

                        else
                            checkKernelExistsInDirs name pkg foreignHomes rest
                    )


{-| Parses `bytes`, the contents of the module file at `path`. Returns `SChanged`,
with a new details entry that has their hash `sourceHash` and whose `interface`
and `imports` are empty, after crawling the module's imports. Returns `SBadSyntax`
when the file does not parse, has no header, or names a module other than
`expectedName`.
-}
crawlFile : Env -> MVar StatusDict -> DocsNeed -> ModuleName.Raw -> FilePath -> File.Time -> String -> Bytes -> Task Never Status
crawlFile ((Env envData) as env) mvar docsNeed expectedName path time sourceHash bytes =
    let
        source : String
        source =
            Utf8.decode bytes
    in
    case Parse.fromByteString envData.projectType source of
        Err err ->
            SBadSyntax path time source err |> Task.succeed

        Ok ((Src.Module srcData) as modul) ->
            case srcData.name of
                Nothing ->
                    SBadSyntax path time source (Syntax.ModuleNameUnspecified expectedName) |> Task.succeed

                Just ((A.At _ actualName) as name) ->
                    if expectedName == actualName then
                        let
                            deps : List Name.Name
                            deps =
                                List.map Src.getImportName srcData.imports

                            local : Details.Local
                            local =
                                Details.Local
                                    { source = sourceHash
                                    , deps = deps
                                    , hasMain = List.any isMain srcData.values
                                    , interface = ""
                                    , artifact = ""
                                    , imports = Dict.empty
                                    }
                        in
                        crawlDeps env mvar deps (SChanged path time local source modul docsNeed)

                    else
                        SBadSyntax path time source (Syntax.ModuleNameMismatch expectedName name) |> Task.succeed


{-| Tells whether a top-level value is named `main`.
-}
isMain : A.Located Src.Value -> Bool
isMain (A.At _ (Src.Value v)) =
    let
        ( _, A.At _ name ) =
            v.name
    in
    name == Name.main_



-- ====== CHECK MODULE ======


{-| For each crawled module, the MVar its check result will arrive in. The
module checks read this dict from an MVar that is filled only after all of them
have been forked.
-}
type alias ResultDict =
    Dict ModuleName.Raw (MVar BResult)


{-| The outcome of checking one module.

`RNew` and `RSame` are modules compiled in this build. Each carries the new
details entry, the interface, the erased graph, the typed graph and type
environment together (`Nothing` on an untyped build), and the documentation
(`Nothing` unless it was needed). The entry has the hashes of the module's
interface and of those it was compiled against. `RNew` means the interface
differs from the `.eci` file on disk, or none could be read; `RSame` means it is
the same.

`RCached` is a module reused from disk. It carries the module's details entry,
whether that is a new one, and the MVar its interface is read through. It is new
when the interface of an import has another hash and the part it asks for has not:
with the hash of now in the entry, the next build need not read that interface.

`RNotFound` is a module that cannot be found or is ambiguous.

`RProblem` is a module with errors.

`RBlocked` is a module that was not compiled because of its imports: one has
errors or is blocked itself, or a cached interface could not be read. An import
that cannot be found, or is ambiguous, does not block a module but gives it an
error.

`RForeign` is a module a direct dependency exposes, with its interface.

`RKernelLocal` is a kernel module of the project's own source directories, with
its parsed code.

-}
type BResult
    = RNew Details.Local I.Interface Opt.LocalGraph (Maybe TypedModule) (Maybe Docs.Module)
    | RSame Details.Local I.Interface Opt.LocalGraph (Maybe TypedModule) (Maybe Docs.Module)
    | RCached Details.Local Bool (MVar CachedInterface)
    | RNotFound Import.Problem
    | RProblem ModuleError.Module
    | RBlocked
    | RForeign I.Interface
    | RKernelLocal (List Chunk.Chunk)


{-| The interface of a cached module, as far as the checks have needed it.

`Unneeded` means no check has read its `.eci` file. It carries the hash that the
module's entry records of it. `Loaded` carries the interface read from it.
`Corrupted` means the file was missing, had another hash or could not be decoded,
and a module that is to be compiled against it is blocked.

The MVar holding it is created full, and the checks of the importing modules take
it and put it back, so together they read the file at most once.

-}
type CachedInterface
    = Unneeded String
    | Loaded I.Interface
    | Corrupted


{-| Returns the result for one crawled module from its crawl status, waiting
for its imports' results where they matter. The time taken is recorded under
the check stage of `FEStats`.

A foreign module whose interface is private crashes the compiler.

-}
checkModule : Env -> Dependencies -> MVar ResultDict -> ModuleName.Raw -> Status -> Task Never BResult
checkModule ((Env envData) as env) foreigns resultsMVar name status =
    FEStats.withModuleStage envData.stats FEStats.Check name <|
        case status of
            SCached path time (Details.Local localData) ->
                checkCachedModule env envData.root envData.projectType resultsMVar name path time localData

            SChanged path time ((Details.Local localData) as local) source ((Src.Module srcData) as modul) docsNeed ->
                checkChangedModule env envData.root resultsMVar name path time localData.deps local source srcData.imports modul docsNeed

            SBadImport importProblem ->
                Task.succeed (RNotFound importProblem)

            SBadSyntax path time source err ->
                Error.BadSyntax err |> ModuleError.Module name path time source |> RProblem |> Task.succeed

            SForeign home ->
                case Utils.find ModuleName.toComparableCanonical (ModuleName.Canonical home name) foreigns of
                    I.Public iface ->
                        Task.succeed (RForeign iface)

                    I.Private _ _ _ ->
                        ("mistakenly seeing private interface for " ++ Pkg.toChars home ++ " " ++ name) |> crash

            SKernel chunks ->
                Task.succeed (RKernelLocal chunks)


{-| Returns the result for a module the crawl found unchanged, once its imports
have theirs (see `handleCachedDepsStatus`).
-}
checkCachedModule :
    Env
    -> FilePath
    -> Parse.ProjectType
    -> MVar ResultDict
    -> ModuleName.Raw
    -> FilePath
    -> File.Time
    -> Details.LocalData
    -> Task Never BResult
checkCachedModule ((Env envData) as env) root projectType resultsMVar name path time entry =
    Utils.readMVar resultDictDecoder resultsMVar
        |> Task.andThen
            (\resultDict ->
                checkDeps root envData.maybeBuildDir resultDict entry.deps (Just entry.imports)
                    |> Task.andThen (handleCachedDepsStatus env resultDict root projectType name path time entry)
            )


{-| Decides the result of a module the crawl found unchanged from its imports'
`DepsStatus`.

When every import still has the interface it was compiled against, or the part of
it that the module asks for, the module is reused if the artifact this build reads
is on disk, `.ecot` on a typed build and `.eco` on an untyped one. If that is
missing, the module is compiled again, or blocked when an import's interface cannot
be read. When something it asks an import for has changed, the module is compiled
again.
`DepsBlock` blocks it. An import that cannot be found is reported against the
module, whose source is read and parsed to locate the import line.

-}
handleCachedDepsStatus :
    Env
    -> ResultDict
    -> FilePath
    -> Parse.ProjectType
    -> ModuleName.Raw
    -> FilePath
    -> File.Time
    -> Details.LocalData
    -> DepsStatus
    -> Task Never BResult
handleCachedDepsStatus ((Env envData) as env) resultDict root projectType name path time entry depsStatus =
    case depsStatus of
        DepsSame hashes refreshed same cached ->
            let
                artifactPath : FilePath
                artifactPath =
                    if envData.needsTypedOpt then
                        Stuff.ecotWithBuildDir root envData.maybeBuildDir name

                    else
                        Stuff.ecoWithBuildDir root envData.maybeBuildDir name
            in
            File.exists artifactPath
                |> Task.andThen (handleCachedWithArtifactCheck env root projectType name path time entry hashes refreshed same cached)

        DepsChange hashes ifaces ->
            File.readHashed (Utils.fpCombine root path)
                |> Task.andThen (recompileCachedModule env projectType name path time entry.source entry.deps hashes ifaces)

        DepsBlock ->
            Task.succeed RBlocked

        DepsNotFound problems ->
            File.readUtf8 (Utils.fpCombine root path)
                |> Task.map
                    (\source ->
                        case Parse.fromByteString projectType source of
                            Ok (Src.Module srcData) ->
                                Error.BadImports (toImportErrors env resultDict srcData.imports problems) |> ModuleError.Module name path time source |> RProblem

                            Err err ->
                                Error.BadSyntax err |> ModuleError.Module name path time source |> RProblem
                    )


{-| Returns `RCached` when `artifactExists`, with the interface MVar created
full, holding `Unneeded`: `loadInterface` takes that MVar and puts it back, and
would wait forever on an empty one. It carries a new details entry with the imports
`refreshed`, if there are any. Otherwise loads the imports' interfaces and
compiles the module again, or blocks it when one cannot be read.
-}
handleCachedWithArtifactCheck :
    Env
    -> FilePath
    -> Parse.ProjectType
    -> ModuleName.Raw
    -> FilePath
    -> File.Time
    -> Details.LocalData
    -> Dict ModuleName.Raw Details.Imported
    -> Maybe (Dict ModuleName.Raw Details.Imported)
    -> List Dep
    -> List CDep
    -> Bool
    -> Task Never BResult
handleCachedWithArtifactCheck ((Env envData) as env) root projectType name path time entry hashes refreshed same cached artifactExists =
    if artifactExists then
        Utils.newMVar cachedInterfaceEncoder (Unneeded entry.interface)
            |> Task.map
                (\mvar ->
                    case refreshed of
                        Just imports ->
                            RCached (Details.Local { entry | imports = imports }) True mvar

                        Nothing ->
                            RCached (Details.Local entry) False mvar
                )

    else
        loadInterfaces root envData.maybeBuildDir same cached
            |> Task.andThen (recompileIfInterfacesLoaded env root projectType name path time entry.source entry.deps hashes)


{-| Compiles a module the crawl found unchanged again, from its file, when its
imports' interfaces were loaded, and blocks it otherwise.
-}
recompileIfInterfacesLoaded :
    Env
    -> FilePath
    -> Parse.ProjectType
    -> ModuleName.Raw
    -> FilePath
    -> File.Time
    -> String
    -> List ModuleName.Raw
    -> Dict ModuleName.Raw Details.Imported
    -> Maybe (Dict ModuleName.Raw I.Interface)
    -> Task Never BResult
recompileIfInterfacesLoaded env root projectType name path time crawledHash deps hashes maybeIfaces =
    case maybeIfaces of
        Nothing ->
            Task.succeed RBlocked

        Just ifaces ->
            File.readHashed (Utils.fpCombine root path)
                |> Task.andThen (recompileCachedModule env projectType name path time crawledHash deps hashes ifaces)


{-| Compiles the bytes of a module's file, without documentation, for a module the
crawl found unchanged. `crawledHash` is the hash of the file that the crawl read,
and `sourceHash` that of the bytes read now. `hashes` are those of the interfaces
in `ifaces` that are the project's own.

When the two hashes differ, the file was edited during the build, and the new entry
records no hash, so that the next build parses the file again. `sourceHash` would
be wrong beside `deps`, which are the imports the crawl followed, and `crawledHash`
beside the artifact, which is made from the bytes read now.

-}
recompileCachedModule :
    Env
    -> Parse.ProjectType
    -> ModuleName.Raw
    -> FilePath
    -> File.Time
    -> String
    -> List ModuleName.Raw
    -> Dict ModuleName.Raw Details.Imported
    -> Dict ModuleName.Raw I.Interface
    -> ( String, Bytes )
    -> Task Never BResult
recompileCachedModule env projectType name path time crawledHash deps hashes ifaces ( sourceHash, bytes ) =
    let
        source : String
        source =
            Utf8.decode bytes
    in
    case Parse.fromByteString projectType source of
        Err err ->
            Error.BadSyntax err |> ModuleError.Module name path time source |> RProblem |> Task.succeed

        Ok ((Src.Module srcData) as modul) ->
            let
                local =
                    Details.Local
                        { source =
                            if sourceHash == crawledHash then
                                sourceHash

                            else
                                ""
                        , deps = deps
                        , hasMain = List.any isMain srcData.values
                        , interface = ""
                        , artifact = ""
                        , imports = hashes
                        }
            in
            compile env (DocsNeed False) path time local source ifaces modul


{-| Returns the result for a module the crawl found changed: waits for its
imports' results and compiles it unless they prevent it.
-}
checkChangedModule :
    Env
    -> FilePath
    -> MVar ResultDict
    -> ModuleName.Raw
    -> FilePath
    -> File.Time
    -> List ModuleName.Raw
    -> Details.Local
    -> String
    -> List Src.Import
    -> Src.Module
    -> DocsNeed
    -> Task Never BResult
checkChangedModule ((Env envData) as env) root resultsMVar name path time deps local source imports modul docsNeed =
    Utils.readMVar resultDictDecoder resultsMVar
        |> Task.andThen (\resultDict -> checkDeps root envData.maybeBuildDir resultDict deps Nothing |> Task.map (\status -> ( resultDict, status )))
        |> Task.andThen (\( resultDict, depsStatus ) -> handleChangedDepsStatus env resultDict root name path time local source imports modul docsNeed depsStatus)


{-| Compiles a changed module against its imports' interfaces, reading the
cached ones when no import changed. `DepsBlock` blocks it, and an import that
cannot be found is reported against its source.
-}
handleChangedDepsStatus :
    Env
    -> ResultDict
    -> FilePath
    -> ModuleName.Raw
    -> FilePath
    -> File.Time
    -> Details.Local
    -> String
    -> List Src.Import
    -> Src.Module
    -> DocsNeed
    -> DepsStatus
    -> Task Never BResult
handleChangedDepsStatus ((Env envData) as env) resultDict root name path time local source imports modul docsNeed depsStatus =
    case depsStatus of
        DepsSame hashes _ same cached ->
            loadInterfaces root envData.maybeBuildDir same cached
                |> Task.andThen (compileIfInterfacesLoaded env path time (withImports hashes local) source modul docsNeed)

        DepsChange hashes ifaces ->
            compileChanged env docsNeed path time (withImports hashes local) source ifaces modul

        DepsBlock ->
            Task.succeed RBlocked

        DepsNotFound problems ->
            makeImportError env resultDict name path time source imports problems


{-| Records in a new details entry the hashes of the interfaces the module is to
be compiled against. `compileAgainstAsked` adds the asked parts.
-}
withImports : Dict ModuleName.Raw Details.Imported -> Details.Local -> Details.Local
withImports hashes (Details.Local localData) =
    Details.Local { localData | imports = hashes }


{-| Compiles the module when its imports' interfaces were loaded, and blocks it
otherwise.
-}
compileIfInterfacesLoaded :
    Env
    -> FilePath
    -> File.Time
    -> Details.Local
    -> String
    -> Src.Module
    -> DocsNeed
    -> Maybe (Dict ModuleName.Raw I.Interface)
    -> Task Never BResult
compileIfInterfacesLoaded env path time local source modul docsNeed maybeIfaces =
    case maybeIfaces of
        Nothing ->
            Task.succeed RBlocked

        Just ifaces ->
            compileChanged env docsNeed path time local source ifaces modul


{-| Returns an `RProblem` reporting each import in `problems`, located at its
import line in `source`.
-}
makeImportError :
    Env
    -> ResultDict
    -> ModuleName.Raw
    -> FilePath
    -> File.Time
    -> String
    -> List Src.Import
    -> NE.Nonempty ( ModuleName.Raw, Import.Problem )
    -> Task Never BResult
makeImportError env resultDict name path time source imports problems =
    Error.BadImports (toImportErrors env resultDict imports problems) |> ModuleError.Module name path time source |> RProblem |> Task.succeed



-- ====== CHECK DEPS ======


{-| What the results of a module's imports say about it, compared with what its
entry records of them.

`DepsNotFound` lists the imports that cannot be found or are ambiguous, in
import order. It wins over everything else.

`DepsBlock` means an import has errors or is blocked, or a cached import's
interface was needed and could not be read.

`DepsSame` means that every import offers what the module's entry records
(`compareImports`) or, for a module that is compiled in any case, that no import
was compiled with a new interface in this build. It carries the interfaces already
in memory and the MVars of the cached ones, which are read only if the module is
compiled after all. Before them it has the imports for a new entry of a module that
is reused, or `Nothing` when the entry it has will do.

`DepsChange` is the remaining case, and carries every import's interface.

Both also carry the hash of the interface that each import from the project has
now, without an asked part, for the details entry of the module if it is compiled.
An `RKernelLocal` or `RForeign` import is not there, and never makes a change. That
is also how `compileAgainstAsked` tells the project's interfaces from those of
packages.

-}
type DepsStatus
    = DepsChange (Dict ModuleName.Raw Details.Imported) (Dict ModuleName.Raw I.Interface)
    | DepsSame (Dict ModuleName.Raw Details.Imported) (Maybe (Dict ModuleName.Raw Details.Imported)) (List Dep) (List CDep)
    | DepsBlock
    | DepsNotFound (NE.Nonempty ( ModuleName.Raw, Import.Problem ))


{-| Waits for the result of each of `deps` and returns their `DepsStatus`
against `recorded`, the `imports` of the module's details entry. `Nothing` is for
a module that is compiled whatever the answer.
-}
checkDeps : FilePath -> Maybe String -> ResultDict -> List ModuleName.Raw -> Maybe (Dict ModuleName.Raw Details.Imported) -> Task Never DepsStatus
checkDeps root maybeBuildDir results deps recorded =
    checkDepsHelp root maybeBuildDir results deps [] [] [] [] False Dict.empty recorded


{-| An imported module with its interface in memory.
-}
type alias Dep =
    ( ModuleName.Raw, I.Interface )


{-| A cached imported module, with the MVar its interface is read through.
-}
type alias CDep =
    ( ModuleName.Raw, MVar CachedInterface )


{-| Sorts each import's result into the interfaces of imports compiled with a
new interface (`new`), the other interfaces in memory (`same`), the cached
ones, and the import problems, noting whether any import blocks the module and
the hash of each project import's interface, then decides the `DepsStatus`.
-}
checkDepsHelp :
    FilePath
    -> Maybe String
    -> ResultDict
    -> List ModuleName.Raw
    -> List Dep
    -> List Dep
    -> List CDep
    -> List ( ModuleName.Raw, Import.Problem )
    -> Bool
    -> Dict ModuleName.Raw String
    -> Maybe (Dict ModuleName.Raw Details.Imported)
    -> Task Never DepsStatus
checkDepsHelp root maybeBuildDir results deps new same cached importProblems isBlocked hashes recorded =
    case deps of
        dep :: otherDeps ->
            Utils.readMVar bResultDecoder (Utils.dictFind dep results)
                |> Task.andThen
                    (\result ->
                        case result of
                            RNew (Details.Local localData) iface _ _ _ ->
                                checkDepsHelp root maybeBuildDir results otherDeps (( dep, iface ) :: new) same cached importProblems isBlocked (Dict.insert dep localData.interface hashes) recorded

                            RSame (Details.Local localData) iface _ _ _ ->
                                checkDepsHelp root maybeBuildDir results otherDeps new (( dep, iface ) :: same) cached importProblems isBlocked (Dict.insert dep localData.interface hashes) recorded

                            RCached (Details.Local localData) _ mvar ->
                                checkDepsHelp root maybeBuildDir results otherDeps new same (( dep, mvar ) :: cached) importProblems isBlocked (Dict.insert dep localData.interface hashes) recorded

                            RNotFound prob ->
                                checkDepsHelp root maybeBuildDir results otherDeps new same cached (( dep, prob ) :: importProblems) True hashes recorded

                            RProblem _ ->
                                checkDepsHelp root maybeBuildDir results otherDeps new same cached importProblems True hashes recorded

                            RBlocked ->
                                checkDepsHelp root maybeBuildDir results otherDeps new same cached importProblems True hashes recorded

                            RForeign iface ->
                                checkDepsHelp root maybeBuildDir results otherDeps new (( dep, iface ) :: same) cached importProblems isBlocked hashes recorded

                            RKernelLocal _ ->
                                checkDepsHelp root maybeBuildDir results otherDeps new same cached importProblems isBlocked hashes recorded
                    )

        [] ->
            case List.reverse importProblems of
                p :: ps ->
                    DepsNotFound (NE.Nonempty p ps) |> Task.succeed

                [] ->
                    if isBlocked then
                        DepsBlock |> Task.succeed

                    else
                        let
                            loaded : List Dep
                            loaded =
                                new ++ same

                            current : Dict ModuleName.Raw Details.Imported
                            current =
                                Dict.map (\_ interface -> { interface = interface, part = Nothing }) hashes
                        in
                        (case recorded of
                            Just imports ->
                                compareImports root maybeBuildDir (Dict.fromList loaded) (Dict.fromList cached) imports hashes

                            Nothing ->
                                Task.succeed
                                    (if List.isEmpty new then
                                        ImportsSame Nothing

                                     else
                                        ImportsChanged
                                    )
                        )
                            |> Task.andThen
                                (\comparison ->
                                    case comparison of
                                        ImportsSame refreshed ->
                                            DepsSame current refreshed loaded cached |> Task.succeed

                                        ImportsChanged ->
                                            loadInterfaces root maybeBuildDir loaded cached
                                                |> Task.map (Maybe.map (DepsChange current) >> Maybe.withDefault DepsBlock)

                                        ImportsUnreadable ->
                                            DepsBlock |> Task.succeed
                                )



-- ====== COMPARE IMPORTS ======


{-| Whether a module's imports still offer what it was compiled against.

`ImportsSame` carries the imports for a new entry when an interface has another hash
and the same asked part, and `Nothing` when all the recorded hashes are those of now.

`ImportsUnreadable` means that an interface had to be looked into and could not be
read. That is never taken for "no change".

-}
type ImportsComparison
    = ImportsSame (Maybe (Dict ModuleName.Raw Details.Imported))
    | ImportsChanged
    | ImportsUnreadable


{-| Compares `recorded`, the imports of a module's details entry, with `hashes`, the
hash that the interface of each import from the project has now. `loaded` and `cached`
are where those interfaces are.

They must be the same modules. An import whose hash is the recorded one is unchanged,
and nearly every import is decided by that. Otherwise its interface is read, once in
a build however many modules import it, and the import is unchanged if the part the
module asks for has the recorded hash. Without a recorded part it has changed.

-}
compareImports :
    FilePath
    -> Maybe String
    -> Dict ModuleName.Raw I.Interface
    -> Dict ModuleName.Raw (MVar CachedInterface)
    -> Dict ModuleName.Raw Details.Imported
    -> Dict ModuleName.Raw String
    -> Task Never ImportsComparison
compareImports root maybeBuildDir loaded cached recorded hashes =
    let
        interfaceOf : ModuleName.Raw -> Task Never (Maybe I.Interface)
        interfaceOf name =
            case ( Dict.get name loaded, Dict.get name cached ) of
                ( Just iface, _ ) ->
                    Task.succeed (Just iface)

                ( Nothing, Just mvar ) ->
                    loadInterface root maybeBuildDir ( name, mvar ) |> Task.map (Maybe.map Tuple.second)

                ( Nothing, Nothing ) ->
                    Task.succeed Nothing

        compareEach : Dict ModuleName.Raw Details.Imported -> Bool -> List ( ( ModuleName.Raw, Details.Imported ), String ) -> Task Never ImportsComparison
        compareEach refreshed isRefreshed remaining =
            case remaining of
                [] ->
                    Task.succeed
                        (ImportsSame
                            (if isRefreshed then
                                Just refreshed

                             else
                                Nothing
                            )
                        )

                ( ( name, imported ), hash ) :: rest ->
                    if imported.interface == hash then
                        compareEach refreshed isRefreshed rest

                    else
                        case imported.part of
                            Nothing ->
                                Task.succeed ImportsChanged

                            Just part ->
                                interfaceOf name
                                    |> Task.andThen
                                        (\maybeIface ->
                                            case maybeIface of
                                                Nothing ->
                                                    Task.succeed ImportsUnreadable

                                                Just iface ->
                                                    if hashInterface (I.askedPart part.asked iface) == part.hash then
                                                        compareEach (Dict.insert name { imported | interface = hash } refreshed) True rest

                                                    else
                                                        Task.succeed ImportsChanged
                                        )
    in
    if Dict.keys recorded == Dict.keys hashes then
        compareEach recorded False (List.map2 Tuple.pair (Dict.toList recorded) (Dict.values hashes))

    else
        Task.succeed ImportsChanged


{-| Returns the hash of an interface, which is that of the `.eci` file it would be
written to. It is taken of whole interfaces and of the parts that `I.askedPart` gives.
-}
hashInterface : I.Interface -> String
hashInterface iface =
    Eco.Hash.bytes128 (Bytes.Encode.encode (I.interfaceEncoder iface))



-- ====== TO IMPORT ERROR ======


{-| Turns import problems into import errors located at their import lines.
Each error carries, for the report's suggestions, the names this module does not
import among the foreign modules, the modules with a details entry, and the names
in `results`, which can include names that were not found.
-}
toImportErrors : Env -> ResultDict -> List Src.Import -> NE.Nonempty ( ModuleName.Raw, Import.Problem ) -> NE.Nonempty Import.Error
toImportErrors (Env envData) results imports problems =
    let
        knownModules : EverySet.EverySet String ModuleName.Raw
        knownModules =
            EverySet.fromList identity
                (List.concat
                    [ Dict.keys envData.foreigns
                    , Dict.keys envData.locals
                    , Dict.keys results
                    ]
                )

        unimportedModules : EverySet.EverySet String ModuleName.Raw
        unimportedModules =
            EverySet.diff knownModules (EverySet.fromList identity (List.map Src.getImportName imports))

        regionDict : Dict Name.Name A.Region
        regionDict =
            Dict.fromList (List.map (\(Src.Import ( _, A.At region name ) _ _) -> ( name, region )) imports)

        toError : ( Name.Name, Import.Problem ) -> Import.Error
        toError ( name, problem ) =
            Import.Error
                { region = Utils.dictFind name regionDict
                , name = name
                , unimportedModules = unimportedModules
                , problem = problem
                }
    in
    NE.map toError problems



-- ====== LOAD CACHED INTERFACES ======


{-| Returns every interface in `same` and `cached`, reading the cached ones in
parallel, or `Nothing` when any cached interface cannot be read.
-}
loadInterfaces : FilePath -> Maybe String -> List Dep -> List CDep -> Task Never (Maybe (Dict ModuleName.Raw I.Interface))
loadInterfaces root maybeBuildDir same cached =
    Utils.listTraverse (fork maybeDepEncoder << loadInterface root maybeBuildDir) cached
        |> Task.andThen
            (\loading ->
                Utils.listTraverse (Utils.readMVar maybeDepDecoder) loading
                    |> Task.map
                        (\maybeLoaded ->
                            case Utils.sequenceListMaybe maybeLoaded of
                                Nothing ->
                                    Nothing

                                Just loaded ->
                                    Dict.union (Dict.fromList loaded) (Dict.fromList same) |> Just
                        )
            )


{-| Returns a cached import's interface, reading its `.eci` file the first time
and leaving the outcome in its MVar for later readers. Gives `Nothing` when the
file is missing, has another hash than the import's entry records, or cannot be decoded.
-}
loadInterface : FilePath -> Maybe String -> CDep -> Task Never (Maybe Dep)
loadInterface root maybeBuildDir ( name, ciMvar ) =
    Utils.takeMVar cachedInterfaceDecoder ciMvar
        |> Task.andThen
            (\cachedInterface ->
                case cachedInterface of
                    Corrupted ->
                        Utils.putMVar cachedInterfaceEncoder ciMvar cachedInterface
                            |> Task.map (\_ -> Nothing)

                    Loaded iface ->
                        Utils.putMVar cachedInterfaceEncoder ciMvar cachedInterface
                            |> Task.map (\_ -> Just ( name, iface ))

                    Unneeded recorded ->
                        File.readRecorded recorded I.interfaceDecoder (Stuff.eciWithBuildDir root maybeBuildDir name)
                            |> Task.andThen
                                (\maybeIface ->
                                    case maybeIface of
                                        Nothing ->
                                            Utils.putMVar cachedInterfaceEncoder ciMvar Corrupted
                                                |> Task.map (\_ -> Nothing)

                                        Just iface ->
                                            Utils.putMVar cachedInterfaceEncoder ciMvar (Loaded iface)
                                                |> Task.map (\_ -> Just ( name, iface ))
                                )
            )



-- ====== CHECK PROJECT ======


{-| Takes the dependency interfaces out of `dmvar` and drops it. The midpoint
check is its only reader, once per build.
-}
takeAndDropDependencies : MVar (Maybe Dependencies) -> Task Never (Maybe Dependencies)
takeAndDropDependencies dmvar =
    Utils.takeMVar maybeDependenciesDecoder dmvar
        |> Task.andThen (\deps -> Utils.dropMVar dmvar |> Task.map (\_ -> deps))


{-| Checks the crawled modules for an import cycle, then returns the dependency
interfaces, or `BP_CannotLoadDependencies` when they could not be loaded. The
interfaces' MVar is dropped either way.
-}
checkMidpoint : MVar (Maybe Dependencies) -> Dict ModuleName.Raw Status -> Task Never (Result Exit.BuildProjectProblem Dependencies)
checkMidpoint dmvar statuses =
    case checkForCycles statuses of
        Nothing ->
            takeAndDropDependencies dmvar
                |> Task.map
                    (\maybeForeigns ->
                        case maybeForeigns of
                            Nothing ->
                                Err Exit.BP_CannotLoadDependencies

                            Just fs ->
                                Ok fs
                    )

        Just (NE.Nonempty name names) ->
            takeAndDropDependencies dmvar
                |> Task.map (\_ -> Err (Exit.BP_Cycle name names))


{-| Does what `checkMidpoint` does, and also checks for an outside root whose
module name is taken (see `checkUniqueRoots`) and for an inside root whose name a
direct dependency also exposes (see `checkAmbiguousRoots`) before taking the
interfaces.
-}
checkMidpointAndRoots : MVar (Maybe Dependencies) -> Dict ModuleName.Raw Status -> NE.Nonempty RootStatus -> Task Never (Result Exit.BuildProjectProblem Dependencies)
checkMidpointAndRoots dmvar statuses sroots =
    case checkForCycles statuses of
        Nothing ->
            case firstRootProblem statuses sroots of
                Nothing ->
                    takeAndDropDependencies dmvar
                        |> Task.map
                            (\maybeForeigns ->
                                case maybeForeigns of
                                    Nothing ->
                                        Err Exit.BP_CannotLoadDependencies

                                    Just fs ->
                                        Ok fs
                            )

                Just problem ->
                    takeAndDropDependencies dmvar
                        |> Task.map (\_ -> Err problem)

        Just (NE.Nonempty name names) ->
            takeAndDropDependencies dmvar
                |> Task.map (\_ -> Err (Exit.BP_Cycle name names))



-- ====== CHECK FOR CYCLES ======


{-| Returns one group of crawled modules that all import one another, directly or
not, if there is one. A module that imports itself is such a group.
-}
checkForCycles : Dict ModuleName.Raw Status -> Maybe (NE.Nonempty ModuleName.Raw)
checkForCycles modules =
    let
        graph : List Node
        graph =
            Dict.foldr addToGraph [] modules

        sccs : List (Graph.SCC ModuleName.Raw)
        sccs =
            Graph.stronglyConnComp graph
    in
    checkForCyclesHelp sccs


{-| Returns the members of the first cyclic component of `sccs`, if any.
-}
checkForCyclesHelp : List (Graph.SCC ModuleName.Raw) -> Maybe (NE.Nonempty ModuleName.Raw)
checkForCyclesHelp sccs =
    case sccs of
        [] ->
            Nothing

        scc :: otherSccs ->
            case scc of
                Graph.AcyclicSCC _ ->
                    checkForCyclesHelp otherSccs

                Graph.CyclicSCC m ms ->
                    Just (NE.Nonempty m ms)


{-| A module in the import graph: its name, as both the node and its key, and
the modules it imports.
-}
type alias Node =
    ( ModuleName.Raw, ModuleName.Raw, List ModuleName.Raw )


{-| Adds a crawled module to the import graph. Only cached and changed modules
have edges.
-}
addToGraph : ModuleName.Raw -> Status -> List Node -> List Node
addToGraph name status graph =
    let
        dependencies : List ModuleName.Raw
        dependencies =
            case status of
                SCached _ _ (Details.Local localData) ->
                    localData.deps

                SChanged _ _ (Details.Local localData) _ _ _ ->
                    localData.deps

                SBadImport _ ->
                    []

                SBadSyntax _ _ _ _ ->
                    []

                SForeign _ ->
                    []

                SKernel _ ->
                    []
    in
    ( name, name, dependencies ) :: graph



-- ====== CHECK UNIQUE ROOTS ======


{-| Looks for an outside root whose module name another outside root, or a
module the crawl found cached or changed, also has, and returns
`BP_RootNameDuplicate` for it.

The outside roots are grouped by name with `Utils.dictFromListWith`, in the
order given, so a clash between outside roots names the first two paths.

-}
checkUniqueRoots : Dict ModuleName.Raw Status -> NE.Nonempty RootStatus -> Maybe Exit.BuildProjectProblem
checkUniqueRoots insides sroots =
    let
        outsidesDict : Dict ModuleName.Raw (OneOrMore.OneOrMore FilePath)
        outsidesDict =
            Utils.dictFromListWith OneOrMore.more (List.filterMap rootStatusToNamePathPair (NE.toList sroots))
    in
    case Utils.dictTraverseWithKeyResult checkOutside outsidesDict of
        Err problem ->
            Just problem

        Ok outsides ->
            case Utils.dictSequenceResult (Utils.dictIntersectionWithKey checkInside outsides insides) |> Result.map (\_ -> ()) of
                Ok () ->
                    Nothing

                Err problem ->
                    Just problem


{-| Returns the problem `checkUniqueRoots` finds, or else the one
`checkAmbiguousRoots` finds.
-}
firstRootProblem : Dict ModuleName.Raw Status -> NE.Nonempty RootStatus -> Maybe Exit.BuildProjectProblem
firstRootProblem statuses sroots =
    case checkUniqueRoots statuses sroots of
        Just problem ->
            Just problem

        Nothing ->
            checkAmbiguousRoots statuses sroots


{-| Returns `BP_RootNameAmbiguous` for the first inside root whose module a
direct dependency also exposes. The crawl gives such a module an ambiguous
import status, which an importer would report; a root may have no importer, so
it is reported here.
-}
checkAmbiguousRoots : Dict ModuleName.Raw Status -> NE.Nonempty RootStatus -> Maybe Exit.BuildProjectProblem
checkAmbiguousRoots statuses sroots =
    List.filterMap
        (\sroot ->
            case sroot of
                SInside name ->
                    case Dict.get name statuses of
                        Just (SBadImport (Import.Ambiguous path _ pkg _)) ->
                            Just (Exit.BP_RootNameAmbiguous name path pkg)

                        _ ->
                            Nothing

                _ ->
                    Nothing
        )
        (NE.toList sroots)
        |> List.head


{-| Returns the module name and path of an outside root that parsed, and
`Nothing` for any other root.
-}
rootStatusToNamePathPair : RootStatus -> Maybe ( ModuleName.Raw, OneOrMore.OneOrMore FilePath )
rootStatusToNamePathPair sroot =
    case sroot of
        SInside _ ->
            Nothing

        SOutsideOk path _ _ _ modul ->
            Just ( Src.getName modul, OneOrMore.one path )

        SOutsideErr _ ->
            Nothing


{-| Returns the path of the outside root named `name`, or `BP_RootNameDuplicate`
with two of the paths when several outside roots have that name.
-}
checkOutside : ModuleName.Raw -> OneOrMore.OneOrMore FilePath -> Result Exit.BuildProjectProblem FilePath
checkOutside name paths =
    case OneOrMore.destruct NE.Nonempty paths of
        NE.Nonempty p [] ->
            Ok p

        NE.Nonempty p1 (p2 :: _) ->
            Err (Exit.BP_RootNameDuplicate name p1 p2)


{-| Fails with `BP_RootNameDuplicate` when the module `name`, which the outside
root at `p1` also defines, is one the crawl found cached or changed.
-}
checkInside : ModuleName.Raw -> FilePath -> Status -> Result Exit.BuildProjectProblem ()
checkInside name p1 status =
    case status of
        SCached p2 _ _ ->
            Err (Exit.BP_RootNameDuplicate name p1 p2)

        SChanged p2 _ _ _ _ _ ->
            Err (Exit.BP_RootNameDuplicate name p1 p2)

        SBadImport _ ->
            Ok ()

        SBadSyntax _ _ _ _ ->
            Ok ()

        SForeign _ ->
            Ok ()

        SKernel _ ->
            Ok ()



-- ====== COMPILE MODULE ======


{-| Compiles a module whose source changed, as `compile` does. When its typed artifact is the
old one with other source positions, that is noted beside it (`Builder.MovedModule`). An
edit that moves lines leaves the interface as it was, so only `RSame` is looked at. The
new artifact is compared as the bytes that were written for it.
-}
compileChanged : Env -> DocsNeed -> FilePath -> File.Time -> Details.Local -> String -> Dict ModuleName.Raw I.Interface -> Src.Module -> Task Never BResult
compileChanged ((Env envData) as env) docsNeed path time local source ifaces modul =
    case ( envData.cacheMode, envData.needsTypedOpt ) of
        ( WriteCaches, True ) ->
            Utils.readBytesIfPossible (Stuff.ecotWithBuildDir envData.root envData.maybeBuildDir (Src.getName modul))
                |> Task.andThen
                    (\before ->
                        compile env docsNeed path time local source ifaces modul
                            |> Task.andThen
                                (\result ->
                                    case ( before, result ) of
                                        ( Just old, RSame _ _ _ (Just typed) _ ) ->
                                            MovedModule.compiledAgain envData.root envData.maybeBuildDir (Src.getName modul) old (encodedTyped typed)
                                                |> Task.map (\_ -> result)

                                        _ ->
                                            Task.succeed result
                                )
                    )

        _ ->
            compile env docsNeed path time local source ifaces modul


{-| Returns the bytes that the `.ecot` file of a module compiled in this build has: those
that were made for the file, and, for a module of which the build wrote none, made here.
-}
encodedTyped : TypedModule -> Bytes
encodedTyped typed =
    case typed.encoded of
        Just bytes ->
            bytes

        Nothing ->
            Bytes.Encode.encode (TMod.typedModuleArtifactEncoder { typedGraph = typed.typedGraph, typeEnv = typed.typeEnv })


{-| Compiles a module from `source` against `ifaces` and returns `RNew`,
`RSame` or `RProblem`, writing its artifacts as the build's `CacheMode`
allows. The typed pipeline is used when the build needs it. The time taken is
recorded under the build stage of `FEStats`.
-}
compile : Env -> DocsNeed -> FilePath -> File.Time -> Details.Local -> String -> Dict ModuleName.Raw I.Interface -> Src.Module -> Task Never BResult
compile (Env envData) docsNeed path time (Details.Local localData) source ifaces modul =
    let
        pkg : Pkg.Name
        pkg =
            projectTypeToPkg envData.projectType

        modName : Name
        modName =
            Src.getName modul
    in
    FEStats.withModuleStage envData.stats FEStats.Build modName <|
        if envData.needsTypedOpt then
            compileWithTypedOpt envData.stats envData.key envData.root envData.maybeBuildDir envData.cacheMode pkg docsNeed path time localData.source localData.deps localData.hasMain localData.imports source ifaces modul

        else
            compileWithoutTypedOpt envData.stats envData.key envData.root envData.maybeBuildDir envData.cacheMode pkg docsNeed path time localData.source localData.deps localData.hasMain localData.imports source ifaces modul


{-| Compiles `modul` with `attempt`, giving it of each import from the project only
the part of the interface that the module asks for, and returns `imports` with those
parts recorded (CANON\_007). `imports` has the imports from the project. The
interfaces in `ifaces` that it does not have are of packages, and stay whole.

What is recorded is the hash of the very interface that the module was given, so
nothing can be used that a later build does not compare.

If that fails, the module is compiled against the whole interfaces, and that result
counts, so an error has all the names to suggest from. When the second attempt
succeeds, the module asked for something that `ImportUse.asked` did not find. The
case is counted, and no parts are recorded: the module is then reused only when the
whole interfaces are the same.

-}
compileAgainstAsked :
    FEStats.Handle
    -> (Dict ModuleName.Raw I.Interface -> Task Never (Result e a))
    -> Dict ModuleName.Raw Details.Imported
    -> Dict ModuleName.Raw I.Interface
    -> Src.Module
    -> Task Never ( Dict ModuleName.Raw Details.Imported, Result e a )
compileAgainstAsked stats attempt imports ifaces modul =
    let
        allAsked : Dict ModuleName.Raw I.Asked
        allAsked =
            ImportUse.asked modul

        askedOf : ModuleName.Raw -> I.Asked
        askedOf name =
            Maybe.withDefault I.nothingAsked (Dict.get name allAsked)

        given : Dict ModuleName.Raw I.Interface
        given =
            Dict.map
                (\name iface ->
                    if Dict.member name imports then
                        I.askedPart (askedOf name) iface

                    else
                        iface
                )
                ifaces

        withPart : ModuleName.Raw -> Details.Imported -> Details.Imported
        withPart name imported =
            { imported | part = Maybe.map (\iface -> { asked = askedOf name, hash = hashInterface iface }) (Dict.get name given) }
    in
    if Dict.isEmpty imports then
        attempt ifaces |> Task.map (Tuple.pair imports)

    else
        attempt given
            |> Task.andThen
                (\first ->
                    case first of
                        Ok _ ->
                            Task.succeed ( Dict.map withPart imports, first )

                        Err _ ->
                            attempt ifaces
                                |> Task.andThen
                                    (\second ->
                                        case second of
                                            Ok _ ->
                                                FEStats.countAskedFallback stats |> Task.map (\_ -> ( imports, second ))

                                            Err _ ->
                                                Task.succeed ( imports, second )
                                    )
                )


{-| Everything needed to write a compiled module's artifacts and build its
result. `source` is what the module's details entry is to record of its source
(`Details.LocalData`), `imports` holds what it was compiled against in each project import, and `main` tells whether the module defines `main`.
-}
type alias CompileResultContext =
    { key : Reporting.BKey
    , root : FilePath
    , maybeBuildDir : Maybe String
    , cacheMode : CacheMode
    , source : String
    , deps : List ModuleName.Raw
    , main : Bool
    , imports : Dict ModuleName.Raw Details.Imported
    , name : ModuleName.Raw
    , iface : I.Interface
    , objects : Opt.LocalGraph
    , typed : Maybe TMod.TypedModuleArtifact
    , docs : Maybe Docs.Module
    }


{-| Compiles a module through the erased pipeline and handles the outcome (see
`handleCompileResult`).
-}
compileWithoutTypedOpt :
    FEStats.Handle
    -> Reporting.BKey
    -> FilePath
    -> Maybe String
    -> CacheMode
    -> Pkg.Name
    -> DocsNeed
    -> FilePath
    -> File.Time
    -> String
    -> List ModuleName.Raw
    -> Bool
    -> Dict ModuleName.Raw Details.Imported
    -> String
    -> Dict ModuleName.Raw I.Interface
    -> Src.Module
    -> Task Never BResult
compileWithoutTypedOpt stats key root maybeBuildDir cacheMode pkg docsNeed path time sourceHash deps main imports source ifaces modul =
    compileAgainstAsked stats (\given -> Compile.compile pkg given modul) imports ifaces modul
        |> Task.andThen (\( compiledAgainst, result ) -> handleCompileResult key root maybeBuildDir cacheMode pkg docsNeed path time sourceHash deps main compiledAgainst source modul result)


{-| Turns the outcome of compiling a module into its result. Errors, and
documentation errors when documentation is needed, give `RProblem`; otherwise
the result is the one `writeObjectsAndFinalizeCompile` returns.
-}
handleCompileResult :
    Reporting.BKey
    -> FilePath
    -> Maybe String
    -> CacheMode
    -> Pkg.Name
    -> DocsNeed
    -> FilePath
    -> File.Time
    -> String
    -> List ModuleName.Raw
    -> Bool
    -> Dict ModuleName.Raw Details.Imported
    -> String
    -> Src.Module
    -> Result Error.Error Compile.Artifacts
    -> Task Never BResult
handleCompileResult key root maybeBuildDir cacheMode pkg docsNeed path time sourceHash deps main imports source modul result =
    case result of
        Err err ->
            ModuleError.Module (Src.getName modul) path time source err |> RProblem |> Task.succeed

        Ok (Compile.Artifacts canonical annotations objects) ->
            case makeDocs docsNeed canonical of
                Err err ->
                    ModuleError.Module (Src.getName modul) path time source (Error.BadDocs err) |> RProblem |> Task.succeed

                Ok docs ->
                    let
                        ctx =
                            { key = key
                            , root = root
                            , maybeBuildDir = maybeBuildDir
                            , cacheMode = cacheMode
                            , source = sourceHash
                            , deps = deps
                            , main = main
                            , imports = imports
                            , name = Src.getName modul
                            , iface = I.fromModule pkg canonical annotations
                            , objects = objects
                            , typed = Nothing
                            , docs = docs
                            }
                    in
                    writeObjectsAndFinalizeCompile ctx


{-| Writes a compiled module's artifacts, reports one module done, and returns
`RNew` when its interface differs from the `.eci` file on disk, or none could
be read, and `RSame` otherwise.

The interface is the one on disk exactly when the bytes that it is written as have
the hash of the bytes of that file (BUILD\_008). The old file is not decoded: its hash
is what the entries of the importers record and are compared with (BUILD\_001), so no
other sameness counts in a later build. A file with other bytes, a damaged one or one in
another encoding among them, is written again.

Nothing is written in `OneShot` mode, and otherwise the `.eci` file is written
only when the interface changed. It is written before the `.eco` or `.ecot`
file. The details entry in the result records the hashes of both, so a later build does
not rely on a file that a build interrupted between the two has left.

-}
writeObjectsAndFinalizeCompile : CompileResultContext -> Task Never BResult
writeObjectsAndFinalizeCompile ctx =
    let
        eciPath : FilePath
        eciPath =
            Stuff.eciWithBuildDir ctx.root ctx.maybeBuildDir ctx.name

        -- What the `.eci` file of the module is to hold, and the hash that the entry records.
        bytes : Bytes
        bytes =
            Bytes.Encode.encode (I.interfaceEncoder ctx.iface)

        hash : String
        hash =
            Eco.Hash.bytes128 bytes
    in
    Utils.readBytesIfPossible eciPath
        |> Task.andThen
            (\maybeOld ->
                if sameInterface maybeOld hash then
                    Task.succeed (\artifact -> buildRSame hash artifact ctx)

                else
                    writeInterface ctx.cacheMode eciPath bytes |> Task.map (\_ artifact -> buildRNew hash artifact ctx)
            )
        |> Task.andThen
            (\toResult ->
                writeObjects ctx
                    |> Task.andThen
                        (\artifact ->
                            Reporting.report ctx.key Reporting.BDone
                                |> Task.map (\_ -> toResult artifact)
                        )
            )


{-| Tells whether the `.eci` file of a module holds the interface whose bytes have the hash
`new`: `old` has the bytes of the file, if there is one that can be read. Hashes are
compared, since `==` on `Bytes` does not compare them on every host.
-}
sameInterface : Maybe Bytes -> String -> Bool
sameInterface old new =
    Maybe.map Eco.Hash.bytes128 old == Just new


{-| Writes the bytes of the module's interface to `eciPath`, unless the build is `OneShot`.
-}
writeInterface : CacheMode -> FilePath -> Bytes -> Task Never ()
writeInterface cacheMode eciPath bytes =
    case cacheMode of
        WriteCaches ->
            File.writeBinary Bytes.Encode.bytes eciPath bytes

        OneShot ->
            Task.succeed ()


{-| What `writeObjects` wrote: the hash of the bytes of the module's artifact, and those
bytes when the artifact is a typed one. A build that wrote nothing has the empty string,
which is no file's hash, and no bytes.
-}
type alias Written =
    { hash : String
    , encoded : Maybe Bytes
    }


{-| Writes the module's artifact on a build that writes caches, and returns the hash of its
bytes. That is the `.ecot` file, holding the typed graph and type environment, on a typed
build, one with typed objects, and the `.eco` file on an untyped one. A `OneShot` build
stores no entry and gets the empty string, which is no file's hash.

The typed artifact is encoded here and nowhere else in the build: the bytes that are
written go on with the module (`TypedModule.encoded`).

-}
writeObjects : CompileResultContext -> Task Never Written
writeObjects ctx =
    case ( ctx.cacheMode, ctx.typed ) of
        ( OneShot, _ ) ->
            Task.succeed { hash = "", encoded = Nothing }

        ( WriteCaches, Just artifact ) ->
            let
                bytes : Bytes
                bytes =
                    Bytes.Encode.encode (TMod.typedModuleArtifactEncoder artifact)
            in
            File.writeBinaryHashed Bytes.Encode.bytes (Stuff.ecotWithBuildDir ctx.root ctx.maybeBuildDir ctx.name) bytes
                |> Task.map (\hash -> { hash = hash, encoded = Just bytes })

        ( WriteCaches, Nothing ) ->
            File.writeBinaryHashed Opt.localGraphEncoder (Stuff.ecoWithBuildDir ctx.root ctx.maybeBuildDir ctx.name) ctx.objects
                |> Task.map (\hash -> { hash = hash, encoded = Nothing })


{-| Returns the typed graph and type environment of the module of `ctx`, if it has them,
with the bytes that were written for them.
-}
typedOf : Written -> CompileResultContext -> Maybe TypedModule
typedOf written ctx =
    Maybe.map (\artifact -> { typedGraph = artifact.typedGraph, typeEnv = artifact.typeEnv, encoded = written.encoded }) ctx.typed


{-| Returns `RSame` with a details entry that records `interface` as the hash of
the module's interface and that of `artifact` as the hash of its artifact.
-}
buildRSame : String -> Written -> CompileResultContext -> BResult
buildRSame interface artifact ctx =
    let
        local =
            Details.Local
                { source = ctx.source
                , deps = ctx.deps
                , hasMain = ctx.main
                , interface = interface
                , artifact = artifact.hash
                , imports = ctx.imports
                }
    in
    RSame local ctx.iface ctx.objects (typedOf artifact ctx) ctx.docs


{-| Returns `RNew` with a details entry that records `interface` as the hash of
the module's interface and that of `artifact` as the hash of its artifact.
-}
buildRNew : String -> Written -> CompileResultContext -> BResult
buildRNew interface artifact ctx =
    let
        local =
            Details.Local
                { source = ctx.source
                , deps = ctx.deps
                , hasMain = ctx.main
                , interface = interface
                , artifact = artifact.hash
                , imports = ctx.imports
                }
    in
    RNew local ctx.iface ctx.objects (typedOf artifact ctx) ctx.docs


{-| Compiles a module through the typed pipeline and handles the outcome (see
`handleTypedCompileResult`).
-}
compileWithTypedOpt :
    FEStats.Handle
    -> Reporting.BKey
    -> FilePath
    -> Maybe String
    -> CacheMode
    -> Pkg.Name
    -> DocsNeed
    -> FilePath
    -> File.Time
    -> String
    -> List ModuleName.Raw
    -> Bool
    -> Dict ModuleName.Raw Details.Imported
    -> String
    -> Dict ModuleName.Raw I.Interface
    -> Src.Module
    -> Task Never BResult
compileWithTypedOpt stats key root maybeBuildDir cacheMode pkg docsNeed path time sourceHash deps main imports source ifaces modul =
    compileAgainstAsked stats (\given -> Compile.compileTyped pkg given modul) imports ifaces modul
        |> Task.andThen (\( compiledAgainst, result ) -> handleTypedCompileResult key root maybeBuildDir cacheMode pkg docsNeed path time sourceHash deps main compiledAgainst source modul result)


{-| Does what `handleCompileResult` does for the outcome of a typed compile,
whose result also carries the typed graph and type environment.
-}
handleTypedCompileResult :
    Reporting.BKey
    -> FilePath
    -> Maybe String
    -> CacheMode
    -> Pkg.Name
    -> DocsNeed
    -> FilePath
    -> File.Time
    -> String
    -> List ModuleName.Raw
    -> Bool
    -> Dict ModuleName.Raw Details.Imported
    -> String
    -> Src.Module
    -> Result Error.Error Compile.TypedArtifacts
    -> Task Never BResult
handleTypedCompileResult key root maybeBuildDir cacheMode pkg docsNeed path time sourceHash deps main imports source modul result =
    case result of
        Err err ->
            ModuleError.Module (Src.getName modul) path time source err |> RProblem |> Task.succeed

        Ok (Compile.TypedArtifacts typedArtifacts) ->
            case makeDocs docsNeed typedArtifacts.canonical of
                Err err ->
                    ModuleError.Module (Src.getName modul) path time source (Error.BadDocs err) |> RProblem |> Task.succeed

                Ok docs ->
                    let
                        ctx =
                            { key = key
                            , root = root
                            , maybeBuildDir = maybeBuildDir
                            , cacheMode = cacheMode
                            , source = sourceHash
                            , deps = deps
                            , main = main
                            , imports = imports
                            , name = Src.getName modul
                            , iface = I.fromModule pkg typedArtifacts.canonical typedArtifacts.annotations
                            , objects = typedArtifacts.objects
                            , typed = Just { typedGraph = typedArtifacts.typedObjects, typeEnv = typedArtifacts.typeEnv }
                            , docs = docs
                            }
                    in
                    writeObjectsAndFinalizeCompile ctx


{-| Returns the package the project's modules belong to: the package's own name,
the kernel package of a kernel application, or `Pkg.dummyName` for any other
application.
-}
projectTypeToPkg : Parse.ProjectType -> Pkg.Name
projectTypeToPkg projectType =
    case projectType of
        Parse.Package pkg ->
            pkg

        Parse.Application ->
            Pkg.dummyName

        Parse.KernelApplication pkg ->
            pkg



-- ====== WRITE DETAILS ======


{-| Writes `d.dat` with the new entries of the modules compiled in `results`,
and the refreshed entries of modules that were reused. The other entries are kept as
they were.
-}
writeDetails : FilePath -> Maybe String -> Details.Details -> Dict ModuleName.Raw BResult -> Task Never ()
writeDetails root maybeBuildDir (Details.Details detailsData) results =
    Details.Details { detailsData | locals = Dict.foldr addNewLocal detailsData.locals results }
        |> File.writeBinary Details.detailsEncoder (Stuff.detailsWithBuildDir root maybeBuildDir)


{-| Records a module's new details entry when it was compiled in this build, or was
reused and needs one (see `BResult`).
-}
addNewLocal : ModuleName.Raw -> BResult -> Dict ModuleName.Raw Details.Local -> Dict ModuleName.Raw Details.Local
addNewLocal name result locals =
    case result of
        RNew local _ _ _ _ ->
            Dict.insert name local locals

        RSame local _ _ _ _ ->
            Dict.insert name local locals

        RCached local isNew _ ->
            if isNew then
                Dict.insert name local locals

            else
                locals

        RNotFound _ ->
            locals

        RProblem _ ->
            locals

        RBlocked ->
            locals

        RForeign _ ->
            locals

        RKernelLocal _ ->
            locals



-- ====== FINALIZE EXPOSED ======


{-| Produces the result of a build from exposed modules: `BP_MissingExposed`
for the named modules that cannot be found or are ambiguous, else
`BuildBadModules` with every module that has errors, else `BuildCorruptCache`
when a module is blocked (see `isBlockedByCorruptCache`), else what the docs
goal asks for.
-}
finalizeExposed : FilePath -> DocsGoal docs -> NE.Nonempty ModuleName.Raw -> Dict ModuleName.Raw BResult -> Task Never (Result Exit.BuildProblem docs)
finalizeExposed root docsGoal exposed results =
    case List.foldr (addImportProblems results) [] (NE.toList exposed) of
        p :: ps ->
            Exit.BuildProjectProblem (Exit.BP_MissingExposed (NE.Nonempty p ps)) |> Err |> Task.succeed

        [] ->
            case Dict.foldr (\_ -> addErrors) [] results of
                [] ->
                    if List.any isBlockedModule (Dict.values results) then
                        -- Blocked with no errors: a cached interface could not be read.
                        Exit.BuildCorruptCache [] |> Err |> nameStale results

                    else
                        Task.map Ok (finalizeDocs docsGoal results)

                e :: es ->
                    Exit.BuildBadModules root e es |> Err |> Task.succeed


{-| Names in a `BuildCorruptCache` the modules whose interface could not be read
(`Corrupted`). The results that a build is made from do not say, since only the MVars know.
-}
nameStale : Dict ModuleName.Raw BResult -> Result Exit.BuildProblem a -> Task Never (Result Exit.BuildProblem a)
nameStale results outcome =
    let
        isStale : BResult -> Task Never Bool
        isStale result =
            case result of
                RCached _ _ mvar ->
                    Utils.readMVar cachedInterfaceDecoder mvar
                        |> Task.map
                            (\cached ->
                                case cached of
                                    Corrupted ->
                                        True

                                    _ ->
                                        False
                            )

                _ ->
                    Task.succeed False
    in
    case outcome of
        Err (Exit.BuildCorruptCache _) ->
            Utils.dictTraverse isStale results
                |> Task.map (\stale -> Err (Exit.BuildCorruptCache (Dict.keys (Dict.filter (\_ -> identity) stale))))

        _ ->
            Task.succeed outcome


{-| Adds a module's errors to `errors` when its result is `RProblem`.
-}
addErrors : BResult -> List ModuleError.Module -> List ModuleError.Module
addErrors result errors =
    case result of
        RNew _ _ _ _ _ ->
            errors

        RSame _ _ _ _ _ ->
            errors

        RCached _ _ _ ->
            errors

        RNotFound _ ->
            errors

        RProblem e ->
            e :: errors

        RBlocked ->
            errors

        RForeign _ ->
            errors

        RKernelLocal _ ->
            errors


{-| Adds the problem of the module `name` to `problems` when its result is
`RNotFound`.
-}
addImportProblems : Dict ModuleName.Raw BResult -> ModuleName.Raw -> List ( ModuleName.Raw, Import.Problem ) -> List ( ModuleName.Raw, Import.Problem )
addImportProblems results name problems =
    case Utils.dictFind name results of
        RNew _ _ _ _ _ ->
            problems

        RSame _ _ _ _ _ ->
            problems

        RCached _ _ _ ->
            problems

        RNotFound p ->
            ( name, p ) :: problems

        RProblem _ ->
            problems

        RBlocked ->
            problems

        RForeign _ ->
            problems

        RKernelLocal _ ->
            problems



-- ====== DOCS ======


{-| What a build from exposed modules does with documentation: return it
(`keepDocs`), write it to a file (`writeDocs`), or generate none
(`ignoreDocs`). Other modules can make one only with these three.

Any goal but `ignoreDocs` makes the build generate documentation for the
modules it names, and one whose documentation cannot be generated counts as a
module with errors.

-}
type DocsGoal docs
    = KeepDocs (Dict ModuleName.Raw BResult -> docs)
    | WriteDocs (Dict ModuleName.Raw BResult -> Task Never docs)
    | IgnoreDocs docs


{-| A docs goal that returns the documentation of every module that has some,
keyed by module name.
-}
keepDocs : DocsGoal (Dict ModuleName.Raw Docs.Module)
keepDocs =
    KeepDocs (\results -> Utils.dictMapMaybe toDocs results)


{-| Produces a docs goal that writes the documentation of every module that has
some to `path`, as JSON.
-}
writeDocs : FilePath -> DocsGoal ()
writeDocs path =
    WriteDocs (\results -> E.writeUgly path (Docs.encode (Utils.dictMapMaybe toDocs results)))


{-| A docs goal that generates no documentation.
-}
ignoreDocs : DocsGoal ()
ignoreDocs =
    IgnoreDocs ()


{-| Whether a module's documentation must be generated.
-}
type DocsNeed
    = DocsNeed Bool


{-| Returns whether a docs goal needs documentation.
-}
toDocsNeed : DocsGoal a -> DocsNeed
toDocsNeed goal =
    case goal of
        IgnoreDocs _ ->
            DocsNeed False

        WriteDocs _ ->
            DocsNeed True

        KeepDocs _ ->
            DocsNeed True


{-| Returns the module's documentation, or the error that prevents it, when it
is needed, and `Nothing` when it is not.
-}
makeDocs : DocsNeed -> Can.Module -> Result EDocs.Error (Maybe Docs.Module)
makeDocs (DocsNeed isNeeded) modul =
    if isNeeded then
        case Docs.fromModule modul of
            Ok docs ->
                Ok (Just docs)

            Err err ->
                Err err

    else
        Ok Nothing


{-| Produces the docs goal's result from the module results.
-}
finalizeDocs : DocsGoal docs -> Dict ModuleName.Raw BResult -> Task Never docs
finalizeDocs goal results =
    case goal of
        KeepDocs f ->
            f results |> Task.succeed

        WriteDocs f ->
            f results

        IgnoreDocs val ->
            Task.succeed val


{-| Returns the documentation in a module's result, if it has any.
-}
toDocs : BResult -> Maybe Docs.Module
toDocs result =
    case result of
        RNew _ _ _ _ d ->
            d

        RSame _ _ _ _ d ->
            d

        RCached _ _ _ ->
            Nothing

        RNotFound _ ->
            Nothing

        RProblem _ ->
            Nothing

        RBlocked ->
            Nothing

        RForeign _ ->
            Nothing

        RKernelLocal _ ->
            Nothing



--------------------------------------------------------------------------------
--------------------------------------------------------------------------------
------ AFTER THIS, EVERYTHING IS ABOUT HANDLING MODULES GIVEN BY FILEPATH ------
--------------------------------------------------------------------------------
--------------------------------------------------------------------------------
-- ====== FIND ROOT ======


{-| Where a root given by path lies. `LInside` is a file in a source directory,
named by its module name. `LOutside` is a file outside every source directory,
by its path as given.
-}
type RootLocation
    = LInside ModuleName.Raw
    | LOutside FilePath


{-| Locates every root path in parallel. Fails with the problem of the last
invalid path, or when two paths lead to the same file (see `checkRoots`).
-}
findRoots : Env -> NE.Nonempty FilePath -> Task Never (Result Exit.BuildProjectProblem (NE.Nonempty RootLocation))
findRoots env paths =
    Utils.nonEmptyListTraverse (fork resultBuildProjectProblemRootInfoEncoder << getRootInfo env) paths
        |> Task.andThen
            (\mvars ->
                Utils.nonEmptyListTraverse (Utils.readMVar resultBuildProjectProblemRootInfoDecoder) mvars
                    |> Task.map
                        (\einfos ->
                            Utils.sequenceNonemptyListResult einfos |> Result.andThen checkRoots
                        )
            )


{-| Returns each root's location after checking that no two paths lead to the
same file (`BP_MainPathDuplicate`).

The paths are grouped by absolute path with `Utils.dictFromListWith`, in the
order given, so the error names the first two paths that lead to the file, as
they were given.

-}
checkRoots : NE.Nonempty RootInfo -> Result Exit.BuildProjectProblem (NE.Nonempty RootLocation)
checkRoots infos =
    let
        toOneOrMore : RootInfo -> ( FilePath, OneOrMore.OneOrMore RootInfo )
        toOneOrMore ((RootInfo absolute _ _) as loc) =
            ( absolute, OneOrMore.one loc )

        fromOneOrMore : RootInfo -> List RootInfo -> Result Exit.BuildProjectProblem ()
        fromOneOrMore (RootInfo _ relative _) locs =
            case locs of
                [] ->
                    Ok ()

                (RootInfo _ relative2 _) :: _ ->
                    Err (Exit.BP_MainPathDuplicate relative relative2)
    in
    List.map toOneOrMore (NE.toList infos) |> Utils.dictFromListWith OneOrMore.more |> Utils.dictTraverseResult (OneOrMore.destruct fromOneOrMore) |> Result.map (\_ -> NE.map (\(RootInfo _ _ location) -> location) infos)



-- ====== ROOT INFO ======


{-| A root path: canonical and absolute, as it was given, and where it lies.
-}
type RootInfo
    = RootInfo FilePath FilePath RootLocation


{-| Locates one root path, failing with `BP_PathUnknown` when there is no file
at it.
-}
getRootInfo : Env -> FilePath -> Task Never (Result Exit.BuildProjectProblem RootInfo)
getRootInfo env path =
    File.exists path
        |> Task.andThen
            (\exists ->
                if exists then
                    Utils.dirCanonicalizePath path |> Task.andThen (getRootInfoHelp env path)

                else
                    Task.succeed (Err (Exit.BP_PathUnknown path))
            )


{-| Decides where a root lies from `absolutePath`, its canonical form.

A path not ending in `.elm` fails with `BP_WithBadExtension`. A file outside
every source directory is an outside root. A file in exactly one is an inside
root named by its path below that directory, unless a part of that path is not
a valid module name part (`BP_RootNameInvalid`) or another source directory
also has the module (`BP_RootNameDuplicate`). A file in two source directories
fails with `BP_WithAmbiguousSrcDir`.

-}
getRootInfoHelp : Env -> FilePath -> FilePath -> Task Never (Result Exit.BuildProjectProblem RootInfo)
getRootInfoHelp (Env envData) path absolutePath =
    let
        ( dirs, file ) =
            Utils.fpSplitFileName absolutePath

        ( final, ext ) =
            Utils.fpSplitExtension file
    in
    if ext == ".elm" then
        let
            absoluteSegments : List String
            absoluteSegments =
                Utils.fpSplitDirectories dirs ++ [ final ]
        in
        case List.filterMap (isInsideSrcDirByPath absoluteSegments) envData.srcDirs of
            [] ->
                RootInfo absolutePath path (LOutside path) |> Ok |> Task.succeed

            [ ( _, Ok names ) ] ->
                let
                    name : String
                    name =
                        String.join "." names
                in
                Utils.filterM (isInsideSrcDirByName names ext) envData.srcDirs
                    |> Task.map
                        (\matchingDirs ->
                            case matchingDirs of
                                d1 :: d2 :: _ ->
                                    let
                                        p1 : FilePath
                                        p1 =
                                            addRelative d1 (Utils.fpJoinPath names ++ ext)

                                        p2 : FilePath
                                        p2 =
                                            addRelative d2 (Utils.fpJoinPath names ++ ext)
                                    in
                                    Exit.BP_RootNameDuplicate name p1 p2 |> Err

                                _ ->
                                    RootInfo absolutePath path (LInside name) |> Ok
                        )

            [ ( s, Err names ) ] ->
                Exit.BP_RootNameInvalid path s names |> Err |> Task.succeed

            ( s1, _ ) :: ( s2, _ ) :: _ ->
                Exit.BP_WithAmbiguousSrcDir path s1 s2 |> Err |> Task.succeed

    else
        Exit.BP_WithBadExtension path |> Err |> Task.succeed


{-| Tells whether `srcDir` has the module file whose path parts are `names`.
-}
isInsideSrcDirByName : List String -> String -> AbsoluteSrcDir -> Task Never Bool
isInsideSrcDirByName names extension srcDir =
    File.exists (addRelative srcDir (Utils.fpJoinPath names ++ extension))


{-| Returns, when the path `segments` lies under `srcDir`, the directory and
the segments below it: `Ok` when each is a valid module name part, `Err`
otherwise.
-}
isInsideSrcDirByPath : List String -> AbsoluteSrcDir -> Maybe ( FilePath, Result (List String) (List String) )
isInsideSrcDirByPath segments (AbsoluteSrcDir srcDir) =
    dropPrefix (Utils.fpSplitDirectories srcDir) segments
        |> Maybe.map
            (\names ->
                if List.all isGoodName names then
                    ( srcDir, Ok names )

                else
                    ( srcDir, Err names )
            )


{-| Tells whether a path segment can be part of a module name: an ASCII
upper-case letter followed by ASCII letters, digits or underscores.
-}
isGoodName : String -> Bool
isGoodName name =
    case String.toList name of
        [] ->
            False

        char :: chars ->
            Char.isUpper char && List.all (\c -> Char.isAlphaNum c || c == '_') chars


{-| Returns `paths` with `roots` removed from its front, or `Nothing` when
`roots` is not a prefix of it. Segments are compared as text, so both must come
from canonicalized paths.
-}
dropPrefix : List FilePath -> List FilePath -> Maybe (List FilePath)
dropPrefix roots paths =
    case roots of
        [] ->
            Just paths

        r :: rs ->
            case paths of
                [] ->
                    Nothing

                p :: ps ->
                    if r == p then
                        dropPrefix rs ps

                    else
                        Nothing



-- ====== CRAWL ROOTS ======


{-| What the crawl found out about one root.

`SInside` names an inside root, whose status is in the status dict like any
other module's.

`SOutsideOk` is an outside root that parsed. It carries the file's path and
modification time, a details entry, which is never stored and whose hashes stay
empty, the source text, and the parsed module.

`SOutsideErr` is an outside root that did not parse, reported under the module
name `???`.

-}
type RootStatus
    = SInside ModuleName.Raw
    | SOutsideOk FilePath File.Time Details.Local String Src.Module
    | SOutsideErr ModuleError.Module


{-| Crawls one root. An inside root is put into the status dict, replacing any
entry already there for its name, and crawled like a module. An outside root
is read and parsed, and its imports are crawled.
-}
crawlRoot : Env -> MVar StatusDict -> RootLocation -> Task Never RootStatus
crawlRoot ((Env envData) as env) mvar root =
    case root of
        LInside name ->
            Utils.newEmptyMVar
                |> Task.andThen
                    (\statusMVar ->
                        Utils.takeMVar statusDictDecoder mvar
                            |> Task.andThen
                                (\statusDict ->
                                    Utils.putMVar statusDictEncoder mvar (Dict.insert name statusMVar statusDict)
                                        |> Task.andThen
                                            (\_ ->
                                                Task.andThen (Utils.putMVar statusEncoder statusMVar) (crawlModule env mvar (DocsNeed False) name)
                                                    |> Task.map (\_ -> SInside name)
                                            )
                                )
                    )

        LOutside path ->
            File.getTime path
                |> Task.andThen
                    (\time ->
                        File.readUtf8 path
                            |> Task.andThen
                                (\source ->
                                    case Parse.fromByteString envData.projectType source of
                                        Ok ((Src.Module srcData) as modul) ->
                                            let
                                                deps : List Name.Name
                                                deps =
                                                    List.map Src.getImportName srcData.imports

                                                local : Details.Local
                                                local =
                                                    Details.Local
                                                        { source = ""
                                                        , deps = deps
                                                        , hasMain = List.any isMain srcData.values
                                                        , interface = ""
                                                        , artifact = ""
                                                        , imports = Dict.empty
                                                        }
                                            in
                                            crawlDeps env mvar deps (SOutsideOk path time local source modul)

                                        Err syntaxError ->
                                            ModuleError.Module "???" path time source (Error.BadSyntax syntaxError) |> SOutsideErr |> Task.succeed
                                )
                    )



-- ====== CHECK ROOTS ======


{-| The outcome of checking one root.

`RInside` names an inside root, whose result is among the module results.

`ROutsideOk` is an outside root that compiled, with its interface, its erased
graph, and its typed graph and type environment together (`Nothing` on an
untyped build).

`ROutsideErr` is an outside root with errors.

`ROutsideBlocked` is an outside root that was not compiled because an import has
errors or is blocked, or a cached interface could not be read.

-}
type RootResult
    = RInside ModuleName.Raw
    | ROutsideOk ModuleName.Raw I.Interface Opt.LocalGraph (Maybe TypedModule)
    | ROutsideErr ModuleError.Module
    | ROutsideBlocked


{-| Checks one root. An outside root that parsed is compiled whenever its imports
allow, even if nothing changed, without documentation.
-}
checkRoot : Env -> ResultDict -> RootStatus -> Task Never RootResult
checkRoot ((Env envData) as env) results rootStatus =
    case rootStatus of
        SInside name ->
            Task.succeed (RInside name)

        SOutsideErr err ->
            Task.succeed (ROutsideErr err)

        SOutsideOk path time (Details.Local localData) source ((Src.Module srcData) as modul) ->
            checkDeps envData.root envData.maybeBuildDir results localData.deps Nothing
                |> Task.andThen
                    (\depsStatus ->
                        case depsStatus of
                            DepsChange _ ifaces ->
                                compileOutside env path time source ifaces modul

                            DepsSame _ _ same cached ->
                                loadInterfaces envData.root envData.maybeBuildDir same cached
                                    |> Task.andThen
                                        (\maybeLoaded ->
                                            case maybeLoaded of
                                                Nothing ->
                                                    Task.succeed ROutsideBlocked

                                                Just ifaces ->
                                                    compileOutside env path time source ifaces modul
                                        )

                            DepsBlock ->
                                Task.succeed ROutsideBlocked

                            DepsNotFound problems ->
                                Error.BadImports (toImportErrors env results srcData.imports problems) |> ModuleError.Module (Src.getName modul) path time source |> ROutsideErr |> Task.succeed
                    )


{-| Compiles an outside root against `ifaces`, and reports one module done when
it succeeds. Nothing is written to disk.
-}
compileOutside : Env -> FilePath -> File.Time -> String -> Dict ModuleName.Raw I.Interface -> Src.Module -> Task Never RootResult
compileOutside (Env envData) path time source ifaces modul =
    let
        pkg : Pkg.Name
        pkg =
            projectTypeToPkg envData.projectType

        name : Name.Name
        name =
            Src.getName modul
    in
    if envData.needsTypedOpt then
        Compile.compileTyped pkg ifaces modul
            |> Task.andThen
                (\result ->
                    case result of
                        Ok (Compile.TypedArtifacts typedArtifacts) ->
                            Reporting.report envData.key Reporting.BDone
                                |> Task.map
                                    (\_ ->
                                        ROutsideOk name (I.fromModule pkg typedArtifacts.canonical typedArtifacts.annotations) typedArtifacts.objects (Just { typedGraph = typedArtifacts.typedObjects, typeEnv = typedArtifacts.typeEnv, encoded = Nothing })
                                    )

                        Err errors ->
                            ModuleError.Module name path time source errors |> ROutsideErr |> Task.succeed
                )

    else
        Compile.compile pkg ifaces modul
            |> Task.andThen
                (\result ->
                    case result of
                        Ok (Compile.Artifacts canonical annotations objects) ->
                            Reporting.report envData.key Reporting.BDone
                                |> Task.map (\_ -> ROutsideOk name (I.fromModule pkg canonical annotations) objects Nothing)

                        Err errors ->
                            ModuleError.Module name path time source errors |> ROutsideErr |> Task.succeed
                )



-- ====== TO ARTIFACTS ======


{-| A root of a build from paths, in the artifacts.

`Inside` is an inside root: a project module, named by its path in a source
directory.

`Outside` is an outside root: a file outside every source directory, compiled
in this build and never cached. It carries the module's interface, its erased
graph, and, on a typed build, its typed graph and type environment.

Each root's module is also among the artifacts' `modules`.

-}
type Root
    = Inside ModuleName.Raw
    | Outside ModuleName.Raw I.Interface Opt.LocalGraph (Maybe TypedModule)


{-| Returns the artifacts of a build from paths, or why there are none, as
`gatherProblemsOrMains` decides.
-}
toArtifacts : Env -> Dependencies -> Dict ModuleName.Raw BResult -> NE.Nonempty RootResult -> Result Exit.BuildProblem Artifacts
toArtifacts (Env envData) foreigns results rootResults =
    gatherProblemsOrMains envData.root results rootResults
        |> Result.map
            (\( roots, modules, kernels ) ->
                Artifacts
                    { pkg = projectTypeToPkg envData.projectType
                    , deps = foreigns
                    , roots = roots
                    , modules = modules
                    , kernels = kernels
                    }
            )


{-| Returns the roots, in the order given, the modules of the build (as
`gatherModule` collects them, then the outside roots that compiled) and its
local kernel modules with their code, when no module and no root has errors and
none is blocked. Otherwise it returns `BuildBadModules` with the errors of every
module and outside root that has them, the outside roots' first, or, when
nothing has errors but a module or an outside root is blocked,
`BuildCorruptCache` (`isBlockedByCorruptCache`).

When nothing has errors and nothing is blocked, a module that was not found
crashes the compiler, because it should have failed the build already.

-}
gatherProblemsOrMains : FilePath -> Dict ModuleName.Raw BResult -> NE.Nonempty RootResult -> Result Exit.BuildProblem ( NE.Nonempty Root, List Module, List ( ModuleName.Raw, List Chunk.Chunk ) )
gatherProblemsOrMains root results rootResults =
    let
        addResult : RootResult -> ( List ModuleError.Module, List Root ) -> ( List ModuleError.Module, List Root )
        addResult result ( es, roots ) =
            case result of
                RInside n ->
                    ( es, Inside n :: roots )

                ROutsideOk n i o t ->
                    ( es, Outside n i o t :: roots )

                ROutsideErr err ->
                    ( err :: es, roots )

                ROutsideBlocked ->
                    ( es, roots )

        gathered : Gathered
        gathered =
            Dict.foldr gatherModule { errors = [], modules = NE.foldr addOutside [] rootResults, kernels = [], notFound = [] } results
    in
    case List.foldr addResult ( gathered.errors, [] ) (NE.toList rootResults) of
        ( e :: es, _ ) ->
            Err (Exit.BuildBadModules root e es)

        ( [], roots ) ->
            case roots of
                r :: rs ->
                    if isBlockedByCorruptCache results rootResults then
                        Err (Exit.BuildCorruptCache [])

                    else
                        case gathered.notFound of
                            name :: _ ->
                                crash ("Error from `" ++ name ++ "` should have been reported already.")

                            [] ->
                                Ok ( NE.Nonempty r rs, gathered.modules, gathered.kernels )

                [] ->
                    -- Every root is a blocked outside root.
                    Err (Exit.BuildCorruptCache [])


{-| Tells whether a module or an outside root of a build was blocked.

When nothing in the build has errors, this means that a cached interface could
not be read (`Corrupted`). The other causes of blocking are an import with
errors and an import that is blocked itself.

-}
isBlockedByCorruptCache : Dict ModuleName.Raw BResult -> NE.Nonempty RootResult -> Bool
isBlockedByCorruptCache results rootResults =
    List.any isBlockedRoot (NE.toList rootResults)
        || List.any isBlockedModule (Dict.values results)


{-| Tells whether a root's result is `ROutsideBlocked`.
-}
isBlockedRoot : RootResult -> Bool
isBlockedRoot result =
    case result of
        ROutsideBlocked ->
            True

        _ ->
            False


{-| Tells whether a module's result is `RBlocked`.
-}
isBlockedModule : BResult -> Bool
isBlockedModule result =
    case result of
        RBlocked ->
            True

        _ ->
            False


{-| What `gatherProblemsOrMains` collects in one pass over the module results,
with the outside roots that compiled already in `modules`: the errors of the
modules that have them, the project modules (`Fresh` when compiled in this
build, `Cached` when reused; foreign modules are skipped), the project's own
kernel modules with their code, and the names of the modules that were not
found.
-}
type alias Gathered =
    { errors : List ModuleError.Module
    , modules : List Module
    , kernels : List ( ModuleName.Raw, List Chunk.Chunk )
    , notFound : List ModuleName.Raw
    }


{-| Adds one module's result to `gathered`. A blocked module adds nothing:
`isBlockedByCorruptCache` looks for it.
-}
gatherModule : ModuleName.Raw -> BResult -> Gathered -> Gathered
gatherModule name result gathered =
    case result of
        RNew _ iface objs typed _ ->
            { gathered | modules = Fresh name iface objs typed :: gathered.modules }

        RSame _ iface objs typed _ ->
            { gathered | modules = Fresh name iface objs typed :: gathered.modules }

        RCached (Details.Local localData) _ mvar ->
            { gathered | modules = Cached name localData.hasMain localData.artifact mvar :: gathered.modules }

        RNotFound _ ->
            { gathered | notFound = name :: gathered.notFound }

        RProblem e ->
            { gathered | errors = e :: gathered.errors }

        RBlocked ->
            gathered

        RForeign _ ->
            gathered

        RKernelLocal chunks ->
            { gathered | kernels = ( name, chunks ) :: gathered.kernels }


{-| Adds an outside root that compiled to `modules`, as `Fresh`.
-}
addOutside : RootResult -> List Module -> List Module
addOutside root modules =
    case root of
        RInside _ ->
            modules

        ROutsideOk name iface objs typed ->
            Fresh name iface objs typed :: modules

        ROutsideErr _ ->
            modules

        ROutsideBlocked ->
            modules



-- ====== ENCODERS and DECODERS ======


{-| Encodes the module result MVars, for the MVar the checks read them from.
-}
dictRawMVarBResultEncoder : Dict ModuleName.Raw (MVar BResult) -> Bytes.Encode.Encoder
dictRawMVarBResultEncoder =
    BE.stdDict ModuleName.rawEncoder Utils.mVarEncoder


{-| Encodes the typed graph and type environment of a module, as its `.ecot` file has
them. The bytes of that file, which the module may carry, are the same and are left out.
-}
typedModuleEncoder : TypedModule -> Bytes.Encode.Encoder
typedModuleEncoder typed =
    TMod.typedModuleArtifactEncoder { typedGraph = typed.typedGraph, typeEnv = typed.typeEnv }


{-| A decoder for what `typedModuleEncoder` writes.
-}
typedModuleDecoder : Bytes.Decode.Decoder TypedModule
typedModuleDecoder =
    Bytes.Decode.map (\artifact -> { typedGraph = artifact.typedGraph, typeEnv = artifact.typeEnv, encoded = Nothing }) TMod.typedModuleArtifactDecoder


{-| Encodes a module result, tagged 0 to 7 in constructor order.
-}
bResultEncoder : BResult -> Bytes.Encode.Encoder
bResultEncoder bResult =
    case bResult of
        RNew local iface objects typed docs ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 0
                , Details.localEncoder local
                , I.interfaceEncoder iface
                , Opt.localGraphEncoder objects
                , BE.maybe typedModuleEncoder typed
                , BE.maybe Docs.bytesModuleEncoder docs
                ]

        RSame local iface objects typed docs ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 1
                , Details.localEncoder local
                , I.interfaceEncoder iface
                , Opt.localGraphEncoder objects
                , BE.maybe typedModuleEncoder typed
                , BE.maybe Docs.bytesModuleEncoder docs
                ]

        RCached local isNew (MVar ref) ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 2
                , Details.localEncoder local
                , BE.bool isNew
                , BE.int ref
                ]

        RNotFound importProblem ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 3
                , Import.problemEncoder importProblem
                ]

        RProblem e ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 4
                , ModuleError.moduleEncoder e
                ]

        RBlocked ->
            Bytes.Encode.unsignedInt8 5

        RForeign iface ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 6
                , I.interfaceEncoder iface
                ]

        RKernelLocal chunks ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 7
                , BE.list Chunk.chunkEncoder chunks
                ]


{-| A decoder for what `bResultEncoder` writes.
-}
bResultDecoder : Bytes.Decode.Decoder BResult
bResultDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map5 RNew
                            Details.localDecoder
                            I.interfaceDecoder
                            Opt.localGraphDecoder
                            (BD.maybe typedModuleDecoder)
                            (BD.maybe Docs.bytesModuleDecoder)

                    1 ->
                        Bytes.Decode.map5 RSame
                            Details.localDecoder
                            I.interfaceDecoder
                            Opt.localGraphDecoder
                            (BD.maybe typedModuleDecoder)
                            (BD.maybe Docs.bytesModuleDecoder)

                    2 ->
                        Bytes.Decode.map3 RCached
                            Details.localDecoder
                            BD.bool
                            (Bytes.Decode.map MVar BD.int)

                    3 ->
                        Bytes.Decode.map RNotFound Import.problemDecoder

                    4 ->
                        Bytes.Decode.map RProblem ModuleError.moduleDecoder

                    5 ->
                        Bytes.Decode.succeed RBlocked

                    6 ->
                        Bytes.Decode.map RForeign I.interfaceDecoder

                    7 ->
                        Bytes.Decode.map RKernelLocal (BD.list Chunk.chunkDecoder)

                    _ ->
                        Bytes.Decode.fail
            )


{-| Encodes the status dict, for its MVar.
-}
statusDictEncoder : StatusDict -> Bytes.Encode.Encoder
statusDictEncoder =
    BE.stdDict ModuleName.rawEncoder Utils.mVarEncoder


{-| A decoder for what `statusDictEncoder` writes.
-}
statusDictDecoder : Bytes.Decode.Decoder StatusDict
statusDictDecoder =
    BD.stdDict ModuleName.rawDecoder Utils.mVarDecoder


{-| Encodes a crawl status, tagged 0 to 5 in constructor order.
-}
statusEncoder : Status -> Bytes.Encode.Encoder
statusEncoder status =
    case status of
        SCached path time local ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 0
                , BE.string path
                , File.timeEncoder time
                , Details.localEncoder local
                ]

        SChanged path time local iface objects docs ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 1
                , BE.string path
                , File.timeEncoder time
                , Details.localEncoder local
                , BE.string iface
                , Src.moduleEncoder objects
                , docsNeedEncoder docs
                ]

        SBadImport importProblem ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 2
                , Import.problemEncoder importProblem
                ]

        SBadSyntax path time source err ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 3
                , BE.string path
                , File.timeEncoder time
                , BE.string source
                , Syntax.errorEncoder err
                ]

        SForeign home ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 4
                , Pkg.nameEncoder home
                ]

        SKernel chunks ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 5
                , BE.list Chunk.chunkEncoder chunks
                ]


{-| A decoder for what `statusEncoder` writes.
-}
statusDecoder : Bytes.Decode.Decoder Status
statusDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map3 SCached
                            BD.string
                            File.timeDecoder
                            Details.localDecoder

                    1 ->
                        BD.map6 SChanged
                            BD.string
                            File.timeDecoder
                            Details.localDecoder
                            BD.string
                            Src.moduleDecoder
                            docsNeedDecoder

                    2 ->
                        Bytes.Decode.map SBadImport Import.problemDecoder

                    3 ->
                        Bytes.Decode.map4 SBadSyntax
                            BD.string
                            File.timeDecoder
                            BD.string
                            Syntax.errorDecoder

                    4 ->
                        Bytes.Decode.map SForeign Pkg.nameDecoder

                    5 ->
                        Bytes.Decode.map SKernel (BD.list Chunk.chunkDecoder)

                    _ ->
                        Bytes.Decode.fail
            )


{-| Encodes a root's crawl status, tagged 0 to 2 in constructor order.
-}
rootStatusEncoder : RootStatus -> Bytes.Encode.Encoder
rootStatusEncoder rootStatus =
    case rootStatus of
        SInside name ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 0
                , ModuleName.rawEncoder name
                ]

        SOutsideOk path time local source modul ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 1
                , BE.string path
                , File.timeEncoder time
                , Details.localEncoder local
                , BE.string source
                , Src.moduleEncoder modul
                ]

        SOutsideErr err ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 2
                , ModuleError.moduleEncoder err
                ]


{-| A decoder for what `rootStatusEncoder` writes.
-}
rootStatusDecoder : Bytes.Decode.Decoder RootStatus
rootStatusDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map SInside ModuleName.rawDecoder

                    1 ->
                        Bytes.Decode.map5 SOutsideOk
                            BD.string
                            File.timeDecoder
                            Details.localDecoder
                            BD.string
                            Src.moduleDecoder

                    2 ->
                        Bytes.Decode.map SOutsideErr ModuleError.moduleDecoder

                    _ ->
                        Bytes.Decode.fail
            )


{-| Encodes the module result MVars, for the MVar the checks read them from.
-}
resultDictEncoder : ResultDict -> Bytes.Encode.Encoder
resultDictEncoder =
    BE.stdDict ModuleName.rawEncoder Utils.mVarEncoder


{-| A decoder for what `resultDictEncoder` writes.
-}
resultDictDecoder : Bytes.Decode.Decoder ResultDict
resultDictDecoder =
    BD.stdDict ModuleName.rawDecoder Utils.mVarDecoder


{-| Encodes a root's result, tagged 0 to 3 in constructor order.
-}
rootResultEncoder : RootResult -> Bytes.Encode.Encoder
rootResultEncoder rootResult =
    case rootResult of
        RInside name ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 0
                , ModuleName.rawEncoder name
                ]

        ROutsideOk name iface objs typed ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 1
                , ModuleName.rawEncoder name
                , I.interfaceEncoder iface
                , Opt.localGraphEncoder objs
                , BE.maybe typedModuleEncoder typed
                ]

        ROutsideErr err ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 2
                , ModuleError.moduleEncoder err
                ]

        ROutsideBlocked ->
            Bytes.Encode.unsignedInt8 3


{-| A decoder for what `rootResultEncoder` writes.
-}
rootResultDecoder : Bytes.Decode.Decoder RootResult
rootResultDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map RInside ModuleName.rawDecoder

                    1 ->
                        Bytes.Decode.map4 ROutsideOk
                            ModuleName.rawDecoder
                            I.interfaceDecoder
                            Opt.localGraphDecoder
                            (BD.maybe typedModuleDecoder)

                    2 ->
                        Bytes.Decode.map ROutsideErr ModuleError.moduleDecoder

                    3 ->
                        Bytes.Decode.succeed ROutsideBlocked

                    _ ->
                        Bytes.Decode.fail
            )


{-| Encodes a loaded import interface, or its absence.
-}
maybeDepEncoder : Maybe Dep -> Bytes.Encode.Encoder
maybeDepEncoder =
    BE.maybe depEncoder


{-| A decoder for what `maybeDepEncoder` writes.
-}
maybeDepDecoder : Bytes.Decode.Decoder (Maybe Dep)
maybeDepDecoder =
    BD.maybe depDecoder


{-| Encodes an import's name and interface as a pair.
-}
depEncoder : Dep -> Bytes.Encode.Encoder
depEncoder =
    BE.jsonPair ModuleName.rawEncoder I.interfaceEncoder


{-| A decoder for what `depEncoder` writes.
-}
depDecoder : Bytes.Decode.Decoder Dep
depDecoder =
    BD.jsonPair ModuleName.rawDecoder I.interfaceDecoder


{-| A decoder for the dependency interfaces, or their absence, the argument for
taking them from the MVar `Builder.Deps.Details.loadInterfaces` returns.
-}
maybeDependenciesDecoder : Bytes.Decode.Decoder (Maybe Dependencies)
maybeDependenciesDecoder =
    BD.maybe (BD.assocListDict ModuleName.toComparableCanonical ModuleName.canonicalDecoder I.dependencyInterfaceDecoder)


{-| Encodes the outcome of locating one root.
-}
resultBuildProjectProblemRootInfoEncoder : Result Exit.BuildProjectProblem RootInfo -> Bytes.Encode.Encoder
resultBuildProjectProblemRootInfoEncoder =
    BE.result Exit.buildProjectProblemEncoder rootInfoEncoder


{-| A decoder for what `resultBuildProjectProblemRootInfoEncoder` writes.
-}
resultBuildProjectProblemRootInfoDecoder : Bytes.Decode.Decoder (Result Exit.BuildProjectProblem RootInfo)
resultBuildProjectProblemRootInfoDecoder =
    BD.result Exit.buildProjectProblemDecoder rootInfoDecoder


{-| Encodes a `CachedInterface`, tagged 0 to 2 in constructor order.
-}
cachedInterfaceEncoder : CachedInterface -> Bytes.Encode.Encoder
cachedInterfaceEncoder cachedInterface =
    case cachedInterface of
        Unneeded recorded ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 0
                , BE.string recorded
                ]

        Loaded iface ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 1
                , I.interfaceEncoder iface
                ]

        Corrupted ->
            Bytes.Encode.unsignedInt8 2


{-| A decoder for a `CachedInterface`, the argument for reading the MVar of a
`Cached` module: tag 0 is `Unneeded` followed by the hash, 1 is `Loaded` followed by the interface,
and 2 is `Corrupted`.
-}
cachedInterfaceDecoder : Bytes.Decode.Decoder CachedInterface
cachedInterfaceDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map Unneeded BD.string

                    1 ->
                        Bytes.Decode.map Loaded I.interfaceDecoder

                    2 ->
                        Bytes.Decode.succeed Corrupted

                    _ ->
                        Bytes.Decode.fail
            )


{-| Encodes whether documentation is needed.
-}
docsNeedEncoder : DocsNeed -> Bytes.Encode.Encoder
docsNeedEncoder (DocsNeed isNeeded) =
    BE.bool isNeeded


{-| A decoder for what `docsNeedEncoder` writes.
-}
docsNeedDecoder : Bytes.Decode.Decoder DocsNeed
docsNeedDecoder =
    Bytes.Decode.map DocsNeed BD.bool


{-| Encodes a root's absolute path, given path and location.
-}
rootInfoEncoder : RootInfo -> Bytes.Encode.Encoder
rootInfoEncoder (RootInfo absolute relative location) =
    Bytes.Encode.sequence
        [ BE.string absolute
        , BE.string relative
        , rootLocationEncoder location
        ]


{-| A decoder for what `rootInfoEncoder` writes.
-}
rootInfoDecoder : Bytes.Decode.Decoder RootInfo
rootInfoDecoder =
    Bytes.Decode.map3 RootInfo
        BD.string
        BD.string
        rootLocationDecoder


{-| Encodes a root's location, tagged 0 for inside and 1 for outside.
-}
rootLocationEncoder : RootLocation -> Bytes.Encode.Encoder
rootLocationEncoder rootLocation =
    case rootLocation of
        LInside name ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 0
                , ModuleName.rawEncoder name
                ]

        LOutside path ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 1
                , BE.string path
                ]


{-| A decoder for what `rootLocationEncoder` writes.
-}
rootLocationDecoder : Bytes.Decode.Decoder RootLocation
rootLocationDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map LInside ModuleName.rawDecoder

                    1 ->
                        Bytes.Decode.map LOutside BD.string

                    _ ->
                        Bytes.Decode.fail
            )
