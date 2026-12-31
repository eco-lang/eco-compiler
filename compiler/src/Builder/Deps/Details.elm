module Builder.Deps.Details exposing
    ( Details(..), DetailsData, ValidOutline(..)
    , Local(..), LocalData, Imported, AskedPart, Foreign(..), Status
    , Extras, Interfaces
    , PackageTypedArtifacts, packageTypedArtifactsDecoder, hashTypedObjects
    , load, verifyInstall, withoutStale, forget
    , loadObjects, loadTypedObjects, loadInterfaces
    , detailsEncoder, localEncoder, localDecoder
    )

{-| A project's own modules can only be compiled once every package it depends
on is known, downloaded and compiled, and this module is where that happens. Its
result is the _project details_: a record of the project and its dependencies
that the build of the project's own modules starts from, stored in `d.dat` so
that the work is not repeated.

The details are made from the project's outline, the contents of its `elm.json`.
Its dependencies are solved to exact versions, and each package in the solution
is then verified on a thread of its own: found in the package cache, copied in
from a linked local package, or downloaded and checked against its published
hash. A package is compiled in the package cache, and its artifacts are kept
there, so that other projects can reuse them.

Two ideas decide when work can be reused.

A package's artifacts depend on the versions of its own dependencies it was
compiled against. That set of versions is the package's _fingerprint_, and a
package's cached artifacts list the fingerprints they may be reused for. They
are not reused when the solution gives the package a fingerprint that is not
listed. The fingerprint of a local package's _source_ is another thing: it tells
whether the source has changed (`Builder.File.fingerprintPackageSource`).

Stored details are reused only while they still describe the project; `load`
lists the tests. Their entries for the project's own modules decide what is
compiled again (see `LocalData`). An entry of a module whose file turns out to be another
than the entry describes is dropped by the build that finds this (`withoutStale`).

There are two build paths, and they keep separate artifacts. The JavaScript
path stores a package's untyped object graph in its `artifacts.dat`; the typed
path, for output made through MLIR, stores its typed object graph and type
environment in its `typed-artifacts.dat`. Either file also has the package's
interfaces and fingerprints. The details record which path they were made for,
and those made for the typed path carry an empty untyped graph. Typed artifacts
are read back with `loadTypedObjects`.

Fresh details hold the interfaces and the merged untyped object graph of the
dependencies. They are written to `d.dat`, and the two parts are also written
on their own, to `i.dat` and `o.dat`. An interface is whole for a module that
its package exposes, if that package is a direct dependency, and reduced to its
types otherwise. The modules that the direct dependencies expose are the
project's _foreign modules_.

The largest part of the file is the building of one package: crawling its
modules from the exposed ones, compiling them on parallel threads, where each
module waits for its imports through MVars, and writing the artifacts and docs.
The encoders and decoders at the end are for the stored files and for the MVar
functions of `Utils.Main`, which take them but do not use them.


# Core Types

@docs Details, DetailsData, ValidOutline


# Module Status Tracking

@docs Local, LocalData, Imported, AskedPart, Foreign, Status


# Build Artifacts

@docs Extras, Interfaces


# Typed Artifacts

@docs PackageTypedArtifacts, packageTypedArtifactsDecoder, hashTypedObjects


# Loading and Verification

@docs load, verifyInstall, withoutStale, forget


# Artifact Loading

@docs loadObjects, loadTypedObjects, loadInterfaces


# Serialization

@docs detailsEncoder, localEncoder, localDecoder

-}

import Builder.BackgroundWriter as BW
import Builder.Deps.Registry as Registry
import Builder.Deps.Solver as Solver
import Builder.Deps.Website as Website
import Builder.Elm.Outline as Outline
import Builder.File as File
import Builder.GraphAssembly as GA
import Builder.Http as Http
import Builder.Reporting as Reporting
import Builder.Reporting.Exit as Exit
import Builder.Reporting.Exit.Help as Help
import Builder.Reporting.ModuleError as ModuleError
import Builder.Stuff as Stuff
import Bytes exposing (Bytes)
import Bytes.Decode
import Bytes.Encode
import Codec.Utf8 as Utf8
import Compiler.Compile as Compile
import Compiler.Config as Config
import Compiler.Core.Annotation as A
import Compiler.Core.Name as Name exposing (Name)
import Compiler.Docs as Docs
import Compiler.Elm.Constraint as Con
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.Elm.Version as V
import Compiler.Error as Error
import Compiler.IR.Canonical as Can
import Compiler.IR.Canonical.Interface as I
import Compiler.IR.Kernel.Chunk as Chunk
import Compiler.IR.Optimized as Opt
import Compiler.IR.Source as Src
import Compiler.IR.Typed.Optimized as TOpt
import Compiler.IR.Typed.SharedType as SharedType
import Compiler.IR.Typed.TypeEnv as TypeEnv
import Compiler.IR.Typed.TypeTable as TypeTable
import Compiler.Json.Decode as D
import Compiler.Json.Encode as E
import Compiler.Parse.Error as Syntax
import Compiler.Parse.Kernel as Kernel
import Compiler.Parse.Module as Parse
import Compiler.Reporting.Doc as Doc
import Data.Map as EveryDict
import Data.NonEmptyList as NE
import Data.OneOrMore as OneOrMore
import Data.Set as EverySet exposing (EverySet)
import Dict exposing (Dict)
import Result.Extra
import System.Crash exposing (crash)
import System.IO exposing (FilePath, MVar)
import Task exposing (Task)
import Time
import Utils.Bytes.Decode as BD
import Utils.Bytes.Encode as BE
import Utils.Main as Utils
import Utils.Task.Extra as Task



-- ====== STDLIB DICT HELPERS ======


{-| Returns the union of two dictionaries, combining the two values with `f`
where both have a key.
-}
stdUnionWith : (v -> v -> v) -> Dict comparable v -> Dict comparable v -> Dict comparable v
stdUnionWith f d1 d2 =
    Dict.merge Dict.insert (\k v1 v2 acc -> Dict.insert k (f v1 v2) acc) Dict.insert d1 d2 Dict.empty


{-| Returns the entries of `dict` for which `f` gives `Just`, holding what `f`
gave.
-}
stdMapMaybe : (v -> Maybe w) -> Dict comparable v -> Dict comparable w
stdMapMaybe f dict =
    Dict.foldl
        (\k v acc ->
            case f v of
                Just w ->
                    Dict.insert k w acc

                Nothing ->
                    acc
        )
        Dict.empty
        dict


{-| Returns the entries of `d1` whose key is also in `d2`.
-}
stdIntersection : Dict comparable a -> Dict comparable b -> Dict comparable a
stdIntersection d1 d2 =
    Dict.filter (\k _ -> Dict.member k d2) d1


{-| Runs `f` on every entry in key order, one after another, and returns a
dictionary of the results under the same keys.
-}
stdTraverseWithKey : (comparable -> a -> Task Never b) -> Dict comparable a -> Task Never (Dict comparable b)
stdTraverseWithKey f =
    Dict.foldl
        (\k a -> Task.andThen (\c -> Task.map (\va -> Dict.insert k va c) (f k a)))
        (Task.succeed Dict.empty)


{-| Runs `f` on every value in key order and returns a dictionary of the results
under the same keys.
-}
stdTraverse : (a -> Task Never b) -> Dict comparable a -> Task Never (Dict comparable b)
stdTraverse f =
    stdTraverseWithKey (\_ -> f)


{-| Runs `f` on every value in key order and discards the results.
-}
stdDictMapM_ : (a -> Task Never b) -> Dict comparable a -> Task Never ()
stdDictMapM_ f =
    Dict.foldl (\_ a acc -> Task.andThen (\_ -> Task.map (\_ -> ()) (f a)) acc) (Task.succeed ())


{-| Returns every value of the dictionary if all are `Ok`, and otherwise the
`Err` with the highest key.
-}
stdSequenceResult : Dict comparable (Result e v) -> Result e (Dict comparable v)
stdSequenceResult =
    Dict.foldl
        (\k rv acc ->
            case ( rv, acc ) of
                ( Ok v, Ok dict ) ->
                    Ok (Dict.insert k v dict)

                ( Err e, _ ) ->
                    Err e

                ( _, Err e ) ->
                    Err e
        )
        (Ok Dict.empty)


{-| Returns every value of the dictionary if all are `Just`, and `Nothing`
otherwise.
-}
stdSequenceMaybe : Dict comparable (Maybe v) -> Maybe (Dict comparable v)
stdSequenceMaybe =
    Dict.foldl
        (\k mv acc ->
            case ( mv, acc ) of
                ( Just v, Just dict ) ->
                    Just (Dict.insert k v dict)

                _ ->
                    Nothing
        )
        (Just Dict.empty)



-- ====== DETAILS ======


{-| The contents of the project details: what a build of the project's own
modules needs to know about the project and its dependencies, and what decides
whether the stored copy in `d.dat` can be reused.

`outlineHash` is the hash (`Eco.Hash.bytes128`) of the `elm.json` text the details
were made from. `locals` is empty in freshly made details; the build of the
project's own modules fills it. `foreigns` holds only modules exposed by a
direct dependency. `deps` is the exact version of every package in the
solution, direct or not. `hasTypedOpt` says whether the dependencies were built
for the typed path rather than the JavaScript path. `configHash` is the hash of
the back-end configuration given when the details were made, or of the default
one if none was given. `kernelPackage` is the package that `--kernel-package`
said the project's modules belong to. `localFingerprint` combines the source
fingerprints of the linked local packages, or is `"changed"`, which no such
combination equals, when the source of one was edited while it was copied (see
`copiedFingerprint`).

-}
type alias DetailsData =
    { outlineHash : String
    , outline : ValidOutline
    , locals : Dict ModuleName.Raw Local
    , foreigns : Dict ModuleName.Raw Foreign
    , extras : Extras
    , deps : Dict Pkg.Name V.Version
    , hasTypedOpt : Bool
    , configHash : String
    , kernelPackage : Maybe Pkg.Name
    , localFingerprint : String
    }


{-| The project details that `load` returns and `d.dat` stores, with the fields
described at `DetailsData`.
-}
type Details
    = Details DetailsData


{-| What the details keep of the project's outline, besides the versions in
`DetailsData`.

`ValidApp` carries the source directories of an application.

`ValidPkg` carries a package's name, its exposed modules, and the exact version
of every package in the solution: its dependencies, its test dependencies, and
their dependencies.

-}
type ValidOutline
    = ValidApp (NE.Nonempty Outline.SrcDir)
    | ValidPkg Pkg.Name (List ModuleName.Raw) (Dict Pkg.Name V.Version)


{-| What the details record about one of the project's own modules, from the last
compilation that was saved in them.

`source` is the hash (`Eco.Hash.bytes128`) of the bytes that were compiled, and a
file with any other hash counts as changed. It is empty, which is no file's hash,
when the file was edited between the crawl, which `deps` is from, and the
compilation. Where the file was is not recorded. `interface` is the hash of the
module's `.eci` file. `artifact` is the hash of its `.ecot` file in details made for the
typed path, and of its `.eco` file in others. It is empty in an entry that is not stored.
Another build of the project may have written these files since, so a file with
another hash is not the module's (BUILD\_006). `imports` has, for each import that is an Elm module of the
project, what this module was compiled against.

A module is out of date when what one of its `imports` records is not what that
import offers now (see `Imported`). That can last for many builds: the module may have had errors, been blocked, or
not been reached from the entry points that were built. The docstring of
`Builder.Build` has the full rules for compiling a module again.

-}
type alias LocalData =
    { source : String
    , deps : List ModuleName.Raw
    , hasMain : Bool
    , interface : String
    , artifact : String
    , imports : Dict ModuleName.Raw Imported
    }


{-| What a module was compiled against in one of its imports.

`interface` is the hash of an interface of the import (its `LocalData.interface`)
against which the module would compile to what it is now. `part` is what the module
asks the import for. A module is up to date with an import that has this
`interface`, and also with one whose interface differs and whose asked part does
not (CANON\_007).

`part` is `Nothing` when the module compiled against the whole interface only, and
then nothing but `interface` may be compared.

-}
type alias Imported =
    { interface : String
    , part : Maybe AskedPart
    }


{-| The names a module asks an import for, and the hash of the part of the import's
interface that they name (`Compiler.IR.Canonical.Interface.askedPart`), encoded as an
interface. The module was compiled against exactly that part.
-}
type alias AskedPart =
    { asked : I.Asked
    , hash : String
    }


{-| One of the project's own modules, as the details record it (see
`LocalData`).
-}
type Local
    = Local LocalData


{-| A module that a direct dependency exposes, with the packages that expose it.

The first package is one that exposes it and the list holds every other one,
so a non-empty list means the name is ambiguous.

-}
type Foreign
    = Foreign Pkg.Name (List Pkg.Name)


{-| The interfaces of the dependencies' modules and the dependencies' merged
untyped object graph, as the details carry them.

In details made for the typed path the object graph is empty, because typed
graphs are loaded with `loadTypedObjects` instead.

-}
type alias Extras =
    { interfaces : Interfaces
    , objects : Opt.GlobalGraph
    }


{-| The interfaces of the modules of the packages in the solution, keyed by
canonical module name. For each package these are the modules it exposes and the
modules of its own that those import, directly or not. Kernel modules have no
interface.

A module that its package does not expose, or whose package is not a direct
dependency, has only its types here
(`Compiler.IR.Canonical.Interface.DependencyInterface`).

-}
type alias Interfaces =
    EveryDict.Dict String ModuleName.Canonical I.DependencyInterface



-- ====== LOAD ARTIFACTS ======


{-| Returns an MVar holding the dependencies' merged untyped object graph, taken
from the details. It always holds `Just` the graph, which is empty in details
made for the typed path.
-}
loadObjects : Details -> Task Never (MVar (Maybe Opt.GlobalGraph))
loadObjects (Details detailsData) =
    Utils.newMVar (Utils.maybeEncoder Opt.globalGraphEncoder) (Just detailsData.extras.objects)


{-| Returns an MVar that a forked thread fills with the typed object graph and
global type environment of every dependency in the details, merged.

They are read from each package's `typed-artifacts.dat` in the package cache;
the project's own modules are not included. `locals` must be the linked local
packages the details were made with, because where a linked package's file is
depends on its source.

The MVar holds `Err paths` when the `typed-artifacts.dat` of one or more
dependencies is missing or cannot be decoded. Those files live in the package
cache, outside the project, so stored details can outlive them. Before it
reuses details for the typed path, `load` checks that the files exist, but not
that they can be decoded.

-}
loadTypedObjects : List ( Pkg.Name, FilePath ) -> Details -> Task Never (MVar (Result (List FilePath) PackageTypedArtifacts))
loadTypedObjects locals (Details detailsData) =
    -- The encoder is not used (`fork`), and a graph with shared types has none.
    fork (\_ -> BE.bool True)
        (Stuff.getPackageCache locals
            |> Task.andThen (loadPackageTypedArtifacts detailsData.deps)
        )


{-| Returns the typed object graphs and type environments of every package in
`deps`, merged, or the paths of the `typed-artifacts.dat` files that could not
be read.
-}
loadPackageTypedArtifacts : Dict Pkg.Name V.Version -> Stuff.PackageCache -> Task Never (Result (List FilePath) PackageTypedArtifacts)
loadPackageTypedArtifacts deps cache =
    Utils.dictTraverseWithKey (loadSinglePackageTypedArtifacts cache) deps
        |> Task.map
            (\loadedArtifacts ->
                case List.filterMap Result.Extra.error (Dict.values loadedArtifacts) of
                    [] ->
                        Ok
                            (Dict.foldl
                                (\_ loaded acc ->
                                    case loaded of
                                        Ok arts ->
                                            { typedGraph = GA.addTypedGlobalGraph arts.typedGraph acc.typedGraph
                                            , typeEnv = TypeEnv.mergeGlobalTypeEnv arts.typeEnv acc.typeEnv
                                            , hash = acc.hash ++ arts.hash
                                            }

                                        Err _ ->
                                            acc
                                )
                                { typedGraph = TOpt.emptyGlobalGraph, typeEnv = TypeEnv.emptyGlobalTypeEnv, hash = "" }
                                loadedArtifacts
                            )

                    unreadable ->
                        Err unreadable
            )


{-| Returns the `hash` that the artifacts of `loadTypedObjects` would have, without
decoding a file, or `Nothing` when one of the files cannot be read. `locals` are as
there.
-}
hashTypedObjects : List ( Pkg.Name, FilePath ) -> Details -> Task Never (Maybe String)
hashTypedObjects locals (Details detailsData) =
    Stuff.getPackageCache locals
        |> Task.andThen
            (\cache ->
                Utils.dictTraverseWithKey
                    (\pkg vsn -> File.hashFile (Stuff.typedPackageArtifacts cache pkg vsn))
                    detailsData.deps
            )
        |> Task.map (Dict.foldl (\_ hash acc -> Maybe.map2 (++) acc hash) (Just ""))


{-| Returns the typed object graph and type environment of one package, or the
path of its `typed-artifacts.dat` if that file is missing or cannot be decoded.
The file also holds fingerprints and interfaces, which are dropped here.
-}
loadSinglePackageTypedArtifacts : Stuff.PackageCache -> Pkg.Name -> V.Version -> Task Never (Result FilePath PackageTypedArtifacts)
loadSinglePackageTypedArtifacts cache pkg vsn =
    let
        path : String
        path =
            Stuff.typedPackageArtifacts cache pkg vsn
    in
    File.readBinaryHashed sharedTypedArtifactsDecoder path
        |> Task.map (Maybe.map (\( hash, arts ) -> withHash hash arts) >> Result.fromMaybe path)



-- ====== PACKAGE TYPED ARTIFACTS ======


{-| The typed object graph and global type environment of a set of packages. `hash` is the
hashes of the files they were read from, one after the other in the order of the
packages' names. The graph has its repeated types marked as shared.
-}
type alias PackageTypedArtifacts =
    { typedGraph : TOpt.GlobalGraph SharedType.Var
    , typeEnv : TypeEnv.GlobalTypeEnv
    , hash : String
    }


withHash : String -> PackageTypedArtifacts -> PackageTypedArtifacts
withHash hash arts =
    { arts | hash = hash }


{-| A decoder for typed artifacts written as their graph followed by their type
environment.
-}
packageTypedArtifactsDecoder : Bytes.Decode.Decoder PackageTypedArtifacts
packageTypedArtifactsDecoder =
    Bytes.Decode.map3 PackageTypedArtifacts
        (TOpt.globalGraphDecoderWith TypeTable.sharedDecoder)
        TypeEnv.globalTypeEnvDecoder
        BD.string



-- ====== LOAD TYPE ENVIRONMENTS ======


{-| Returns an MVar holding the interfaces of the dependencies' modules, taken
from the details. It always holds `Just` the interfaces.
-}
loadInterfaces : Details -> Task Never (MVar (Maybe Interfaces))
loadInterfaces (Details detailsData) =
    Utils.newMVar (Utils.maybeEncoder interfacesEncoder) (Just detailsData.extras.interfaces)



-- ====== VERIFY INSTALL ======


{-| Verifies the dependencies of `outline` for the project at `root`: solves them,
downloads and builds whatever the package cache lacks, and writes fresh
details, as `load` does when it regenerates. It reads neither the stored details
nor the outline in the project's `elm.json`. The details record the hash of that
file, so the caller must have written `outline` to it.

The dependencies are built for the JavaScript path, the details go to the
default `eco-stuff` location with no build directory, and they record the
default configuration's hash. Progress is not reported, and package compile
errors are not printed.

-}
verifyInstall : BW.Scope -> FilePath -> Solver.Env -> Outline.Outline -> Task Never (Result Exit.Details ())
verifyInstall scope root (Solver.Env env) outline =
    localPackagesFingerprint (Stuff.localPackages env.cache)
        |> Task.andThen
            (\localFingerprint ->
                File.readHashed (root ++ "/elm.json")
                    |> Task.map Tuple.first
                    |> Task.andThen (runVerifyInstall scope root env.cache env.manager env.connection env.registry localFingerprint outline)
            )


{-| Runs `verifyInstall` once the hash of `elm.json`, `outlineHash`, and the
local packages' fingerprint are known.
-}
runVerifyInstall : BW.Scope -> FilePath -> Stuff.PackageCache -> Http.Manager -> Solver.Connection -> Registry.Registry -> String -> Outline.Outline -> String -> Task Never (Result Exit.Details ())
runVerifyInstall scope root cache manager connection registry localFingerprint outline outlineHash =
    let
        key : Reporting.Key msg
        key =
            Reporting.ignorer

        env : Env
        env =
            Env { key = key, scope = scope, root = root, maybeBuildDir = Nothing, cache = cache, manager = manager, connection = connection, registry = registry, needsTypedOpt = False, showPackageErrors = False, configHash = Config.hash Config.default, kernelPackage = Nothing, localFingerprint = localFingerprint }
    in
    case outline of
        Outline.Pkg pkg ->
            Task.run (Task.map (\_ -> ()) (verifyPkg env outlineHash pkg))

        Outline.App app ->
            Task.run (Task.map (\_ -> ()) (verifyApp env outlineHash app))



-- ====== LOAD ======


{-| Returns the project details for the project at `root`, reusing the stored
`d.dat` (under `maybeBuildDir`) when it is still valid and regenerating it
otherwise.

Stored details are reused only when all of these hold: they can be decoded;
`elm.json` has the contents they were made from; they were made for the same path
(typed when `needsTypedOpt`, JavaScript otherwise) and with the same
`maybeKernelPackage`; the source fingerprints of the linked packages in `locals` are
unchanged; for the typed path, a `typed-artifacts.dat` exists for every package
of the solution; and, when `maybeConfigHash` is `Just`, it equals the stored
hash. With `Nothing` the configuration is not compared at all, and regenerated
details store the default configuration's hash.

The entries of the local modules are not compared with the module files here. A build
that was stopped, or one running at the same time, may have written other files than
the entries describe. The hashes in the entries tell when a file is read
(`withoutStale`).

Regenerating reads `elm.json`, solves the dependencies, brings into the package
cache the packages whose source is not there, builds those without cached
artifacts for the solved versions of their own dependencies, and writes `o.dat`,
`i.dat` and `d.dat` in the background, within `scope`. The fresh details have
no local modules. When `showPackageErrors` is set, a package's
compile errors are printed to stderr.

-}
load : Reporting.Style -> BW.Scope -> FilePath -> Maybe String -> Maybe String -> Maybe Pkg.Name -> Bool -> Bool -> List ( Pkg.Name, FilePath ) -> Registry.RegistryPolicy -> Task Never (Result Exit.Details Details)
load style scope root maybeBuildDir maybeConfigHash maybeKernelPackage needsTypedOpt showPackageErrors locals registryPolicy =
    File.readHashed (root ++ "/elm.json")
        |> Task.andThen (loadWithOutline style scope root maybeBuildDir maybeConfigHash maybeKernelPackage needsTypedOpt showPackageErrors locals registryPolicy)


{-| Continues `load` once `elm.json` is read, as its hash and its bytes, by reading
the stored details. If new details are made, it is from these bytes: a file read a
second time might have changed, and the details would then record the hash of
another outline than their own.
-}
loadWithOutline : Reporting.Style -> BW.Scope -> FilePath -> Maybe String -> Maybe String -> Maybe Pkg.Name -> Bool -> Bool -> List ( Pkg.Name, FilePath ) -> Registry.RegistryPolicy -> ( String, Bytes ) -> Task Never (Result Exit.Details Details)
loadWithOutline style scope root maybeBuildDir maybeConfigHash maybeKernelPackage needsTypedOpt showPackageErrors locals registryPolicy elmJson =
    File.readBinaryOfVersion detailsOfOtherVersion detailsDecoder (Stuff.detailsWithBuildDir root maybeBuildDir)
        |> Task.andThen (handleCachedDetails style scope root maybeBuildDir maybeConfigHash maybeKernelPackage needsTypedOpt showPackageErrors locals registryPolicy elmJson)


{-| Continues `load` with the stored details, if any, by computing the
fingerprint of the packages in `locals`.
-}
handleCachedDetails : Reporting.Style -> BW.Scope -> FilePath -> Maybe String -> Maybe String -> Maybe Pkg.Name -> Bool -> Bool -> List ( Pkg.Name, FilePath ) -> Registry.RegistryPolicy -> ( String, Bytes ) -> Maybe Details -> Task Never (Result Exit.Details Details)
handleCachedDetails style scope root maybeBuildDir maybeConfigHash maybeKernelPackage needsTypedOpt showPackageErrors locals registryPolicy elmJson maybeDetails =
    localPackagesFingerprint locals
        |> Task.andThen (handleCachedDetailsWithFingerprint style scope root maybeBuildDir maybeConfigHash maybeKernelPackage needsTypedOpt showPackageErrors locals registryPolicy elmJson maybeDetails)


{-| Returns the stored details if they are still valid, and regenerated details
otherwise, by the tests `load` describes.
-}
handleCachedDetailsWithFingerprint : Reporting.Style -> BW.Scope -> FilePath -> Maybe String -> Maybe String -> Maybe Pkg.Name -> Bool -> Bool -> List ( Pkg.Name, FilePath ) -> Registry.RegistryPolicy -> ( String, Bytes ) -> Maybe Details -> String -> Task Never (Result Exit.Details Details)
handleCachedDetailsWithFingerprint style scope root maybeBuildDir maybeConfigHash maybeKernelPackage needsTypedOpt showPackageErrors locals registryPolicy elmJson maybeDetails localFingerprint =
    let
        resolvedConfigHash : String
        resolvedConfigHash =
            Maybe.withDefault (Config.hash Config.default) maybeConfigHash

        regenerate : Task Never (Result Exit.Details Details)
        regenerate =
            generate style scope root maybeBuildDir resolvedConfigHash maybeKernelPackage localFingerprint needsTypedOpt showPackageErrors locals registryPolicy elmJson

        reuse : DetailsData -> Task Never (Result Exit.Details Details)
        reuse detailsData =
            Task.succeed (Ok (Details detailsData))
    in
    case maybeDetails of
        Nothing ->
            regenerate

        Just (Details detailsData) ->
            if detailsData.outlineHash /= Tuple.first elmJson then
                regenerate

            else if needsTypedOpt /= detailsData.hasTypedOpt then
                -- Details made for one path lack the other path's artifacts.
                regenerate

            else if configChanged maybeConfigHash detailsData.configHash then
                regenerate

            else if maybeKernelPackage /= detailsData.kernelPackage then
                -- The entries of the project's modules are for the package they belonged to.
                regenerate

            else if localFingerprint /= detailsData.localFingerprint then
                regenerate

            else if needsTypedOpt then
                -- The package cache can lose these files while d.dat stays valid.
                typedPackageArtifactsExist locals detailsData.deps
                    |> Task.andThen
                        (\allExist ->
                            if allExist then
                                reuse detailsData

                            else
                                regenerate
                        )

            else
                reuse detailsData


{-| Performs `work`, and again when it fails because module files are not those that
their entries describe. `staleIn` tells from the error which modules those are. The
modules named so far are given to `work`, which must forget their entries (`forget`), so
that they are compiled again. An error that names no further module is the result.

A build only finds out when it reads a file, which can be after it has compiled other
modules, since another build may replace a file at any time. A module that was compiled
again is in memory, and its file is not read.

-}
withoutStale : (x -> List ModuleName.Raw) -> (List ModuleName.Raw -> Task x a) -> Task x a
withoutStale staleIn work =
    let
        attempt : List ModuleName.Raw -> Task x a
        attempt forgotten =
            work forgotten
                |> Task.onError
                    (\problem ->
                        case List.filter (\name -> not (List.member name forgotten)) (staleIn problem) of
                            [] ->
                                Task.throw problem

                            stale ->
                                attempt (stale ++ forgotten)
                    )
    in
    attempt []


{-| Returns the details without the entries of the project modules `names`.
-}
forget : List ModuleName.Raw -> Details -> Details
forget names (Details detailsData) =
    Details { detailsData | locals = List.foldl Dict.remove detailsData.locals names }


{-| Returns whether the package cache holds a `typed-artifacts.dat` for every
package in `deps`. Only existence is checked.
-}
typedPackageArtifactsExist : List ( Pkg.Name, FilePath ) -> Dict Pkg.Name V.Version -> Task Never Bool
typedPackageArtifactsExist locals deps =
    Stuff.getPackageCache locals
        |> Task.andThen
            (\cache ->
                Utils.listTraverse
                    (\( pkg, vsn ) -> Utils.dirDoesFileExist (Stuff.typedPackageArtifacts cache pkg vsn))
                    (Dict.toList deps)
            )
        |> Task.map (List.all identity)


{-| Returns one string combining each local package's name with the fingerprint
of its source, as `Builder.File.fingerprintPackageSource` computes it, in
package-name order. It is stored in `d.dat` so that `load` regenerates the
details when the fingerprint of a local package's source changes.
-}
localPackagesFingerprint : List ( Pkg.Name, FilePath ) -> Task Never String
localPackagesFingerprint locals =
    locals
        |> List.sortBy (\( pkg, _ ) -> Pkg.toChars pkg)
        |> Utils.listTraverse
            (\( pkg, path ) ->
                File.fingerprintPackageSource path
                    |> Task.map (localPackageEntry pkg)
            )
        |> Task.map (String.join ";")


{-| Returns what `localPackagesFingerprint` has for one package.
-}
localPackageEntry : Pkg.Name -> String -> String
localPackageEntry pkg fingerprint =
    Pkg.toChars pkg ++ "=" ++ fingerprint


{-| Returns whether the configuration hash the caller supplied differs from the
stored one. With `Nothing` it is always `False`.
-}
configChanged : Maybe String -> String -> Bool
configChanged maybeConfigHash storedConfigHash =
    case maybeConfigHash of
        Just h ->
            h /= storedConfigHash

        Nothing ->
            False



-- ====== GENERATE ======


{-| Makes fresh details: decodes `elm.json`, given as its hash and its bytes, reads
the package registry, then verifies and builds the dependencies, reporting progress
in `style`.
-}
generate : Reporting.Style -> BW.Scope -> FilePath -> Maybe String -> String -> Maybe Pkg.Name -> String -> Bool -> Bool -> List ( Pkg.Name, FilePath ) -> Registry.RegistryPolicy -> ( String, Bytes ) -> Task Never (Result Exit.Details Details)
generate style scope root maybeBuildDir configHash maybeKernelPackage localFingerprint needsTypedOpt showPackageErrors locals registryPolicy ( outlineHash, elmJson ) =
    Reporting.trackDetails style
        (\key ->
            initEnv key scope root maybeBuildDir configHash maybeKernelPackage localFingerprint needsTypedOpt showPackageErrors locals registryPolicy (Utf8.decode elmJson)
                |> Task.andThen (verifyOutline outlineHash)
        )


{-| Verifies the dependencies of the outline in `result` as a package or an
application, passing an earlier failure through.
-}
verifyOutline : String -> Result Exit.Details ( Env, Outline.Outline ) -> Task Never (Result Exit.Details Details)
verifyOutline outlineHash result =
    case result of
        Err exit ->
            Task.succeed (Err exit)

        Ok ( env, outline ) ->
            case outline of
                Outline.Pkg pkg ->
                    Task.run (verifyPkg env outlineHash pkg)

                Outline.App app ->
                    Task.run (verifyApp env outlineHash app)



-- ====== ENV ======


{-| Everything that verifying and building the dependencies needs: where to
write, the package cache and registry, how to reach the network, and the
settings that go into the fresh details.
-}
type alias EnvData =
    { key : Reporting.DKey
    , scope : BW.Scope
    , root : FilePath
    , maybeBuildDir : Maybe String
    , cache : Stuff.PackageCache
    , manager : Http.Manager
    , connection : Solver.Connection
    , registry : Registry.Registry
    , needsTypedOpt : Bool
    , showPackageErrors : Bool
    , configHash : String
    , kernelPackage : Maybe Pkg.Name
    , localFingerprint : String
    }


{-| The environment for verifying and building dependencies (see `EnvData`).
-}
type Env
    = Env EnvData


{-| Returns the environment and the project's outline, reading the package
registry on a forked thread while `elmJson`, the text of `elm.json`, is decoded and
checked.
-}
initEnv : Reporting.DKey -> BW.Scope -> FilePath -> Maybe String -> String -> Maybe Pkg.Name -> String -> Bool -> Bool -> List ( Pkg.Name, FilePath ) -> Registry.RegistryPolicy -> String -> Task Never (Result Exit.Details ( Env, Outline.Outline ))
initEnv key scope root maybeBuildDir configHash maybeKernelPackage localFingerprint needsTypedOpt showPackageErrors locals registryPolicy elmJson =
    fork resultRegistryProblemEnvEncoder (Solver.initEnv registryPolicy locals)
        |> Task.andThen (initEnvWithMVar key scope root maybeBuildDir configHash maybeKernelPackage localFingerprint needsTypedOpt showPackageErrors elmJson)


{-| Makes the project's outline from the text of `elm.json` and then combines it with
the registry result that `mvar` will hold.
-}
initEnvWithMVar : Reporting.DKey -> BW.Scope -> FilePath -> Maybe String -> String -> Maybe Pkg.Name -> String -> Bool -> Bool -> String -> MVar (Result Exit.RegistryProblem Solver.Env) -> Task Never (Result Exit.Details ( Env, Outline.Outline ))
initEnvWithMVar key scope root maybeBuildDir configHash maybeKernelPackage localFingerprint needsTypedOpt showPackageErrors elmJson mvar =
    Outline.parseAndValidateOutline root elmJson
        |> Task.andThen (handleOutlineForEnv key scope root maybeBuildDir configHash maybeKernelPackage localFingerprint needsTypedOpt showPackageErrors mvar)


{-| Waits for the registry result in `mvar` and combines it with the outline that
was made, or returns the outline's problem without waiting.
-}
handleOutlineForEnv : Reporting.DKey -> BW.Scope -> FilePath -> Maybe String -> String -> Maybe Pkg.Name -> String -> Bool -> Bool -> MVar (Result Exit.RegistryProblem Solver.Env) -> Result Exit.Outline Outline.Outline -> Task Never (Result Exit.Details ( Env, Outline.Outline ))
handleOutlineForEnv key scope root maybeBuildDir configHash maybeKernelPackage localFingerprint needsTypedOpt showPackageErrors mvar eitherOutline =
    case eitherOutline of
        Err problem ->
            Task.succeed (Err (Exit.DetailsBadOutline problem))

        Ok outline ->
            Utils.readMVar resultRegistryProblemEnvDecoder mvar
                |> Task.map (combineEnvAndOutline key scope root maybeBuildDir configHash maybeKernelPackage localFingerprint needsTypedOpt showPackageErrors outline)


{-| Builds the environment from the solver environment and the settings, or
returns the registry problem that kept the solver environment from being made.
-}
combineEnvAndOutline : Reporting.DKey -> BW.Scope -> FilePath -> Maybe String -> String -> Maybe Pkg.Name -> String -> Bool -> Bool -> Outline.Outline -> Result Exit.RegistryProblem Solver.Env -> Result Exit.Details ( Env, Outline.Outline )
combineEnvAndOutline key scope root maybeBuildDir configHash maybeKernelPackage localFingerprint needsTypedOpt showPackageErrors outline maybeEnv =
    case maybeEnv of
        Err problem ->
            Err (Exit.DetailsCannotGetRegistry problem)

        Ok (Solver.Env env) ->
            Ok ( Env { key = key, scope = scope, root = root, maybeBuildDir = maybeBuildDir, cache = env.cache, manager = env.manager, connection = env.connection, registry = env.registry, needsTypedOpt = needsTypedOpt, showPackageErrors = showPackageErrors, configHash = configHash, kernelPackage = maybeKernelPackage, localFingerprint = localFingerprint }, outline )



-- ====== VERIFY PROJECT ======


{-| Verifies a package's dependencies: checks the supported Elm version, solves
its dependencies and test dependencies together, and builds them. Only the
dependencies (not the test dependencies) count as direct.

A package listed in both sets is reported as hand-edited dependencies.

-}
verifyPkg : Env -> String -> Outline.PkgOutline -> Task Exit.Details Details
verifyPkg env outlineHash (Outline.PkgOutline pkgData) =
    if Con.goodElm pkgData.elm then
        union noDups pkgData.deps pkgData.testDeps
            |> Task.andThen (verifyConstraints env)
            |> Task.andThen
                (\solution ->
                    let
                        exposedList : List ModuleName.Raw
                        exposedList =
                            Outline.flattenExposed pkgData.exposed

                        exactDeps : Dict Pkg.Name V.Version
                        exactDeps =
                            Dict.map (\_ (Solver.Details v _) -> v) solution
                    in
                    verifyDependencies env outlineHash (ValidPkg pkgData.name exposedList exactDeps) solution pkgData.deps
                )

    else
        Task.throw (Exit.DetailsBadElmInPkg pkgData.elm)


{-| Verifies an application's dependencies: checks the supported Elm version,
solves with every listed version pinned exactly, and builds them. Only
`depsDirect` counts as direct, so test dependencies' modules are not foreign
modules of the project.

Hand-edited dependencies are reported when the solution has a different number
of packages from the listed ones, or the sets overlap as `checkAppDeps`
forbids.

-}
verifyApp : Env -> String -> Outline.AppOutline -> Task Exit.Details Details
verifyApp env outlineHash ((Outline.AppOutline appData) as outline) =
    if V.isSupportedElm appData.elm then
        checkAppDeps outline
            |> Task.andThen
                (\stated ->
                    verifyConstraints env (Dict.map (\_ -> Con.exactly) stated)
                        |> Task.andThen
                            (\actual ->
                                if Dict.size stated == Dict.size actual then
                                    verifyDependencies env outlineHash (ValidApp appData.srcDirs) actual appData.depsDirect

                                else
                                    Task.throw Exit.DetailsHandEditedDependencies
                            )
                )

    else
        Task.throw (Exit.DetailsBadElmInAppOutline appData.elm)


{-| Returns every package an application lists, with its version, from all four
dependency sets.

A package may appear in both the indirect and the test-direct sets only with
the same version; any other overlap fails as hand-edited dependencies.

-}
checkAppDeps : Outline.AppOutline -> Task Exit.Details (Dict Pkg.Name V.Version)
checkAppDeps (Outline.AppOutline appData) =
    union allowEqualDups appData.depsIndirect appData.testDirect
        |> Task.andThen
            (\x ->
                union noDups appData.depsDirect appData.testIndirect
                    |> Task.andThen (\y -> union noDups x y)
            )



-- ====== VERIFY CONSTRAINTS ======


{-| Returns a solution for `constraints`, or the reason none was found.

A general no-solution is reported as a missing bundled package instead when
one of the bundled packages could not be resolved at all (see
`bundledPackagesUnresolvable`).

-}
verifyConstraints : Env -> Dict Pkg.Name Con.Constraint -> Task Exit.Details (Dict Pkg.Name Solver.Details)
verifyConstraints (Env envData) constraints =
    Task.io (Solver.verify envData.cache envData.connection envData.registry constraints)
        |> Task.andThen
            (\result ->
                case result of
                    Solver.SolverOk details ->
                        Task.succeed details

                    Solver.NoSolution ->
                        case bundledPackagesUnresolvable envData constraints of
                            pkg :: _ ->
                                Task.io (Stuff.bundledPackagePath pkg)
                                    |> Task.andThen
                                        (\maybePath ->
                                            Task.throw (Exit.DetailsBundledKernelMissing pkg (Maybe.withDefault "" maybePath))
                                        )

                            [] ->
                                Task.throw Exit.DetailsNoSolution

                    Solver.NoOfflineSolution ->
                        Task.throw Exit.DetailsNoOfflineSolution

                    Solver.SolverErr exit ->
                        Task.throw (Exit.DetailsSolverProblem exit)
            )


{-| Returns the bundled packages (`Builder.Stuff.bundledPackages`, in that order)
that are among `constraints`, are not registered as local packages, and are
absent from the registry. `verifyConstraints` reports the first such package as
`DetailsBundledKernelMissing` instead of a general no-solution.
-}
bundledPackagesUnresolvable : EnvData -> Dict Pkg.Name Con.Constraint -> List Pkg.Name
bundledPackagesUnresolvable envData constraints =
    Stuff.bundledPackages
        |> List.map Tuple.first
        |> List.filter
            (\pkg ->
                Dict.member pkg constraints
                    && not (Stuff.isLocalPackage envData.cache pkg)
                    && (case Registry.getVersions pkg envData.registry of
                            Nothing ->
                                True

                            Just _ ->
                                False
                       )
            )



-- ====== UNION ======


{-| Returns the union of two dependency dictionaries, using `tieBreaker` to
decide, or fail, where both have a package.
-}
union : (comparable -> v -> v -> Task Exit.Details v) -> Dict comparable v -> Dict comparable v -> Task Exit.Details (Dict comparable v)
union tieBreaker deps1 deps2 =
    Dict.merge
        (\k dep -> Task.map (Dict.insert k dep))
        (\k dep1 dep2 acc ->
            tieBreaker k dep1 dep2
                |> Task.andThen (\v -> Task.map (Dict.insert k v) acc)
        )
        (\k dep -> Task.map (Dict.insert k dep))
        deps1
        deps2
        (Task.succeed Dict.empty)


{-| Fails as hand-edited dependencies. As the tie-breaker of `union` it refuses a
package that is listed twice.
-}
noDups : k -> v -> v -> Task Exit.Details v
noDups _ _ _ =
    Task.throw Exit.DetailsHandEditedDependencies


{-| Returns the version of a package listed twice if both versions are equal, and
fails as hand-edited dependencies otherwise. It is a tie-breaker for `union`.
-}
allowEqualDups : k -> v -> v -> Task Exit.Details v
allowEqualDups _ v1 v2 =
    if v1 == v2 then
        Task.succeed v1

    else
        Task.throw Exit.DetailsHandEditedDependencies



-- ====== FORK ======


{-| Runs `work` on a forked thread and returns at once an MVar that receives its
result. `encoder` is an argument of `Utils.Main.putMVar`, which does not use it.
-}
fork : (a -> Bytes.Encode.Encoder) -> Task Never a -> Task Never (MVar a)
fork encoder work =
    Utils.newEmptyMVar
        |> Task.andThen
            (\mvar ->
                Utils.forkIO (Task.andThen (Utils.putMVar encoder mvar) work)
                    |> Task.map (\_ -> mvar)
            )



-- ====== VERIFY DEPENDENCIES ======


{-| Verifies every package in `solution` in parallel and, if all succeed, builds
and writes the fresh details (see `writeVerifiedArtifacts`). `directDeps`
names the direct dependencies; only its keys are used.
-}
verifyDependencies : Env -> String -> ValidOutline -> Dict Pkg.Name Solver.Details -> Dict Pkg.Name a -> Task Exit.Details Details
verifyDependencies ((Env envData) as env) outlineHash outline solution directDeps =
    let
        depVersions : Dict Pkg.Name V.Version
        depVersions =
            Dict.map (\_ (Solver.Details v _) -> v) solution
    in
    Task.eio identity
        (Reporting.report envData.key (Reporting.DStart (Dict.size solution))
            |> Task.andThen (\_ -> Utils.newEmptyMVar)
            |> Task.andThen (verifyAllDeps env solution)
            |> Task.andThen
                (\deps ->
                    copiedFingerprint env depVersions
                        |> Task.andThen (\localFingerprint -> finalizeDependencies envData.scope envData.root envData.maybeBuildDir envData.configHash envData.kernelPackage localFingerprint envData.needsTypedOpt outlineHash outline directDeps depVersions deps)
                )
        )


{-| Returns what the details may record as the fingerprint of the local packages:
the one taken before they were copied, if the copy of each package in
`depVersions` has the fingerprint its source had then, and otherwise `"changed"`.

A copy has another one when its source was edited while it was copied, and the
details are then made from what no fingerprint describes. If they recorded the
first one, taking the edit back would make them look valid, and a build that
reuses details does not look at the copies. `"changed"` makes the next build make
the details, and the copy, again.

-}
copiedFingerprint : Env -> Dict Pkg.Name V.Version -> Task Never String
copiedFingerprint (Env envData) depVersions =
    let
        isExact : ( Pkg.Name, V.Version ) -> Task Never Bool
        isExact ( pkg, vsn ) =
            case Stuff.localPackageFingerprint envData.cache pkg of
                Just fingerprint ->
                    if List.member (localPackageEntry pkg fingerprint) (String.split ";" envData.localFingerprint) then
                        isLocalCopyFresh (Stuff.package envData.cache pkg vsn) fingerprint

                    else
                        Task.succeed False

                Nothing ->
                    Task.succeed True
    in
    Utils.listTraverse isExact (Dict.toList depVersions)
        |> Task.map
            (\exact ->
                if List.all identity exact then
                    envData.localFingerprint

                else
                    "changed"
            )


{-| Starts one thread per package in `solution` to verify it, publishes every
package's result MVar in `mvar` so that each package's build can wait on its
own dependencies, and returns all the results.
-}
verifyAllDeps : Env -> Dict Pkg.Name Solver.Details -> MVar (Dict Pkg.Name (MVar Dep)) -> Task Never (Dict Pkg.Name Dep)
verifyAllDeps ((Env envData) as env) solution mvar =
    Stuff.withRegistryLock envData.cache
        (Utils.dictTraverseWithKey (\k v -> fork depEncoder (verifyDep env mvar solution k v)) solution)
        |> Task.andThen
            (\mvars ->
                Utils.putMVar dictNameMVarDepEncoder mvar mvars
                    |> Task.andThen (\_ -> Utils.dictTraverse (Utils.readMVar depDecoder) mvars)
            )


{-| Returns the fresh details if every package was verified, and otherwise every
package problem found. A package that failed only because one of its
dependencies did is not reported itself.
-}
finalizeDependencies : BW.Scope -> FilePath -> Maybe String -> String -> Maybe Pkg.Name -> String -> Bool -> String -> ValidOutline -> Dict Pkg.Name a -> Dict Pkg.Name V.Version -> Dict Pkg.Name Dep -> Task Never (Result Exit.Details Details)
finalizeDependencies scope root maybeBuildDir configHash maybeKernelPackage localFingerprint needsTypedOpt outlineHash outline directDeps depVersions deps =
    case Utils.dictSequenceResult deps of
        Err _ ->
            Stuff.getElmHome
                |> Task.map
                    (\home ->
                        Err
                            (Exit.DetailsBadDeps home
                                (List.filterMap identity (Utils.eitherLefts (Dict.values deps)))
                            )
                    )

        Ok artifacts ->
            writeVerifiedArtifacts scope root maybeBuildDir configHash maybeKernelPackage localFingerprint needsTypedOpt outlineHash outline directDeps artifacts depVersions


{-| Builds fresh details from the verified packages and writes `o.dat`, `i.dat`
and `d.dat` through the background writer.

The fresh details have no local modules. Their interfaces are those of all the
packages, reduced to types for packages outside `directDeps`,
and their foreign modules come only from `directDeps`.

-}
writeVerifiedArtifacts :
    BW.Scope
    -> FilePath
    -> Maybe String
    -> String
    -> Maybe Pkg.Name
    -> String
    -> Bool
    -> String
    -> ValidOutline
    -> Dict Pkg.Name a
    -> Dict Pkg.Name Artifacts
    -> Dict Pkg.Name V.Version
    -> Task Never (Result Exit.Details Details)
writeVerifiedArtifacts scope root maybeBuildDir configHash maybeKernelPackage localFingerprint needsTypedOpt outlineHash outline directDeps artifacts depVersions =
    let
        objs : Opt.GlobalGraph
        objs =
            Dict.foldr (\_ -> addObjects) Opt.empty artifacts

        ifaces : Interfaces
        ifaces =
            Dict.foldr (addInterfaces directDeps) EveryDict.empty artifacts

        foreigns : Dict ModuleName.Raw Foreign
        foreigns =
            Dict.map (\_ -> OneOrMore.destruct Foreign) (Dict.foldr gatherForeigns Dict.empty (Dict.filter (\k _ -> Dict.member k directDeps) artifacts))

        details : Details
        details =
            Details
                { outlineHash = outlineHash
                , outline = outline
                , locals = Dict.empty
                , foreigns = foreigns
                , extras = { interfaces = ifaces, objects = objs }
                , deps = depVersions
                , hasTypedOpt = needsTypedOpt
                , configHash = configHash
                , kernelPackage = maybeKernelPackage
                , localFingerprint = localFingerprint
                }
    in
    BW.writeBinary Opt.globalGraphEncoder scope (Stuff.objectsWithBuildDir root maybeBuildDir) objs
        |> Task.andThen (\_ -> BW.writeBinary interfacesEncoder scope (Stuff.interfacesWithBuildDir root maybeBuildDir) ifaces)
        |> Task.andThen (\_ -> BW.writeBinary detailsEncoder scope (Stuff.detailsWithBuildDir root maybeBuildDir) details)
        |> Task.map (\_ -> Ok details)


{-| Merges one package's object graph into `graph`.
-}
addObjects : Artifacts -> Opt.GlobalGraph -> Opt.GlobalGraph
addObjects (Artifacts _ objs) graph =
    GA.addOptGlobalGraph objs graph


{-| Adds a package's module interfaces, keyed by canonical name, reducing every
one to its types when the package is not in `directDeps`.
-}
addInterfaces : Dict Pkg.Name a -> Pkg.Name -> Artifacts -> Interfaces -> Interfaces
addInterfaces directDeps pkg (Artifacts ifaces _) dependencyInterfaces =
    EveryDict.union
        dependencyInterfaces
        (EveryDict.fromList ModuleName.toComparableCanonical
            (List.map (Tuple.mapFirst (ModuleName.Canonical pkg))
                (Dict.toList
                    (if Dict.member pkg directDeps then
                        ifaces

                     else
                        Dict.map (\_ -> I.privatize) ifaces
                    )
                )
            )
        )


{-| Adds a package's exposed modules to a map from module name to the packages
that expose it.
-}
gatherForeigns : Pkg.Name -> Artifacts -> Dict ModuleName.Raw (OneOrMore.OneOrMore Pkg.Name) -> Dict ModuleName.Raw (OneOrMore.OneOrMore Pkg.Name)
gatherForeigns pkg (Artifacts ifaces _) foreigns =
    let
        isPublic : I.DependencyInterface -> Maybe (OneOrMore.OneOrMore Pkg.Name)
        isPublic di =
            case di of
                I.Public _ ->
                    Just (OneOrMore.one pkg)

                I.Private _ _ _ ->
                    Nothing
    in
    stdUnionWith OneOrMore.more foreigns (stdMapMaybe isPublic ifaces)



-- ====== VERIFY DEPENDENCY ======


{-| What building one package yields for the project: its modules' interfaces
(whole for exposed modules, reduced to types otherwise) and its object graph,
which is empty when the package was built for the typed path.
-}
type Artifacts
    = Artifacts (Dict ModuleName.Raw I.DependencyInterface) Opt.GlobalGraph


{-| The outcome of verifying one package. `Err Nothing` means it could not be
built because one of its own dependencies failed, which is reported for that
dependency instead.

This is a name for `Result`, not a new type.

-}
type alias Dep =
    Result (Maybe Exit.DetailsBadDep) Artifacts


{-| What verifying one package needs. `fingerprint` is the solved version of each
of the package's own direct dependencies.
-}
type alias VerifyDepContext =
    { key : Reporting.DKey
    , cache : Stuff.PackageCache
    , manager : Http.Manager
    , depsMVar : MVar (Dict Pkg.Name (MVar Dep))
    , pkg : Pkg.Name
    , vsn : V.Version
    , details : Solver.Details
    , fingerprint : Dict Pkg.Name V.Version
    , needsTypedOpt : Bool
    , showPackageErrors : Bool
    }


{-| Verifies one package of the solution. A linked local package is copied into
the package cache if its copy there is not up to date, and any other package is
downloaded unless the cache holds its `src/` directory. The package is then
built, unless its cached artifacts are reused.
-}
verifyDep : Env -> MVar (Dict Pkg.Name (MVar Dep)) -> Dict Pkg.Name Solver.Details -> Pkg.Name -> Solver.Details -> Task Never Dep
verifyDep (Env envData) depsMVar solution pkg ((Solver.Details vsn directDeps) as details) =
    let
        fingerprint : Dict Pkg.Name V.Version
        fingerprint =
            Utils.dictIntersectionWith (\(Solver.Details v _) _ -> v) solution directDeps

        ctx : VerifyDepContext
        ctx =
            { key = envData.key, cache = envData.cache, manager = envData.manager, depsMVar = depsMVar, pkg = pkg, vsn = vsn, details = details, fingerprint = fingerprint, needsTypedOpt = envData.needsTypedOpt, showPackageErrors = envData.showPackageErrors }
    in
    Utils.dirDoesDirectoryExist (Stuff.package envData.cache pkg vsn ++ "/src")
        |> Task.andThen (handleDepExistence ctx)


{-| Chooses how to verify a package, given whether the cache holds its `src/`
directory. A local package goes to `seedLocalPackage` in either case.
-}
handleDepExistence : VerifyDepContext -> Bool -> Task Never Dep
handleDepExistence ctx exists =
    if Stuff.isLocalPackage ctx.cache ctx.pkg then
        seedLocalPackage ctx

    else if exists then
        handleCachedDep ctx

    else
        downloadAndBuildDep ctx


{-| Seeds (or refreshes) a locally linked package in the cache, then verifies it
as a cached package. The directory the package is linked to is the _seed_. Its
source is copied into the cache directory
(`Builder.File.copyPackageSource`), and the package is built there like any
other cached dependency, so `artifacts.dat`, `typed-artifacts.dat` and
`docs.json` land in the package cache, not in the seed. A seed with no `src/`
directory is reported as a local package that was not found.

The cache directory's name carries the seed's source fingerprint
(`Builder.Stuff.package`), so a seed whose fingerprint has changed gets a new
directory, and the old one is left for any build that is reading it. Concurrent
builds are not locked out (`Utils.Main.lockWithFileLock` takes no lock), so the
copy is made in a directory of its own and renamed into place when it is
complete (`Utils.Main.dirPublishDirectory`); when two builds make the same copy,
the first one to finish is kept.

`eco-local-fingerprint` in the copy holds the fingerprint of the copy itself. It
differs from the one in the name when the seed was edited during the copying, also
if the edit was taken back. This build uses such a copy, but its details do not
count as made from the seed (`copiedFingerprint`), and a later build whose seed has
the fingerprint in the name replaces it. Making a copy also removes the package's
other copies that were made more than 30 days before it.

-}
seedLocalPackage : VerifyDepContext -> Task Never Dep
seedLocalPackage ctx =
    case Stuff.localPackageSource ctx.cache ctx.pkg of
        Just source ->
            Utils.dirDoesDirectoryExist (source ++ "/src")
                |> Task.andThen
                    (\sourceExists ->
                        if sourceExists then
                            fillLocalPackageIfMissing ctx source
                                |> Task.andThen (\_ -> handleCachedDep ctx)

                        else
                            Task.succeed (Err (Just (Exit.BD_LocalPackageNotFound ctx.pkg)))
                    )

        Nothing ->
            Task.succeed (Err (Just (Exit.BD_LocalPackageNotFound ctx.pkg)))


{-| Copies `source` into the cache directory of a local package, unless
`isLocalCopyFresh` accepts the copy there (see `seedLocalPackage`).
-}
fillLocalPackageIfMissing : VerifyDepContext -> FilePath -> Task Never ()
fillLocalPackageIfMissing ctx source =
    let
        cacheDir : FilePath
        cacheDir =
            Stuff.package ctx.cache ctx.pkg ctx.vsn

        fingerprint : String
        fingerprint =
            Maybe.withDefault "" (Stuff.localPackageFingerprint ctx.cache ctx.pkg)

        fill : FilePath -> Task Never ()
        fill copy =
            File.copyPackageSource source copy
                |> Task.andThen (\_ -> File.fingerprintPackageSource copy)
                |> Task.andThen (File.writeUtf8 (localFingerprintPath copy))
    in
    isLocalCopyFresh cacheDir fingerprint
        |> Task.andThen
            (\fresh ->
                if fresh then
                    Task.succeed ()

                else
                    removeStaleLocalCopy cacheDir fingerprint
                        |> Task.andThen (\_ -> Utils.dirPublishDirectory cacheDir fill)
                        |> Task.andThen (\_ -> removeOldLocalCopies (Stuff.packageVersionsDir ctx.cache ctx.pkg) cacheDir)
            )


{-| Removes the copy at `cacheDir` if there is one with another fingerprint than
`fingerprint`, as there is when the seed was edited while it was copied.
A directory without an `eco-local-fingerprint` file is left alone, and so is a
copy that has the right fingerprint, which another build may just have made.
-}
removeStaleLocalCopy : FilePath -> String -> Task Never ()
removeStaleLocalCopy cacheDir fingerprint =
    File.exists (localFingerprintPath cacheDir)
        |> Task.andThen
            (\isCopy ->
                if isCopy then
                    File.readUtf8 (localFingerprintPath cacheDir)
                        |> Task.andThen
                            (\stored ->
                                if String.trim stored == fingerprint then
                                    Task.succeed ()

                                else
                                    Utils.dirRemoveDirectoryRecursiveIfExists cacheDir
                            )

                else
                    Task.succeed ()
            )


{-| Removes the copies of a local package under `versionsDir` that were made more
than 30 days before the one at `cacheDir`, so that editing a linked package does
not fill the disk. A copy is a directory holding an `eco-local-fingerprint`
file, which a downloaded package's has not, and that file's modification time
says when it was made. A directory with `.tmp-` in its name is a copy that is
not finished, and its own modification time is used. Nothing checks whether
another build is still using a copy that is removed.
-}
removeOldLocalCopies : FilePath -> FilePath -> Task Never ()
removeOldLocalCopies versionsDir cacheDir =
    let
        maxAge : Int
        maxAge =
            30 * 24 * 60 * 60 * 1000

        removeIfOld : Int -> FilePath -> Task Never ()
        removeIfOld now copy =
            let
                dated : FilePath
                dated =
                    if String.contains ".tmp-" copy then
                        copy

                    else
                        localFingerprintPath copy
            in
            Utils.dirModifiedBefore (now - maxAge) dated
                |> Task.andThen
                    (\old ->
                        if old then
                            Utils.dirRemoveDirectoryRecursiveIfExists copy

                        else
                            Task.succeed ()
                    )
    in
    Task.map2 Tuple.pair
        (Utils.dirGetModificationTime (localFingerprintPath cacheDir))
        (Utils.dirListDirectory versionsDir)
        |> Task.andThen
            (\( now, names ) ->
                Utils.mapM_ (\name -> removeIfOld (Time.posixToMillis now) (Utils.fpCombine versionsDir name)) names
            )


{-| Returns whether the cache copy at `cacheDir` is of a seed with fingerprint
`fingerprint`: its `src/` exists and its stored fingerprint, with surrounding
whitespace trimmed, matches.
-}
isLocalCopyFresh : FilePath -> String -> Task Never Bool
isLocalCopyFresh cacheDir fingerprint =
    Utils.dirDoesDirectoryExist (cacheDir ++ "/src")
        |> Task.andThen
            (\srcExists ->
                if srcExists then
                    File.exists (localFingerprintPath cacheDir)
                        |> Task.andThen
                            (\fpExists ->
                                if fpExists then
                                    File.readUtf8 (localFingerprintPath cacheDir)
                                        |> Task.map (\stored -> String.trim stored == fingerprint)

                                else
                                    Task.succeed False
                            )

                else
                    Task.succeed False
            )


{-| Returns the path of the file holding the fingerprint of a local package's copy,
in its cache directory.
-}
localFingerprintPath : FilePath -> FilePath
localFingerprintPath cacheDir =
    cacheDir ++ "/eco-local-fingerprint"


{-| Reports a package as found in the cache and checks its cached artifacts.
-}
handleCachedDep : VerifyDepContext -> Task Never Dep
handleCachedDep ctx =
    Reporting.report ctx.key Reporting.DCached
        |> Task.andThen (\_ -> checkArtifactCache ctx)


{-| Reads the package's cached artifacts for the requested path
(`typed-artifacts.dat` when typed, `artifacts.dat` otherwise) and reuses or
rebuilds them.
-}
checkArtifactCache : VerifyDepContext -> Task Never Dep
checkArtifactCache ctx =
    if ctx.needsTypedOpt then
        File.readBinaryOfVersion typedArtifactsOfOtherVersion typedArtifactCacheDecoder (Stuff.typedPackageArtifacts ctx.cache ctx.pkg ctx.vsn)
            |> Task.andThen (handleTypedArtifactCache ctx)

    else
        File.readBinaryOfVersion artifactsOfOtherVersion artifactCacheDecoder (Stuff.package ctx.cache ctx.pkg ctx.vsn ++ "/artifacts.dat")
            |> Task.andThen (handleArtifactCache ctx)


{-| Reuses a package's `artifacts.dat` when it lists the package's fingerprint in
this solution, and builds the package otherwise, keeping the fingerprints
already listed.
-}
handleArtifactCache : VerifyDepContext -> Maybe ArtifactCache -> Task Never Dep
handleArtifactCache ctx maybeCache =
    case maybeCache of
        Nothing ->
            build ctx.key ctx.cache ctx.depsMVar ctx.pkg ctx.details ctx.fingerprint EverySet.empty ctx.needsTypedOpt ctx.showPackageErrors

        Just (ArtifactCache fingerprints artifacts) ->
            if EverySet.member toComparableFingerprint ctx.fingerprint fingerprints then
                Task.map (\_ -> Ok artifacts) (Reporting.report ctx.key Reporting.DBuilt)

            else
                build ctx.key ctx.cache ctx.depsMVar ctx.pkg ctx.details ctx.fingerprint fingerprints ctx.needsTypedOpt ctx.showPackageErrors


{-| Reuses a package's `typed-artifacts.dat` when it lists the package's
fingerprint in this solution, and builds the package otherwise, keeping the
fingerprints already listed. The object graph in the returned `Artifacts` is
empty, because the typed path loads typed objects with `loadTypedObjects`
instead.
-}
handleTypedArtifactCache : VerifyDepContext -> Maybe TypedArtifactCache -> Task Never Dep
handleTypedArtifactCache ctx maybeCache =
    case maybeCache of
        Nothing ->
            build ctx.key ctx.cache ctx.depsMVar ctx.pkg ctx.details ctx.fingerprint EverySet.empty ctx.needsTypedOpt ctx.showPackageErrors

        Just (TypedArtifactCache fingerprints ifaces _ _) ->
            if EverySet.member toComparableFingerprint ctx.fingerprint fingerprints then
                Task.map (\_ -> Ok (Artifacts ifaces Opt.empty)) (Reporting.report ctx.key Reporting.DBuilt)

            else
                build ctx.key ctx.cache ctx.depsMVar ctx.pkg ctx.details ctx.fingerprint fingerprints ctx.needsTypedOpt ctx.showPackageErrors


{-| Reports a package as requested, then downloads and builds it.
-}
downloadAndBuildDep : VerifyDepContext -> Task Never Dep
downloadAndBuildDep ctx =
    Reporting.report ctx.key Reporting.DRequested
        |> Task.andThen (\_ -> downloadAndHandleResult ctx)


{-| Downloads a package into the cache and continues with the result.
-}
downloadAndHandleResult : VerifyDepContext -> Task Never Dep
downloadAndHandleResult ctx =
    downloadPackage ctx.cache ctx.manager ctx.pkg ctx.vsn
        |> Task.andThen (handleDownloadResult ctx)


{-| Builds a package after a successful download, or reports the download
failure.
-}
handleDownloadResult : VerifyDepContext -> Result Exit.PackageProblem () -> Task Never Dep
handleDownloadResult ctx result =
    case result of
        Err problem ->
            Reporting.report ctx.key (Reporting.DFailed ctx.pkg ctx.vsn)
                |> Task.map (\_ -> Err (Just (Exit.BD_BadDownload ctx.pkg ctx.vsn problem)))

        Ok () ->
            Reporting.report ctx.key (Reporting.DReceived ctx.pkg ctx.vsn)
                |> Task.andThen (\_ -> build ctx.key ctx.cache ctx.depsMVar ctx.pkg ctx.details ctx.fingerprint EverySet.empty ctx.needsTypedOpt ctx.showPackageErrors)



-- ====== ARTIFACT CACHE ======


{-| The contents of a package's `artifacts.dat`: the fingerprints the stored
artifacts may be reused for, and the artifacts. There can be several
fingerprints because building the package again adds the new one to those
already listed, while the artifacts are those of the last build.
-}
type ArtifactCache
    = ArtifactCache (EverySet (List ( ( String, String ), ( Int, Int, Int ) )) Fingerprint) Artifacts


{-| The contents of a package's `typed-artifacts.dat`: the fingerprints the
stored artifacts may be reused for, as in `ArtifactCache`, the interfaces, the
typed object graph and the global type environment. It has fingerprints and
interfaces of its own because building a package for the typed path does not
write `artifacts.dat`.
-}
type TypedArtifactCache
    = TypedArtifactCache (EverySet (List ( ( String, String ), ( Int, Int, Int ) )) Fingerprint) (Dict ModuleName.Raw I.DependencyInterface) (TOpt.GlobalGraph Name) TypeEnv.GlobalTypeEnv


{-| The exact version of each of a package's direct dependencies, as one build of
the package was compiled against them. Cached artifacts are reused only for a
fingerprint they record.
-}
type alias Fingerprint =
    Dict Pkg.Name V.Version


{-| Returns a comparable form of a fingerprint, for keeping fingerprints in a
set.
-}
toComparableFingerprint : Fingerprint -> List ( ( String, String ), ( Int, Int, Int ) )
toComparableFingerprint fingerprint =
    Dict.toList fingerprint
        |> List.map (Tuple.mapSecond V.toComparable)



-- ====== BUILD ======


{-| What building one package needs. `fingerprint` is the set of dependency
versions this build is against, and `fingerprints` the ones the cached
artifacts already list.
-}
type alias BuildContext =
    { key : Reporting.DKey
    , cache : Stuff.PackageCache
    , pkg : Pkg.Name
    , vsn : V.Version
    , fingerprint : Fingerprint
    , fingerprints : EverySet (List ( ( String, String ), ( Int, Int, Int ) )) Fingerprint
    , needsTypedOpt : Bool
    , showPackageErrors : Bool
    }


{-| Builds a package from the cache: reads its `elm.json`, waits for its own
dependencies, crawls and compiles its modules, and writes its artifacts. An
`elm.json` that `Builder.Elm.Outline.read` returns a problem for, or that
describes an application, makes the build broken.
-}
build :
    Reporting.DKey
    -> Stuff.PackageCache
    -> MVar (Dict Pkg.Name (MVar Dep))
    -> Pkg.Name
    -> Solver.Details
    -> Fingerprint
    -> EverySet (List ( ( String, String ), ( Int, Int, Int ) )) Fingerprint
    -> Bool
    -> Bool
    -> Task Never Dep
build key cache depsMVar pkg (Solver.Details vsn _) f fs needsTypedOpt showPackageErrors =
    let
        ctx : BuildContext
        ctx =
            { key = key, cache = cache, pkg = pkg, vsn = vsn, fingerprint = f, fingerprints = fs, needsTypedOpt = needsTypedOpt, showPackageErrors = showPackageErrors }
    in
    Outline.read (Stuff.package cache pkg vsn)
        |> Task.andThen
            (\eitherOutline ->
                case eitherOutline of
                    Err _ ->
                        reportBuildBroken ctx

                    Ok (Outline.App _) ->
                        reportBuildBroken ctx

                    Ok (Outline.Pkg (Outline.PkgOutline pkgData)) ->
                        buildPackage ctx depsMVar pkgData.exposed pkgData.deps
            )


{-| Reports a package as broken and returns the failure for it.
-}
reportBuildBroken : BuildContext -> Task Never Dep
reportBuildBroken { key, pkg, vsn, fingerprint } =
    Reporting.report key Reporting.DBroken
        |> Task.map (\_ -> Err (Just (Exit.BD_BadBuild pkg vsn fingerprint)))


{-| Waits for the results of the package's own dependencies (`deps`) and builds
the package with them.
-}
buildPackage : BuildContext -> MVar (Dict Pkg.Name (MVar Dep)) -> Outline.Exposed -> Dict Pkg.Name Con.Constraint -> Task Never Dep
buildPackage ctx depsMVar exposed deps =
    Utils.readMVar dictPkgNameMVarDepDecoder depsMVar
        |> Task.andThen
            (\allDeps ->
                Utils.dictTraverse (Utils.readMVar depDecoder) (Dict.filter (\k _ -> Dict.member k deps) allDeps)
                    |> Task.andThen (buildWithDirectDeps ctx exposed)
            )


{-| Builds the package once its dependencies' results are in: crawls from the
exposed modules and compiles what it finds. If a dependency failed, the
package fails with `Err Nothing`, so no problem is listed for it.
-}
buildWithDirectDeps : BuildContext -> Outline.Exposed -> Dict Pkg.Name Dep -> Task Never Dep
buildWithDirectDeps ctx exposed directDeps =
    case Utils.dictSequenceResult directDeps of
        Err _ ->
            Reporting.report ctx.key Reporting.DBroken
                |> Task.map (\_ -> Err Nothing)

        Ok directArtifacts ->
            let
                src : String
                src =
                    Stuff.package ctx.cache ctx.pkg ctx.vsn ++ "/src"

                foreignDeps : Dict ModuleName.Raw ForeignInterface
                foreignDeps =
                    gatherForeignInterfaces directArtifacts

                exposedDict : Dict ModuleName.Raw ()
                exposedDict =
                    Dict.fromList (List.map (\k -> ( k, () )) (Outline.flattenExposed exposed))
            in
            getDocsStatus ctx.cache ctx.pkg ctx.vsn
                |> Task.andThen (crawlPackageModules ctx foreignDeps src exposedDict)
                |> Task.andThen (compilePackageModules ctx exposedDict)


{-| Crawls the package's modules from its exposed modules and returns the status
of every module found, or a failure if any module could not be resolved.
-}
crawlPackageModules :
    BuildContext
    -> Dict ModuleName.Raw ForeignInterface
    -> String
    -> Dict ModuleName.Raw ()
    -> DocsStatus
    -> Task Never (Result Dep ( DocsStatus, Dict ModuleName.Raw Status ))
crawlPackageModules ctx foreignDeps src exposedDict docsStatus =
    Utils.newEmptyMVar
        |> Task.andThen (forkCrawlModules ctx foreignDeps src exposedDict docsStatus)


{-| Starts a crawl thread for every exposed module and waits for the crawl to
finish.
-}
forkCrawlModules :
    BuildContext
    -> Dict ModuleName.Raw ForeignInterface
    -> String
    -> Dict ModuleName.Raw ()
    -> DocsStatus
    -> MVar (Dict ModuleName.Raw (MVar (Maybe Status)))
    -> Task Never (Result Dep ( DocsStatus, Dict ModuleName.Raw Status ))
forkCrawlModules ctx foreignDeps src exposedDict docsStatus mvar =
    stdTraverseWithKey (always << fork (BE.maybe statusEncoder) << crawlModule foreignDeps mvar ctx.pkg src docsStatus) exposedDict
        |> Task.andThen (waitAndCollectCrawlResults ctx docsStatus mvar)


{-| Publishes the crawl MVars of the exposed modules, waits for them, and then
collects the status of every module the crawl reached, including imports
added while it ran.
-}
waitAndCollectCrawlResults :
    BuildContext
    -> DocsStatus
    -> MVar (Dict ModuleName.Raw (MVar (Maybe Status)))
    -> Dict ModuleName.Raw (MVar (Maybe Status))
    -> Task Never (Result Dep ( DocsStatus, Dict ModuleName.Raw Status ))
waitAndCollectCrawlResults ctx docsStatus mvar mvars =
    Utils.putMVar statusDictEncoder mvar mvars
        |> Task.andThen (\_ -> stdDictMapM_ (Utils.readMVar (BD.maybe statusDecoder)) mvars)
        |> Task.andThen (\_ -> Utils.readMVar statusDictDecoder mvar)
        |> Task.andThen (stdTraverse (Utils.readMVar (BD.maybe statusDecoder)))
        |> Task.andThen (finalizeCrawlResults ctx docsStatus)


{-| Returns the statuses of the crawled modules, or a broken build if any module
could not be resolved.
-}
finalizeCrawlResults :
    BuildContext
    -> DocsStatus
    -> Dict ModuleName.Raw (Maybe Status)
    -> Task Never (Result Dep ( DocsStatus, Dict ModuleName.Raw Status ))
finalizeCrawlResults ctx docsStatus maybeStatuses =
    case stdSequenceMaybe maybeStatuses of
        Nothing ->
            reportBuildBroken ctx
                |> Task.map Err

        Just statuses ->
            Task.succeed (Ok ( docsStatus, statuses ))


{-| Compiles every crawled module in parallel and writes the package's
artifacts, passing a crawl failure through.
-}
compilePackageModules : BuildContext -> Dict ModuleName.Raw () -> Result Dep ( DocsStatus, Dict ModuleName.Raw Status ) -> Task Never Dep
compilePackageModules ctx exposedDict crawlResult =
    case crawlResult of
        Err dep ->
            Task.succeed dep

        Ok ( docsStatus, statuses ) ->
            Utils.newEmptyMVar
                |> Task.andThen (forkCompileModules ctx exposedDict docsStatus statuses)


{-| Starts a compile thread for every crawled module and waits for all of them.
-}
forkCompileModules :
    BuildContext
    -> Dict ModuleName.Raw ()
    -> DocsStatus
    -> Dict ModuleName.Raw Status
    -> MVar (Dict ModuleName.Raw (MVar (Result ModuleError.Module DResult)))
    -> Task Never Dep
forkCompileModules ctx exposedDict docsStatus statuses rmvar =
    stdTraverse (fork resultErrorModuleDResultEncoder << compile ctx rmvar) statuses
        |> Task.andThen (waitAndCollectCompileResults ctx exposedDict docsStatus rmvar)


{-| Publishes the result MVars so that each module can wait on its imports,
collects every result, and writes the package's artifacts.
-}
waitAndCollectCompileResults :
    BuildContext
    -> Dict ModuleName.Raw ()
    -> DocsStatus
    -> MVar (Dict ModuleName.Raw (MVar (Result ModuleError.Module DResult)))
    -> Dict ModuleName.Raw (MVar (Result ModuleError.Module DResult))
    -> Task Never Dep
waitAndCollectCompileResults ctx exposedDict docsStatus rmvar rmvars =
    Utils.putMVar dictRawMVarResultErrorModuleDResultEncoder rmvar rmvars
        |> Task.andThen (\_ -> stdTraverse (Utils.readMVar resultErrorModuleDResultDecoder) rmvars)
        |> Task.andThen (writePackageArtifacts ctx exposedDict docsStatus)


{-| Writes a package's artifacts and returns them when `partitionResults` finds
no error, and reports the package broken otherwise.

A typed build writes `typed-artifacts.dat` and returns an empty object graph;
a JavaScript build writes `artifacts.dat`. Either adds the current fingerprint
to those already recorded. The package's `docs.json` is written first when it
was missing. Compile errors are printed to stderr only when
`showPackageErrors` is set.

-}
writePackageArtifacts : BuildContext -> Dict ModuleName.Raw () -> DocsStatus -> Dict ModuleName.Raw (Result ModuleError.Module DResult) -> Task Never Dep
writePackageArtifacts ctx exposedDict docsStatus resultDict =
    let
        ( errors, successes ) =
            partitionResults resultDict
    in
    case errors of
        [] ->
            let
                ifaces : Dict ModuleName.Raw I.DependencyInterface
                ifaces =
                    gatherInterfaces exposedDict successes

                fingerprints : EverySet (List ( ( String, String ), ( Int, Int, Int ) )) Fingerprint
                fingerprints =
                    EverySet.insert toComparableFingerprint ctx.fingerprint ctx.fingerprints

                ( artifacts, writeCache ) =
                    if ctx.needsTypedOpt then
                        let
                            typedGraph : TOpt.GlobalGraph Name
                            typedGraph =
                                gatherTypedObjects successes

                            typeEnv : TypeEnv.GlobalTypeEnv
                            typeEnv =
                                gatherTypeEnvs successes

                            typedPath : String
                            typedPath =
                                Stuff.typedPackageArtifacts ctx.cache ctx.pkg ctx.vsn
                        in
                        ( Artifacts ifaces Opt.empty
                        , File.writeBinary typedArtifactCacheEncoder
                            typedPath
                            (TypedArtifactCache fingerprints ifaces typedGraph typeEnv)
                        )

                    else
                        let
                            objects : Opt.GlobalGraph
                            objects =
                                gatherObjects successes

                            path : String
                            path =
                                Stuff.package ctx.cache ctx.pkg ctx.vsn ++ "/artifacts.dat"

                            arts : Artifacts
                            arts =
                                Artifacts ifaces objects
                        in
                        ( arts
                        , File.writeBinary artifactCacheEncoder
                            path
                            (ArtifactCache fingerprints arts)
                        )
            in
            writeDocs ctx.cache ctx.pkg ctx.vsn docsStatus successes
                |> Task.andThen (\_ -> writeCache)
                |> Task.andThen (\_ -> Reporting.report ctx.key Reporting.DBuilt)
                |> Task.map (\_ -> Ok artifacts)

        firstErr :: restErrs ->
            if ctx.showPackageErrors then
                printPackageCompileErrors ctx.cache ctx.pkg ctx.vsn firstErr restErrs
                    |> Task.andThen (\_ -> reportBuildBroken ctx)

            else
                reportBuildBroken ctx


{-| Splits compile results into the errors and the successful results. An error
with an empty `source` is left out. `compile` gives a module such an error when
it was not compiled because an import failed.
-}
partitionResults : Dict ModuleName.Raw (Result ModuleError.Module ok) -> ( List ModuleError.Module, Dict ModuleName.Raw ok )
partitionResults dict =
    Dict.foldl
        (\k result ( errs, oks ) ->
            case result of
                Err e ->
                    if String.isEmpty e.source then
                        ( errs, oks )

                    else
                        ( e :: errs, oks )

                Ok v ->
                    ( errs, Dict.insert k v oks )
        )
        ( [], Dict.empty )
        dict


{-| Prints a package's compile errors to stderr in the format used for the
project's own modules, followed by a note naming the package and version.
-}
printPackageCompileErrors : Stuff.PackageCache -> Pkg.Name -> V.Version -> ModuleError.Module -> List ModuleError.Module -> Task Never ()
printPackageCompileErrors cache pkg vsn firstErr restErrs =
    let
        pkgRoot : String
        pkgRoot =
            Stuff.package cache pkg vsn ++ "/src"

        errorDoc : Doc.Doc
        errorDoc =
            ModuleError.toDoc pkgRoot firstErr restErrs

        footer : Doc.Doc
        footer =
            Doc.vcat
                [ Doc.fromChars ""
                , Doc.dullyellow (Doc.fromChars "-- NOTE -----------------------------------------------------------------------")
                , Doc.fromChars ""
                , Doc.reflow ("The errors above occurred while compiling package: " ++ Pkg.toChars pkg ++ " " ++ V.toChars vsn)
                , Doc.reflow "This is not an error in your code."
                ]

        fullDoc : Doc.Doc
        fullDoc =
            Doc.vcat [ errorDoc, footer ]
    in
    Help.toStderr fullDoc



-- ====== GATHER ======


{-| Merges the object graphs of the compiled modules and the package's own
kernel modules into one graph.
-}
gatherObjects : Dict ModuleName.Raw DResult -> Opt.GlobalGraph
gatherObjects results =
    Dict.foldr addLocalOptGraph Opt.empty results


{-| Adds a module's object graph, or a kernel module's code, to `graph`.
-}
addLocalOptGraph : ModuleName.Raw -> DResult -> Opt.GlobalGraph -> Opt.GlobalGraph
addLocalOptGraph name status graph =
    case status of
        RLocal _ objs _ _ _ ->
            GA.addOptLocalGraph objs graph

        RForeign _ ->
            graph

        RKernelLocal cs ->
            GA.addOptKernel name cs graph

        RKernelForeign ->
            graph


{-| Merges the typed object graphs of the compiled modules into one graph.
-}
gatherTypedObjects : Dict ModuleName.Raw DResult -> TOpt.GlobalGraph Name
gatherTypedObjects results =
    Dict.foldr addTypedLocalOptGraph TOpt.emptyGlobalGraph results


{-| Adds a module's typed object graph to `graph`, if it has one. Kernel modules
have none.
-}
addTypedLocalOptGraph : ModuleName.Raw -> DResult -> TOpt.GlobalGraph Name -> TOpt.GlobalGraph Name
addTypedLocalOptGraph _ status graph =
    case status of
        RLocal _ _ maybeTypedObjs _ _ ->
            case maybeTypedObjs of
                Just typedObjs ->
                    GA.addTypedLocalGraph typedObjs graph

                Nothing ->
                    graph

        RForeign _ ->
            graph

        RKernelLocal _ ->
            graph

        RKernelForeign ->
            graph


{-| Collects the type environments of the compiled modules into one global type
environment.
-}
gatherTypeEnvs : Dict ModuleName.Raw DResult -> TypeEnv.GlobalTypeEnv
gatherTypeEnvs results =
    Dict.foldr addTypeEnv TypeEnv.emptyGlobal results


{-| Adds a module's type environment to `acc`, if it has one.
-}
addTypeEnv : ModuleName.Raw -> DResult -> TypeEnv.GlobalTypeEnv -> TypeEnv.GlobalTypeEnv
addTypeEnv _ status acc =
    case status of
        RLocal _ _ _ maybeEnv _ ->
            case maybeEnv of
                Just moduleEnv ->
                    EveryDict.insert ModuleName.toComparableCanonical moduleEnv.home moduleEnv acc

                Nothing ->
                    acc

        RForeign _ ->
            acc

        RKernelLocal _ ->
            acc

        RKernelForeign ->
            acc


{-| Returns the interfaces of the package's compiled modules: whole for an exposed
module and reduced to types (`Compiler.IR.Canonical.Interface.private`) for any other.
Every module in `exposed` must have a result; a missing one crashes.
-}
gatherInterfaces : Dict ModuleName.Raw () -> Dict ModuleName.Raw DResult -> Dict ModuleName.Raw I.DependencyInterface
gatherInterfaces exposed artifacts =
    let
        onLeft : comparable -> b -> c -> d
        onLeft _ _ _ =
            crash "compiler bug manifesting in Elm.Details.gatherInterfaces"

        onBoth : comparable -> () -> DResult -> Dict comparable I.DependencyInterface -> Dict comparable I.DependencyInterface
        onBoth k () iface =
            toLocalInterface I.public iface
                |> Maybe.map (Dict.insert k)
                |> Maybe.withDefault identity

        onRight : comparable -> DResult -> Dict comparable I.DependencyInterface -> Dict comparable I.DependencyInterface
        onRight k iface =
            toLocalInterface I.private iface
                |> Maybe.map (Dict.insert k)
                |> Maybe.withDefault identity
    in
    Dict.merge onLeft onBoth onRight exposed artifacts Dict.empty


{-| Applies `func` to the interface of a module compiled from this package, and
returns `Nothing` for any other kind of result.
-}
toLocalInterface : (I.Interface -> a) -> DResult -> Maybe a
toLocalInterface func result =
    case result of
        RLocal iface _ _ _ _ ->
            Just (func iface)

        RForeign _ ->
            Nothing

        RKernelLocal _ ->
            Nothing

        RKernelForeign ->
            Nothing



-- ====== GATHER FOREIGN INTERFACES ======


{-| What a module name means when a package being built imports it from one of
its dependencies. It is `ForeignAmbiguous` when more than one dependency
exposes that name, and `ForeignSpecific` with the interface when exactly one
does.
-}
type ForeignInterface
    = ForeignAmbiguous
    | ForeignSpecific I.Interface


{-| Returns, for every module name exposed by one of `directArtifacts`, the
interface behind it, or `ForeignAmbiguous` if more than one package exposes
it.
-}
gatherForeignInterfaces : Dict Pkg.Name Artifacts -> Dict ModuleName.Raw ForeignInterface
gatherForeignInterfaces directArtifacts =
    let
        finalize : I.Interface -> List I.Interface -> ForeignInterface
        finalize i is =
            case is of
                [] ->
                    ForeignSpecific i

                _ :: _ ->
                    ForeignAmbiguous

        gather : Pkg.Name -> Artifacts -> Dict ModuleName.Raw (OneOrMore.OneOrMore I.Interface) -> Dict ModuleName.Raw (OneOrMore.OneOrMore I.Interface)
        gather _ (Artifacts ifaces _) buckets =
            stdUnionWith OneOrMore.more buckets (stdMapMaybe isPublic ifaces)

        isPublic : I.DependencyInterface -> Maybe (OneOrMore.OneOrMore I.Interface)
        isPublic di =
            case di of
                I.Public iface ->
                    Just (OneOrMore.one iface)

                I.Private _ _ _ ->
                    Nothing
    in
    Dict.foldr gather Dict.empty directArtifacts |> Dict.map (\_ -> OneOrMore.destruct finalize)



-- ====== CRAWL ======


{-| The crawl's shared record of every module reached so far, each with the MVar
its crawl result will arrive in. `Nothing` there means the module could not be
resolved.
-}
type alias StatusDict =
    Dict ModuleName.Raw (MVar (Maybe Status))


{-| What the crawl of a package found a module name to be.

`SLocal` is a module with source in the package, carrying whether docs are
needed, the names it imports, and the parsed module. `SForeign` is a module
provided by exactly one dependency. `SKernelLocal` is a kernel module of a
kernel package with its parsed code. `SKernelForeign` is a kernel module name
with no `.js` file in the package. `SBadKernel` is a kernel module whose `.js`
file does not parse, with the error that compiling it gives.

-}
type Status
    = SLocal DocsStatus (Dict ModuleName.Raw ()) Src.Module
    | SForeign I.Interface
    | SKernelLocal (List Chunk.Chunk)
    | SKernelForeign
    | SBadKernel ModuleError.Module


{-| Returns the status of module `name` of the package whose sources are in `src`,
crawling its imports first, or `Nothing` if it cannot be resolved.
-}
crawlModule : Dict ModuleName.Raw ForeignInterface -> MVar StatusDict -> Pkg.Name -> FilePath -> DocsStatus -> ModuleName.Raw -> Task Never (Maybe Status)
crawlModule foreignDeps mvar pkg src docsStatus name =
    let
        elmPath : FilePath
        elmPath =
            Utils.fpCombine src (Utils.fpAddExtension (ModuleName.toFilePath name) "elm")
    in
    File.exists elmPath
        |> Task.andThen (resolveCrawlAction foreignDeps mvar pkg src docsStatus name elmPath)


{-| Decides what module `name` is, given whether its `.elm` file exists.

A name that several dependencies expose cannot be resolved, nor can one that a
dependency exposes and the package also defines. A name that no dependency
exposes and that has no `.elm` file is looked for as a `.js` file if it is a
kernel name in a kernel package, and cannot be resolved otherwise.

-}
resolveCrawlAction : Dict ModuleName.Raw ForeignInterface -> MVar StatusDict -> Pkg.Name -> FilePath -> DocsStatus -> ModuleName.Raw -> FilePath -> Bool -> Task Never (Maybe Status)
resolveCrawlAction foreignDeps mvar pkg src docsStatus name elmPath elmExists =
    case Dict.get name foreignDeps of
        Just ForeignAmbiguous ->
            Task.succeed Nothing

        Just (ForeignSpecific iface) ->
            if elmExists then
                Task.succeed Nothing

            else
                Task.succeed (Just (SForeign iface))

        Nothing ->
            if elmExists then
                crawlFile foreignDeps mvar pkg src docsStatus name elmPath

            else if Pkg.isKernel pkg && Name.isKernel name then
                crawlKernel foreignDeps mvar pkg src name

            else
                Task.succeed Nothing


{-| Reads a module's source file and crawls it.
-}
crawlFile : Dict ModuleName.Raw ForeignInterface -> MVar StatusDict -> Pkg.Name -> FilePath -> DocsStatus -> ModuleName.Raw -> FilePath -> Task Never (Maybe Status)
crawlFile foreignDeps mvar pkg src docsStatus expectedName path =
    File.readUtf8 path
        |> Task.andThen (parseAndCrawlFile foreignDeps mvar pkg src docsStatus expectedName)


{-| Parses a module's source and, if it parses and declares the expected name,
crawls its imports and returns it as a local module. Anything else cannot be
resolved.
-}
parseAndCrawlFile : Dict ModuleName.Raw ForeignInterface -> MVar StatusDict -> Pkg.Name -> FilePath -> DocsStatus -> ModuleName.Raw -> String -> Task Never (Maybe Status)
parseAndCrawlFile foreignDeps mvar pkg src docsStatus expectedName bytes =
    case Parse.fromByteString (Parse.Package pkg) bytes of
        Ok ((Src.Module srcData) as modul) ->
            case srcData.name of
                Just (A.At _ actualName) ->
                    if expectedName == actualName then
                        crawlImports foreignDeps mvar pkg src srcData.imports
                            |> Task.map (\deps -> Just (SLocal docsStatus deps modul))

                    else
                        Task.succeed Nothing

                Nothing ->
                    Task.succeed Nothing

        _ ->
            Task.succeed Nothing


{-| Starts crawls for the imports not yet in the shared crawl record, waits for
them, and returns the set of imported names.
-}
crawlImports : Dict ModuleName.Raw ForeignInterface -> MVar StatusDict -> Pkg.Name -> FilePath -> List Src.Import -> Task Never (Dict ModuleName.Raw ())
crawlImports foreignDeps mvar pkg src imports =
    Utils.takeMVar statusDictDecoder mvar
        |> Task.andThen (forkCrawlNewImports foreignDeps mvar pkg src imports)


{-| Starts a crawl thread for every import not already in `statusDict`, then
waits for them.
-}
forkCrawlNewImports : Dict ModuleName.Raw ForeignInterface -> MVar StatusDict -> Pkg.Name -> FilePath -> List Src.Import -> StatusDict -> Task Never (Dict ModuleName.Raw ())
forkCrawlNewImports foreignDeps mvar pkg src imports statusDict =
    let
        deps : Dict Name.Name ()
        deps =
            Dict.fromList (List.map (\i -> ( Src.getImportName i, () )) imports)

        news : Dict Name.Name ()
        news =
            Dict.diff deps statusDict
    in
    stdTraverseWithKey (always << fork (BE.maybe statusEncoder) << crawlModule foreignDeps mvar pkg src DocsNotNeeded) news
        |> Task.andThen (waitForCrawledImports mvar statusDict deps)


{-| Puts the extended crawl record back and waits for the newly started crawls
to finish, returning the imported names.
-}
waitForCrawledImports : MVar StatusDict -> StatusDict -> Dict Name.Name () -> Dict ModuleName.Raw (MVar (Maybe Status)) -> Task Never (Dict ModuleName.Raw ())
waitForCrawledImports mvar statusDict deps mvars =
    Utils.putMVar statusDictEncoder mvar (Dict.union mvars statusDict)
        |> Task.andThen (\_ -> stdDictMapM_ (Utils.readMVar (BD.maybe statusDecoder)) mvars)
        |> Task.map (\_ -> deps)


{-| Returns the status of a kernel module from its `.js` file in the package.
-}
crawlKernel : Dict ModuleName.Raw ForeignInterface -> MVar StatusDict -> Pkg.Name -> FilePath -> ModuleName.Raw -> Task Never (Maybe Status)
crawlKernel foreignDeps mvar pkg src name =
    let
        path : FilePath
        path =
            Utils.fpCombine src (Utils.fpAddExtension (ModuleName.toFilePath name) "js")
    in
    File.exists path
        |> Task.andThen (handleKernelExistence foreignDeps mvar pkg src name path)


{-| Parses a kernel module's `.js` file if it exists, and records the name as a
foreign kernel module otherwise.
-}
handleKernelExistence : Dict ModuleName.Raw ForeignInterface -> MVar StatusDict -> Pkg.Name -> FilePath -> ModuleName.Raw -> FilePath -> Bool -> Task Never (Maybe Status)
handleKernelExistence foreignDeps mvar pkg src name path exists =
    if exists then
        File.readUtf8 path
            |> Task.andThen (parseAndCrawlKernel foreignDeps mvar pkg src name path)

    else
        Task.succeed (Just SKernelForeign)


{-| Parses the code of the kernel module `name`, read from `path`, crawls the
modules it imports, and returns it as a local kernel module, or as `SBadKernel`
with the problem when the code does not parse.
-}
parseAndCrawlKernel : Dict ModuleName.Raw ForeignInterface -> MVar StatusDict -> Pkg.Name -> FilePath -> ModuleName.Raw -> FilePath -> String -> Task Never (Maybe Status)
parseAndCrawlKernel foreignDeps mvar pkg src name path bytes =
    case Kernel.fromByteString pkg (stdMapMaybe getDepHome foreignDeps) bytes of
        Err problem ->
            File.getTime path
                |> Task.map
                    (\time ->
                        Just (SBadKernel { name = name, absolutePath = path, modificationTime = time, source = bytes, error = Error.BadSyntax (Syntax.BadKernel problem) })
                    )

        Ok (Chunk.Content imports chunks) ->
            crawlImports foreignDeps mvar pkg src (List.map Src.c1Value imports)
                |> Task.map (\_ -> Just (SKernelLocal chunks))


{-| Returns the package that provides a foreign module, when exactly one does.
-}
getDepHome : ForeignInterface -> Maybe Pkg.Name
getDepHome fi =
    case fi of
        ForeignSpecific (I.Interface iface) ->
            Just iface.home

        ForeignAmbiguous ->
            Nothing



-- ====== COMPILE ======


{-| The result of compiling one module of a package.

`RLocal` carries the interface, the untyped object graph (only the stub
`Compiler.IR.Optimized.typedPathStub` in a typed build), and, for a typed build
only, the typed object graph and type environment, followed by the module's docs
when they were needed and could be made. `RForeign` carries the interface of a
module from a dependency. `RKernelLocal` carries a kernel module's code, and
`RKernelForeign` stands for a kernel module with no code in the package.

-}
type DResult
    = RLocal I.Interface Opt.LocalGraph (Maybe (TOpt.LocalGraph Name)) (Maybe TypeEnv.ModuleTypeEnv) (Maybe Docs.Module)
    | RForeign I.Interface
    | RKernelLocal (List Chunk.Chunk)
    | RKernelForeign


{-| Compiles one crawled module once its imports have results, using the typed
compiler when the build is typed.

If any import failed, the module is not compiled; its error has an empty
`source` and a placeholder `ModuleBadEnd 0 0` syntax error, which marks it as
blocked rather than wrong.

-}
compile : BuildContext -> MVar (Dict ModuleName.Raw (MVar (Result ModuleError.Module DResult))) -> Status -> Task Never (Result ModuleError.Module DResult)
compile ctx mvar status =
    case status of
        SLocal docsStatus deps modul ->
            Utils.readMVar moduleNameRawMVarResultErrorModuleDResultDecoder mvar
                |> Task.andThen
                    (\resultsDict ->
                        stdTraverse (Utils.readMVar resultErrorModuleDResultDecoder) (stdIntersection resultsDict deps)
                            |> Task.andThen
                                (\depResults ->
                                    case stdSequenceResult depResults of
                                        Err _ ->
                                            Task.succeed (Err { name = Src.getName modul, absolutePath = "", modificationTime = File.zeroTime, source = "", error = Error.BadSyntax (Syntax.ParseError (Syntax.ModuleBadEnd 0 0)) })

                                        Ok results ->
                                            let
                                                ifaces : Dict ModuleName.Raw I.Interface
                                                ifaces =
                                                    stdMapMaybe getInterface results
                                            in
                                            if ctx.needsTypedOpt then
                                                Compile.compileTyped ctx.pkg ifaces modul
                                                    |> Task.andThen (handleTypedCompileResult ctx modul docsStatus)

                                            else
                                                Compile.compile ctx.pkg ifaces modul
                                                    |> Task.andThen (handleCompileResult ctx modul docsStatus)
                                )
                    )

        SForeign iface ->
            Task.succeed (Ok (RForeign iface))

        SKernelLocal chunks ->
            Task.succeed (Ok (RKernelLocal chunks))

        SKernelForeign ->
            Task.succeed (Ok RKernelForeign)

        SBadKernel err ->
            Task.succeed (Err err)


{-| Returns the result of compiling a module for the JavaScript path. On an
error it reads the module's source and modification time so that the error can
be shown.
-}
handleCompileResult : BuildContext -> Src.Module -> DocsStatus -> Result Error.Error Compile.Artifacts -> Task Never (Result ModuleError.Module DResult)
handleCompileResult ctx modul docsStatus result =
    case result of
        Err err ->
            let
                name : ModuleName.Raw
                name =
                    Src.getName modul

                path : FilePath
                path =
                    Stuff.package ctx.cache ctx.pkg ctx.vsn ++ "/src/" ++ ModuleName.toFilePath name ++ ".elm"
            in
            Task.map2
                (\time source ->
                    Err
                        { name = name
                        , absolutePath = path
                        , modificationTime = time
                        , source = source
                        , error = err
                        }
                )
                (File.getTime path)
                (File.readUtf8 path)

        Ok (Compile.Artifacts canonical annotations objects) ->
            let
                iface : I.Interface
                iface =
                    I.fromModule ctx.pkg canonical annotations

                docs : Maybe Docs.Module
                docs =
                    makeDocs docsStatus canonical
            in
            Task.succeed (Ok (RLocal iface objects Nothing Nothing docs))


{-| Returns the result of compiling a module for the typed path. On an error it
reads the module's source and modification time so that the error can be
shown.
-}
handleTypedCompileResult : BuildContext -> Src.Module -> DocsStatus -> Result Error.Error Compile.TypedArtifacts -> Task Never (Result ModuleError.Module DResult)
handleTypedCompileResult ctx modul docsStatus result =
    case result of
        Err err ->
            let
                name : ModuleName.Raw
                name =
                    Src.getName modul

                path : FilePath
                path =
                    Stuff.package ctx.cache ctx.pkg ctx.vsn ++ "/src/" ++ ModuleName.toFilePath name ++ ".elm"
            in
            Task.map2
                (\time source ->
                    Err
                        { name = name
                        , absolutePath = path
                        , modificationTime = time
                        , source = source
                        , error = err
                        }
                )
                (File.getTime path)
                (File.readUtf8 path)

        Ok (Compile.TypedArtifacts data) ->
            let
                iface : I.Interface
                iface =
                    I.fromModule ctx.pkg data.canonical data.annotations

                docs : Maybe Docs.Module
                docs =
                    makeDocs docsStatus data.canonical
            in
            Task.succeed (Ok (RLocal iface data.objects (Just data.typedObjects) (Just data.typeEnv) docs))


{-| Returns the interface of a compiled or foreign module, and `Nothing` for a
kernel module.
-}
getInterface : DResult -> Maybe I.Interface
getInterface result =
    case result of
        RLocal iface _ _ _ _ ->
            Just iface

        RForeign iface ->
            Just iface

        RKernelLocal _ ->
            Nothing

        RKernelForeign ->
            Nothing



-- ====== MAKE DOCS ======


{-| Whether docs must be made while a package is built.

`DocsNeeded` is given to the package's exposed modules when the cache has no
`docs.json` for it. `DocsNotNeeded` is given to them otherwise, and to the
modules that the crawl reaches through imports.

-}
type DocsStatus
    = DocsNeeded
    | DocsNotNeeded


{-| Returns whether the package's docs are needed, which is when the cache holds
no `docs.json` for it.
-}
getDocsStatus : Stuff.PackageCache -> Pkg.Name -> V.Version -> Task Never DocsStatus
getDocsStatus cache pkg vsn =
    File.exists (Stuff.package cache pkg vsn ++ "/docs.json")
        |> Task.map
            (\exists ->
                if exists then
                    DocsNotNeeded

                else
                    DocsNeeded
            )


{-| Returns the docs of a module when they are needed and can be made, and
`Nothing` otherwise.
-}
makeDocs : DocsStatus -> Can.Module -> Maybe Docs.Module
makeDocs status modul =
    case status of
        DocsNeeded ->
            case Docs.fromModule modul of
                Ok docs ->
                    Just docs

                Err _ ->
                    Nothing

        DocsNotNeeded ->
            Nothing


{-| Writes the package's `docs.json` from the docs of its compiled modules, when
the docs were needed. A module whose docs could not be made is left out.
-}
writeDocs : Stuff.PackageCache -> Pkg.Name -> V.Version -> DocsStatus -> Dict ModuleName.Raw DResult -> Task Never ()
writeDocs cache pkg vsn status results =
    case status of
        DocsNeeded ->
            E.writeUgly (Stuff.package cache pkg vsn ++ "/docs.json")
                (Docs.encode (stdMapMaybe toDocs results))

        DocsNotNeeded ->
            Task.succeed ()


{-| Returns the docs a compile result carries, if any.
-}
toDocs : DResult -> Maybe Docs.Module
toDocs result =
    case result of
        RLocal _ _ _ _ docs ->
            docs

        RForeign _ ->
            Nothing

        RKernelLocal _ ->
            Nothing

        RKernelForeign ->
            Nothing



-- ====== DOWNLOAD PACKAGE ======


{-| Downloads a package version into the cache: fetches its `endpoint.json` for
the archive's URL and expected hash, downloads the archive, and unpacks it into
the cache (`Builder.File.writePackage`) only if its SHA matches the expected
hash.
-}
downloadPackage : Stuff.PackageCache -> Http.Manager -> Pkg.Name -> V.Version -> Task Never (Result Exit.PackageProblem ())
downloadPackage cache manager pkg vsn =
    Website.metadata pkg vsn "endpoint.json"
        |> Task.andThen
            (\url ->
                Http.get manager url [] identity (Task.succeed << Ok)
                    |> Task.andThen
                        (\eitherByteString ->
                            case eitherByteString of
                                Err err ->
                                    Task.succeed (Err (Exit.PP_BadEndpointRequest err))

                                Ok byteString ->
                                    case D.fromByteString endpointDecoder byteString of
                                        Err _ ->
                                            Task.succeed (Err (Exit.PP_BadEndpointContent url))

                                        Ok ( endpoint, expectedHash ) ->
                                            Http.getArchive endpoint (Exit.PP_BadArchiveContent endpoint) <|
                                                \( sha, archive ) ->
                                                    if expectedHash == Http.shaToChars sha then
                                                        Task.map Ok (File.writePackage (Stuff.package cache pkg vsn) archive)

                                                    else
                                                        Task.succeed (Err (Exit.PP_BadArchiveHash endpoint expectedHash (Http.shaToChars sha)))
                        )
            )


{-| A decoder for a package's `endpoint.json`, giving the archive's URL and its
expected hash.
-}
endpointDecoder : D.Decoder e ( String, String )
endpointDecoder =
    D.field "url" D.string
        |> D.andThen
            (\url ->
                D.field "hash" D.string
                    |> D.map (\hash -> ( url, hash ))
            )



-- ====== ENCODERS and DECODERS ======


{-| Encodes project details in the format of `d.dat`, whose first byte is the
version of the format.

The second byte is the version of the format of typed graphs. Details made before that
format changed count as stale: reusing them would skip the check of the packages'
`typed-artifacts.dat`, and the build would then stop at files it cannot read.

-}
detailsEncoder : Details -> Bytes.Encode.Encoder
detailsEncoder (Details detailsData) =
    Bytes.Encode.sequence
        [ Bytes.Encode.unsignedInt8 detailsFormatVersion
        , Bytes.Encode.unsignedInt8 TOpt.typedGraphFormatVersion
        , BE.string detailsData.outlineHash
        , validOutlineEncoder detailsData.outline
        , BE.stdDict ModuleName.rawEncoder localEncoder detailsData.locals
        , BE.stdDict ModuleName.rawEncoder foreignEncoder detailsData.foreigns
        , extrasEncoder detailsData.extras
        , BE.stdDict Pkg.nameEncoder V.versionEncoder detailsData.deps
        , BE.bool detailsData.hasTypedOpt
        , BE.string detailsData.configHash
        , BE.maybe Pkg.nameEncoder detailsData.kernelPackage
        , BE.string detailsData.localFingerprint
        ]


{-| A decoder for project details in the format `detailsEncoder` writes. It
fails on details stored in another format version, or when typed graphs had
another one, so that `load` makes them afresh.
-}
detailsDecoder : Bytes.Decode.Decoder Details
detailsDecoder =
    detailsFormatVersionDecoder
        |> Bytes.Decode.andThen (\() -> TOpt.formatVersionDecoder)
        |> Bytes.Decode.andThen (\() -> BD.string)
        |> Bytes.Decode.andThen
            (\outlineHash ->
                validOutlineDecoder
                    |> Bytes.Decode.andThen
                        (\outline ->
                            BD.stdDict ModuleName.rawDecoder localDecoder
                                |> Bytes.Decode.andThen
                                    (\locals ->
                                        BD.stdDict ModuleName.rawDecoder foreignDecoder
                                            |> Bytes.Decode.andThen
                                                (\foreigns ->
                                                    extrasDecoder
                                                        |> Bytes.Decode.andThen
                                                            (\extras ->
                                                                BD.stdDict Pkg.nameDecoder V.versionDecoder
                                                                    |> Bytes.Decode.andThen
                                                                        (\deps ->
                                                                            BD.bool
                                                                                |> Bytes.Decode.andThen
                                                                                    (\hasTypedOpt ->
                                                                                        Bytes.Decode.map3 (\configHash kernelPackage localFingerprint -> { configHash = configHash, kernelPackage = kernelPackage, localFingerprint = localFingerprint }) BD.string (BD.maybe Pkg.nameDecoder) BD.string
                                                                                            |> Bytes.Decode.map
                                                                                                (\{ configHash, kernelPackage, localFingerprint } ->
                                                                                                    Details
                                                                                                        { outlineHash = outlineHash
                                                                                                        , outline = outline
                                                                                                        , locals = locals
                                                                                                        , foreigns = foreigns
                                                                                                        , extras = extras
                                                                                                        , deps = deps
                                                                                                        , hasTypedOpt = hasTypedOpt
                                                                                                        , configHash = configHash
                                                                                                        , kernelPackage = kernelPackage
                                                                                                        , localFingerprint = localFingerprint
                                                                                                        }
                                                                                                )
                                                                                    )
                                                                        )
                                                            )
                                                )
                                    )
                        )
            )


{-| The version of the format of `d.dat`, written as its first byte. It must
change with any change to the layout of `Details`, so that details in an older
layout fail to decode rather than decoding into the wrong values. It must change too when
`Compiler.IR.Optimized.graphFormatVersion` does.
-}
detailsFormatVersion : Int
detailsFormatVersion =
    7


{-| A decoder that reads the format-version byte and fails unless it is
`detailsFormatVersion`.
-}
detailsFormatVersionDecoder : Bytes.Decode.Decoder ()
detailsFormatVersionDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\v ->
                if v == detailsFormatVersion then
                    Bytes.Decode.succeed ()

                else
                    Bytes.Decode.fail
            )


{-| A decoder that tells from the two version bytes of `d.dat` whether another
version of the compiler wrote it.
-}
detailsOfOtherVersion : Bytes.Decode.Decoder Bool
detailsOfOtherVersion =
    Bytes.Decode.map2 (\details typedGraph -> details /= detailsFormatVersion || typedGraph /= TOpt.typedGraphFormatVersion)
        Bytes.Decode.unsignedInt8
        Bytes.Decode.unsignedInt8


{-| Encodes the dependencies' interfaces, as stored in `i.dat` and `d.dat`.
-}
interfacesEncoder : Interfaces -> Bytes.Encode.Encoder
interfacesEncoder =
    BE.assocListDict ModuleName.canonicalEncoder I.dependencyInterfaceEncoder


{-| A decoder for interfaces in the format `interfacesEncoder` writes.
-}
interfacesDecoder : Bytes.Decode.Decoder Interfaces
interfacesDecoder =
    BD.assocListDict ModuleName.toComparableCanonical ModuleName.canonicalDecoder I.dependencyInterfaceDecoder


{-| Encodes the result of making the solver environment.
-}
resultRegistryProblemEnvEncoder : Result Exit.RegistryProblem Solver.Env -> Bytes.Encode.Encoder
resultRegistryProblemEnvEncoder =
    BE.result Exit.registryProblemEncoder Solver.envEncoder


{-| A decoder for the result of making the solver environment.
-}
resultRegistryProblemEnvDecoder : Bytes.Decode.Decoder (Result Exit.RegistryProblem Solver.Env)
resultRegistryProblemEnvDecoder =
    BD.result Exit.registryProblemDecoder Solver.envDecoder


{-| Encodes the outcome of verifying a package.
-}
depEncoder : Dep -> Bytes.Encode.Encoder
depEncoder dep =
    BE.result (BE.maybe Exit.detailsBadDepEncoder) artifactsEncoder dep


{-| A decoder for the outcome of verifying a package.
-}
depDecoder : Bytes.Decode.Decoder Dep
depDecoder =
    BD.result (BD.maybe Exit.detailsBadDepDecoder) artifactsDecoder


{-| Encodes a package's interfaces and object graph.
-}
artifactsEncoder : Artifacts -> Bytes.Encode.Encoder
artifactsEncoder (Artifacts ifaces objects) =
    Bytes.Encode.sequence
        [ BE.stdDict ModuleName.rawEncoder I.dependencyInterfaceEncoder ifaces
        , Opt.globalGraphEncoder objects
        ]


{-| A decoder for a package's interfaces and object graph.
-}
artifactsDecoder : Bytes.Decode.Decoder Artifacts
artifactsDecoder =
    Bytes.Decode.map2 Artifacts
        (BD.stdDict ModuleName.rawDecoder I.dependencyInterfaceDecoder)
        Opt.globalGraphDecoder


{-| Encodes the map from package name to the MVar of its verification outcome.
-}
dictNameMVarDepEncoder : Dict Pkg.Name (MVar Dep) -> Bytes.Encode.Encoder
dictNameMVarDepEncoder =
    BE.stdDict Pkg.nameEncoder Utils.mVarEncoder


{-| Encodes the contents of `artifacts.dat`.
-}
artifactCacheEncoder : ArtifactCache -> Bytes.Encode.Encoder
artifactCacheEncoder (ArtifactCache fingerprints artifacts) =
    Bytes.Encode.sequence
        [ BE.everySet fingerprintEncoder fingerprints
        , artifactsEncoder artifacts
        ]


{-| A decoder for the contents of `artifacts.dat`.
-}
artifactCacheDecoder : Bytes.Decode.Decoder ArtifactCache
artifactCacheDecoder =
    Bytes.Decode.map2 ArtifactCache
        (BD.everySet toComparableFingerprint fingerprintDecoder)
        artifactsDecoder


{-| A decoder that tells whether another version of the compiler wrote an
`artifacts.dat`, from the version that its graph begins with.
-}
artifactsOfOtherVersion : Bytes.Decode.Decoder Bool
artifactsOfOtherVersion =
    Bytes.Decode.map3 (\_ _ graph -> graph /= Opt.graphFormatVersion)
        (BD.everySet toComparableFingerprint fingerprintDecoder)
        (BD.stdDict ModuleName.rawDecoder I.dependencyInterfaceDecoder)
        Bytes.Decode.unsignedInt8


{-| Encodes the contents of `typed-artifacts.dat`.
-}
typedArtifactCacheEncoder : TypedArtifactCache -> Bytes.Encode.Encoder
typedArtifactCacheEncoder (TypedArtifactCache fingerprints ifaces typedGraph typeEnv) =
    Bytes.Encode.sequence
        [ BE.everySet fingerprintEncoder fingerprints
        , BE.stdDict ModuleName.rawEncoder I.dependencyInterfaceEncoder ifaces
        , TOpt.globalGraphEncoder typedGraph
        , TypeEnv.globalTypeEnvEncoder typeEnv
        ]


{-| A decoder for the contents of `typed-artifacts.dat`.
-}
typedArtifactCacheDecoder : Bytes.Decode.Decoder TypedArtifactCache
typedArtifactCacheDecoder =
    Bytes.Decode.map4 TypedArtifactCache
        (BD.everySet toComparableFingerprint fingerprintDecoder)
        (BD.stdDict ModuleName.rawDecoder I.dependencyInterfaceDecoder)
        TOpt.globalGraphDecoder
        TypeEnv.globalTypeEnvDecoder


{-| A decoder that tells whether another version of the compiler wrote a
`typed-artifacts.dat`, from the version that its typed graph begins with.
-}
typedArtifactsOfOtherVersion : Bytes.Decode.Decoder Bool
typedArtifactsOfOtherVersion =
    Bytes.Decode.map3 (\_ _ typedGraph -> typedGraph /= TOpt.typedGraphFormatVersion)
        (BD.everySet toComparableFingerprint fingerprintDecoder)
        (BD.stdDict ModuleName.rawDecoder I.dependencyInterfaceDecoder)
        Bytes.Decode.unsignedInt8


{-| A decoder for the typed graph and type environment in `typed-artifacts.dat`, with
the graph's repeated types marked as shared. The fingerprints and interfaces before
them are read and dropped, and the hash is left empty.
-}
sharedTypedArtifactsDecoder : Bytes.Decode.Decoder PackageTypedArtifacts
sharedTypedArtifactsDecoder =
    Bytes.Decode.map4 (\_ _ typedGraph typeEnv -> { typedGraph = typedGraph, typeEnv = typeEnv, hash = "" })
        (BD.everySet toComparableFingerprint fingerprintDecoder)
        (BD.stdDict ModuleName.rawDecoder I.dependencyInterfaceDecoder)
        (TOpt.globalGraphDecoderWith TypeTable.sharedDecoder)
        TypeEnv.globalTypeEnvDecoder


{-| A decoder for the map from package name to the MVar of its verification
outcome.
-}
dictPkgNameMVarDepDecoder : Bytes.Decode.Decoder (Dict Pkg.Name (MVar Dep))
dictPkgNameMVarDepDecoder =
    BD.stdDict Pkg.nameDecoder Utils.mVarDecoder


{-| Encodes a crawl status.
-}
statusEncoder : Status -> Bytes.Encode.Encoder
statusEncoder status =
    case status of
        SLocal docsStatus deps modul ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 0
                , docsStatusEncoder docsStatus
                , BE.list ModuleName.rawEncoder (Dict.keys deps)
                , Src.moduleEncoder modul
                ]

        SForeign iface ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 1
                , I.interfaceEncoder iface
                ]

        SKernelLocal chunks ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 2
                , BE.list Chunk.chunkEncoder chunks
                ]

        SKernelForeign ->
            Bytes.Encode.unsignedInt8 3

        SBadKernel err ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 4
                , ModuleError.moduleEncoder err
                ]


{-| A decoder for a crawl status.
-}
statusDecoder : Bytes.Decode.Decoder Status
statusDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map3 SLocal
                            docsStatusDecoder
                            (BD.list ModuleName.rawDecoder
                                |> Bytes.Decode.map (Dict.fromList << List.map (\dep -> ( dep, () )))
                            )
                            Src.moduleDecoder

                    1 ->
                        Bytes.Decode.map SForeign I.interfaceDecoder

                    2 ->
                        Bytes.Decode.map SKernelLocal (BD.list Chunk.chunkDecoder)

                    3 ->
                        Bytes.Decode.succeed SKernelForeign

                    4 ->
                        Bytes.Decode.map SBadKernel ModuleError.moduleDecoder

                    _ ->
                        Bytes.Decode.fail
            )


{-| Encodes the map from module name to the MVar of its compile result.
-}
dictRawMVarResultErrorModuleDResultEncoder : Dict ModuleName.Raw (MVar (Result ModuleError.Module DResult)) -> Bytes.Encode.Encoder
dictRawMVarResultErrorModuleDResultEncoder =
    BE.stdDict ModuleName.rawEncoder Utils.mVarEncoder


{-| A decoder for the map from module name to the MVar of its compile result.
-}
moduleNameRawMVarResultErrorModuleDResultDecoder : Bytes.Decode.Decoder (Dict ModuleName.Raw (MVar (Result ModuleError.Module DResult)))
moduleNameRawMVarResultErrorModuleDResultDecoder =
    BD.stdDict ModuleName.rawDecoder Utils.mVarDecoder


{-| Encodes a module's compile result.
-}
resultErrorModuleDResultEncoder : Result ModuleError.Module DResult -> Bytes.Encode.Encoder
resultErrorModuleDResultEncoder result =
    case result of
        Err errorModule ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 0
                , ModuleError.moduleEncoder errorModule
                ]

        Ok dResult ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 1
                , dResultEncoder dResult
                ]


{-| A decoder for a module's compile result.
-}
resultErrorModuleDResultDecoder : Bytes.Decode.Decoder (Result ModuleError.Module DResult)
resultErrorModuleDResultDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map Err ModuleError.moduleDecoder

                    1 ->
                        Bytes.Decode.map Ok dResultDecoder

                    _ ->
                        Bytes.Decode.fail
            )


{-| Encodes a successful module compile result.
-}
dResultEncoder : DResult -> Bytes.Encode.Encoder
dResultEncoder dResult =
    case dResult of
        RLocal ifaces objects typedObjects typeEnv docs ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 0
                , I.interfaceEncoder ifaces
                , Opt.localGraphEncoder objects
                , BE.maybe TOpt.localGraphEncoder typedObjects
                , BE.maybe TypeEnv.moduleTypeEnvEncoder typeEnv
                , BE.maybe Docs.bytesModuleEncoder docs
                ]

        RForeign iface ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 1
                , I.interfaceEncoder iface
                ]

        RKernelLocal chunks ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 2
                , BE.list Chunk.chunkEncoder chunks
                ]

        RKernelForeign ->
            Bytes.Encode.unsignedInt8 3


{-| A decoder for a successful module compile result.
-}
dResultDecoder : Bytes.Decode.Decoder DResult
dResultDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map5 RLocal
                            I.interfaceDecoder
                            Opt.localGraphDecoder
                            (BD.maybe TOpt.localGraphDecoder)
                            (BD.maybe TypeEnv.moduleTypeEnvDecoder)
                            (BD.maybe Docs.bytesModuleDecoder)

                    1 ->
                        Bytes.Decode.map RForeign I.interfaceDecoder

                    2 ->
                        Bytes.Decode.map RKernelLocal (BD.list Chunk.chunkDecoder)

                    3 ->
                        Bytes.Decode.succeed RKernelForeign

                    _ ->
                        Bytes.Decode.fail
            )


{-| Encodes the crawl record.
-}
statusDictEncoder : StatusDict -> Bytes.Encode.Encoder
statusDictEncoder statusDict =
    BE.stdDict ModuleName.rawEncoder Utils.mVarEncoder statusDict


{-| A decoder for the crawl record.
-}
statusDictDecoder : Bytes.Decode.Decoder StatusDict
statusDictDecoder =
    BD.stdDict ModuleName.rawDecoder Utils.mVarDecoder


{-| Encodes what the details record about one of the project's own modules.
-}
localEncoder : Local -> Bytes.Encode.Encoder
localEncoder (Local localData) =
    Bytes.Encode.sequence
        [ BE.string localData.source
        , BE.list ModuleName.rawEncoder localData.deps
        , BE.bool localData.hasMain
        , BE.string localData.interface
        , BE.string localData.artifact
        , BE.stdDict ModuleName.rawEncoder importedEncoder localData.imports
        ]


{-| A decoder for what the details record about one of the project's own
modules, in the format `localEncoder` writes.
-}
localDecoder : Bytes.Decode.Decoder Local
localDecoder =
    BD.map6 (\source deps hasMain interface artifact imports -> Local { source = source, deps = deps, hasMain = hasMain, interface = interface, artifact = artifact, imports = imports })
        BD.string
        (BD.list ModuleName.rawDecoder)
        BD.bool
        BD.string
        BD.string
        (BD.stdDict ModuleName.rawDecoder importedDecoder)


{-| Encodes what a module was compiled against in one import.
-}
importedEncoder : Imported -> Bytes.Encode.Encoder
importedEncoder imported =
    Bytes.Encode.sequence
        [ BE.string imported.interface
        , BE.maybe askedPartEncoder imported.part
        ]


{-| A decoder for what `importedEncoder` writes.
-}
importedDecoder : Bytes.Decode.Decoder Imported
importedDecoder =
    Bytes.Decode.map2 Imported
        BD.string
        (BD.maybe askedPartDecoder)


{-| Encodes an asked part as its names and its hash.
-}
askedPartEncoder : AskedPart -> Bytes.Encode.Encoder
askedPartEncoder part =
    Bytes.Encode.sequence
        [ I.askedEncoder part.asked
        , BE.string part.hash
        ]


{-| A decoder for what `askedPartEncoder` writes.
-}
askedPartDecoder : Bytes.Decode.Decoder AskedPart
askedPartDecoder =
    Bytes.Decode.map2 AskedPart
        I.askedDecoder
        BD.string


{-| Encodes a verified outline.
-}
validOutlineEncoder : ValidOutline -> Bytes.Encode.Encoder
validOutlineEncoder validOutline =
    case validOutline of
        ValidApp srcDirs ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 0
                , BE.nonempty Outline.srcDirEncoder srcDirs
                ]

        ValidPkg pkg exposedList exactDeps ->
            Bytes.Encode.sequence
                [ Bytes.Encode.unsignedInt8 1
                , Pkg.nameEncoder pkg
                , BE.list ModuleName.rawEncoder exposedList
                , BE.stdDict Pkg.nameEncoder V.versionEncoder exactDeps
                ]


{-| A decoder for a verified outline.
-}
validOutlineDecoder : Bytes.Decode.Decoder ValidOutline
validOutlineDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.map ValidApp (BD.nonempty Outline.srcDirDecoder)

                    1 ->
                        Bytes.Decode.map3 ValidPkg
                            Pkg.nameDecoder
                            (BD.list ModuleName.rawDecoder)
                            (BD.stdDict Pkg.nameDecoder V.versionDecoder)

                    _ ->
                        Bytes.Decode.fail
            )


{-| Encodes a foreign module's providing packages.
-}
foreignEncoder : Foreign -> Bytes.Encode.Encoder
foreignEncoder (Foreign dep deps) =
    Bytes.Encode.sequence
        [ Pkg.nameEncoder dep
        , BE.list Pkg.nameEncoder deps
        ]


{-| A decoder for a foreign module's providing packages.
-}
foreignDecoder : Bytes.Decode.Decoder Foreign
foreignDecoder =
    Bytes.Decode.map2 Foreign
        Pkg.nameDecoder
        (BD.list Pkg.nameDecoder)


{-| Encodes the dependencies' artifacts as the details carry them: the
interfaces, then the object graph.
-}
extrasEncoder : Extras -> Bytes.Encode.Encoder
extrasEncoder extras =
    Bytes.Encode.sequence
        [ interfacesEncoder extras.interfaces
        , Opt.globalGraphEncoder extras.objects
        ]


{-| A decoder for the dependencies' artifacts as `extrasEncoder` writes them.
-}
extrasDecoder : Bytes.Decode.Decoder Extras
extrasDecoder =
    Bytes.Decode.map2 Extras
        interfacesDecoder
        Opt.globalGraphDecoder


{-| Encodes a fingerprint.
-}
fingerprintEncoder : Fingerprint -> Bytes.Encode.Encoder
fingerprintEncoder =
    BE.stdDict Pkg.nameEncoder V.versionEncoder


{-| A decoder for a fingerprint.
-}
fingerprintDecoder : Bytes.Decode.Decoder Fingerprint
fingerprintDecoder =
    BD.stdDict Pkg.nameDecoder V.versionDecoder


{-| Encodes whether docs are needed.
-}
docsStatusEncoder : DocsStatus -> Bytes.Encode.Encoder
docsStatusEncoder docsStatus =
    Bytes.Encode.unsignedInt8
        (case docsStatus of
            DocsNeeded ->
                0

            DocsNotNeeded ->
                1
        )


{-| A decoder for whether docs are needed.
-}
docsStatusDecoder : Bytes.Decode.Decoder DocsStatus
docsStatusDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.andThen
            (\idx ->
                case idx of
                    0 ->
                        Bytes.Decode.succeed DocsNeeded

                    1 ->
                        Bytes.Decode.succeed DocsNotNeeded

                    _ ->
                        Bytes.Decode.fail
            )
