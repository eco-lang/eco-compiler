module Builder.ParallelBuild exposing
    ( WorkItem
    , Outcome
    , precompileWaves
    , runBatchWorker
    )

{-| Parallel per-module compilation using a persistent pool of spawned
`eco _compile-batch` worker processes.

Each worker runs in its own OS process (separate heap, single mutator per
`HEAP_007`, started once via `ChildProcess.run` rather than `fork`), decodes
`d.dat` once at startup, caches module `.eci` interfaces in memory across all
waves, and compiles assigned modules from each topological wave of the
dependency DAG directly to `.eci` and `.ecot` / `.eco` files on disk.

When running on JavaScript, on Windows, with `ECO_PARALLEL_BUILD=0`, or when
fewer than 8 modules need compilation, `precompileWaves` is a no-op and the
caller compiles everything in-process as before. Any module that fails in a
worker is left un-precompiled so the coordinator compiles it in-process to
produce the full error report.

@docs WorkItem, Outcome, precompileWaves, runBatchWorker

-}

import Builder.Deps.Details as Details
import Builder.File as File
import Builder.Stuff as Stuff
import Bytes.Decode
import Bytes.Encode
import ChildProcess
import Compiler.Compile as Compile
import Compiler.Elm.ModuleName as ModuleName
import Compiler.Elm.Package as Pkg
import Compiler.IR.Canonical.Interface as I
import Compiler.IR.Optimized as Opt
import Compiler.IR.Source as Src
import Compiler.IR.Typed.ModuleArtifact as TMod
import Compiler.Parse.Module as Parse
import Data.Map
import Dict exposing (Dict)
import FileSystem
import Process
import Set exposing (Set)
import System
import System.IO as IO exposing (FilePath)
import System.OsPath as OsPath
import Task exposing (Task)
import Utils.Main as Utils


{-| One dirty module eligible for out-of-process compilation.
-}
type alias WorkItem =
    { name : ModuleName.Raw
    , path : FilePath
    , deps : List ModuleName.Raw
    , sizeHint : Int
    }


{-| What a worker reports for a module it compiled cleanly: whether its `.eci`
interface changed compared to the previous file on disk.
-}
type alias Outcome =
    { changed : Bool
    }


type alias Config =
    { enabled : Bool
    , root : FilePath
    , maybeBuildDir : Maybe String
    , details : Details.Details
    , projectType : Parse.ProjectType
    , needsTypedOpt : Bool
    , items : Dict ModuleName.Raw WorkItem
    }


{-| Compiles waves of independent dirty modules in parallel across a persistent
pool of spawned `eco _compile-batch` workers, returning the modules that
compiled cleanly.

Only runs when `enabled` is `True`, the running program is a native binary on a
non-Windows platform, `ECO_PARALLEL_BUILD` is not `"0"`, and at least 8 dirty
modules with parallelism exist.
-}
precompileWaves : Config -> Task Never (Dict ModuleName.Raw Outcome)
precompileWaves cfg =
    if not cfg.enabled || Dict.size cfg.items < 8 then
        Task.succeed Dict.empty

    else
        Utils.envLookupEnv "ECO_PARALLEL_BUILD"
            |> Task.andThen
                (\envFlag ->
                    if envFlag == Just "0" then
                        Task.succeed Dict.empty

                    else
                        IO.environment
                            |> Task.andThen
                                (\sysEnv ->
                                    let
                                        appPath : String
                                        appPath =
                                            OsPath.fromPath sysEnv.platform sysEnv.applicationPath

                                        isNativeSupported : Bool
                                        isNativeSupported =
                                            sysEnv.platform
                                                /= System.Win32
                                                && appPath
                                                /= ""
                                                && appPath
                                                /= "."
                                                && not (String.endsWith ".js" appPath)
                                                && not (String.endsWith "/node" appPath)
                                    in
                                    if not isNativeSupported then
                                        Task.succeed Dict.empty

                                    else
                                        let
                                            waves : List (List WorkItem)
                                            waves =
                                                computeWaves cfg.items

                                            maxWave : Int
                                            maxWave =
                                                List.foldl (\w acc -> max (List.length w) acc) 0 waves
                                        in
                                        if maxWave < 2 then
                                            Task.succeed Dict.empty

                                        else
                                            let
                                                workerCount : Int
                                                workerCount =
                                                    min 8 (max 2 (min maxWave (Dict.size cfg.items // 4)))
                                            in
                                            ensureDetailsOnDisk cfg.root cfg.maybeBuildDir cfg.details
                                                |> Task.andThen
                                                    (\_ ->
                                                        runWithWorkerPool sysEnv.platform appPath cfg workerCount waves
                                                    )
                                )
                )


{-| Ensures `d.dat` exists on disk so workers can read dependency interfaces and
foreign module mappings once at startup.
-}
ensureDetailsOnDisk : FilePath -> Maybe String -> Details.Details -> Task Never ()
ensureDetailsOnDisk root maybeBuildDir details =
    let
        detailsPath : FilePath
        detailsPath =
            Stuff.detailsWithBuildDir root maybeBuildDir
    in
    File.exists detailsPath
        |> Task.andThen
            (\exists ->
                if exists then
                    Task.succeed ()

                else
                    File.writeBinary Details.detailsEncoder detailsPath details
            )


{-| Partitions `items` into topological waves: wave 0 has no dependencies in
`items`, wave 1 depends only on wave 0, and so on.
-}
computeWaves : Dict ModuleName.Raw WorkItem -> List (List WorkItem)
computeWaves items =
    computeWavesHelp items Set.empty []


computeWavesHelp : Dict ModuleName.Raw WorkItem -> Set ModuleName.Raw -> List (List WorkItem) -> List (List WorkItem)
computeWavesHelp remaining done revWaves =
    if Dict.isEmpty remaining then
        List.reverse revWaves

    else
        let
            isReady : WorkItem -> Bool
            isReady item =
                List.all (\dep -> not (Dict.member dep remaining) || Set.member dep done) item.deps

            ( ready, rest ) =
                Dict.partition (\_ item -> isReady item) remaining
        in
        if Dict.isEmpty ready then
            -- Cycle or unresolvable dependency: stop here and let Build.elm handle it.
            List.reverse revWaves

        else
            let
                readyList : List WorkItem
                readyList =
                    Dict.values ready
                        |> List.sortBy (\item -> negate item.sizeHint)

                nextDone : Set ModuleName.Raw
                nextDone =
                    Dict.foldl (\k _ acc -> Set.insert k acc) done ready
            in
            computeWavesHelp rest nextDone (readyList :: revWaves)



-- ====== PERSISTENT WORKER POOL (COORDINATOR) ======


runWithWorkerPool : System.Platform -> String -> Config -> Int -> List (List WorkItem) -> Task Never (Dict ModuleName.Raw Outcome)
runWithWorkerPool platform appPath cfg workerCount waves =
    FileSystem.makeTempDirectory "eco-pbuild"
        |> Task.map (\p -> Just (OsPath.fromPath platform p))
        |> Task.onError (\_ -> Task.succeed Nothing)
        |> Task.andThen
            (\maybeJobDir ->
                case maybeJobDir of
                    Nothing ->
                        Task.succeed Dict.empty

                    Just jobDir ->
                        let
                            workerIds : List Int
                            workerIds =
                                List.range 0 (workerCount - 1)

                            initSeqs : Dict Int Int
                            initSeqs =
                                List.foldl (\k acc -> Dict.insert k 0 acc) Dict.empty workerIds
                        in
                        spawnWorkers appPath cfg jobDir workerIds
                            |> Task.andThen
                                (\doneMVars ->
                                    dispatchWaves jobDir workerCount waves initSeqs Dict.empty
                                        |> Task.andThen
                                            (\( finalSeqs, outcomes ) ->
                                                shutdownWorkers jobDir workerIds finalSeqs doneMVars
                                                    |> Task.map (\_ -> outcomes)
                                            )
                                )
            )


spawnWorkers : String -> Config -> FilePath -> List Int -> Task Never (List (IO.MVar ()))
spawnWorkers appPath cfg jobDir workerIds =
    let
        buildDirArg : String
        buildDirArg =
            Maybe.withDefault "-" cfg.maybeBuildDir

        typedArg : String
        typedArg =
            if cfg.needsTypedOpt then
                "1"

            else
                "0"

        projArg : String
        projArg =
            encodeProjectType cfg.projectType

        defaultOpts =
            ChildProcess.defaultRunOptions

        opts : ChildProcess.RunOptions
        opts =
            { defaultOpts
                | shell = ChildProcess.NoShell
                , maximumBytesWrittenToStreams = 0
            }

        spawnOne : Int -> Task Never (IO.MVar ())
        spawnOne workerId =
            Utils.newEmptyMVar
                |> Task.andThen
                    (\doneMVar ->
                        let
                            args =
                                [ "_compile-batch"
                                , cfg.root
                                , buildDirArg
                                , typedArg
                                , projArg
                                , jobDir
                                , String.fromInt workerId
                                ]
                        in
                        Utils.forkIO
                            (ChildProcess.run appPath args opts
                                |> Task.map (\_ -> ())
                                |> Task.onError (\_ -> Task.succeed ())
                                |> Task.andThen (\_ -> Utils.putMVar unitEncoder doneMVar ())
                            )
                            |> Task.map (\_ -> doneMVar)
                    )
    in
    traverseTasks spawnOne workerIds


dispatchWaves :
    FilePath
    -> Int
    -> List (List WorkItem)
    -> Dict Int Int
    -> Dict ModuleName.Raw Outcome
    -> Task Never ( Dict Int Int, Dict ModuleName.Raw Outcome )
dispatchWaves jobDir workerCount waves seqs acc =
    case waves of
        [] ->
            Task.succeed ( seqs, acc )

        wave :: rest ->
            let
                n : Int
                n =
                    List.length wave

                hasParallelismAhead : Bool
                hasParallelismAhead =
                    List.any (\w -> List.length w >= 2) rest
            in
            if n < 2 && not hasParallelismAhead then
                -- Only single-module tail waves left; let coordinator compile them in-process.
                Task.succeed ( seqs, acc )

            else
                let
                    activeCount : Int
                    activeCount =
                        min workerCount n

                    assignments : List ( Int, List WorkItem )
                    assignments =
                        splitRoundRobinIndexed activeCount wave

                    ( dispatches, nextSeqs ) =
                        List.foldl
                            (\( workerId, batch ) ( revD, sq ) ->
                                let
                                    seq =
                                        Maybe.withDefault 0 (Dict.get workerId sq)
                                in
                                ( ( workerId, seq, batch ) :: revD
                                , Dict.insert workerId (seq + 1) sq
                                )
                            )
                            ( [], seqs )
                            assignments
                in
                sendBatches jobDir dispatches
                    |> Task.andThen (\_ -> collectBatches jobDir dispatches)
                    |> Task.andThen
                        (\waveOutcomes ->
                            let
                                merged =
                                    Dict.union waveOutcomes acc
                            in
                            if Dict.size waveOutcomes < n then
                                Task.succeed ( nextSeqs, merged )

                            else
                                dispatchWaves jobDir workerCount rest nextSeqs merged
                        )


sendBatches : FilePath -> List ( Int, Int, List WorkItem ) -> Task Never ()
sendBatches jobDir dispatches =
    traverseTasks
        (\( workerId, seq, batch ) ->
            let
                payload =
                    List.map (\item -> item.name ++ "=" ++ item.path) batch
                        |> String.join "\n"
            in
            atomicWriteText (workerInPath jobDir workerId seq) payload
        )
        dispatches
        |> Task.map (\_ -> ())


collectBatches : FilePath -> List ( Int, Int, List WorkItem ) -> Task Never (Dict ModuleName.Raw Outcome)
collectBatches jobDir dispatches =
    traverseTasks
        (\( workerId, seq, _ ) ->
            let
                outPath =
                    workerOutPath jobDir workerId seq
            in
            waitForFile outPath 60000
                |> Task.andThen
                    (\found ->
                        if found then
                            File.readUtf8 outPath
                                |> Task.map parseWorkerOutput

                        else
                            Task.succeed Dict.empty
                    )
        )
        dispatches
        |> Task.map (List.foldl Dict.union Dict.empty)


shutdownWorkers : FilePath -> List Int -> Dict Int Int -> List (IO.MVar ()) -> Task Never ()
shutdownWorkers jobDir workerIds seqs doneMVars =
    traverseTasks
        (\workerId ->
            let
                seq =
                    Maybe.withDefault 0 (Dict.get workerId seqs)
            in
            atomicWriteText (workerInPath jobDir workerId seq) "DONE"
        )
        workerIds
        |> Task.andThen
            (\_ ->
                traverseTasks
                    (\mvar ->
                        Utils.readMVar unitDecoder mvar
                            |> Task.andThen (\_ -> Utils.dropMVar mvar)
                    )
                    doneMVars
            )
        |> Task.andThen
            (\_ ->
                FileSystem.remove { recursive = True } (OsPath.toPath jobDir)
                    |> Task.map (\_ -> ())
                    |> Task.onError (\_ -> Task.succeed ())
            )


splitRoundRobinIndexed : Int -> List WorkItem -> List ( Int, List WorkItem )
splitRoundRobinIndexed k items =
    let
        step : WorkItem -> ( Int, Dict Int (List WorkItem) ) -> ( Int, Dict Int (List WorkItem) )
        step item ( idx, buckets ) =
            let
                b =
                    modBy k idx

                existing =
                    Maybe.withDefault [] (Dict.get b buckets)
            in
            ( idx + 1, Dict.insert b (item :: existing) buckets )
    in
    List.foldl step ( 0, Dict.empty ) items
        |> Tuple.second
        |> Dict.toList
        |> List.filter (\( _, batch ) -> not (List.isEmpty batch))


parseWorkerOutput : String -> Dict ModuleName.Raw Outcome
parseWorkerOutput text =
    String.lines text
        |> List.foldl
            (\line acc ->
                case String.split "\t" line of
                    [ "OK", modName, changedFlag ] ->
                        Dict.insert modName { changed = changedFlag == "1" } acc

                    _ ->
                        acc
            )
            Dict.empty



-- ====== WORKER ENTRY POINT ======


{-| Runs inside a persistent `eco _compile-batch ...` worker process.

Arguments: `<root> <buildDirOrDash> <typed01> <projectType> <jobDir> <workerId>`
-}
runBatchWorker : List String -> Task Never ()
runBatchWorker args =
    case args of
        [ root, buildDirArg, typedArg, projArg, jobDir, workerIdStr ] ->
            let
                maybeBuildDir : Maybe String
                maybeBuildDir =
                    if buildDirArg == "-" then
                        Nothing

                    else
                        Just buildDirArg

                needsTypedOpt : Bool
                needsTypedOpt =
                    typedArg == "1"

                projectType : Parse.ProjectType
                projectType =
                    decodeProjectType projArg

                pkg : Pkg.Name
                pkg =
                    case projectType of
                        Parse.Package p ->
                            p

                        Parse.Application ->
                            Pkg.dummyName

                        Parse.KernelApplication p ->
                            p

                workerId : Int
                workerId =
                    Maybe.withDefault 0 (String.toInt workerIdStr)
            in
            File.readBinary Details.detailsDecoder (Stuff.detailsWithBuildDir root maybeBuildDir)
                |> Task.andThen
                    (\maybeDetails ->
                        case maybeDetails of
                            Nothing ->
                                Task.succeed ()

                            Just (Details.Details detailsData) ->
                                let
                                    loadDepIfaces : Task Never (Maybe Details.Interfaces)
                                    loadDepIfaces =
                                        case detailsData.extras of
                                            Details.ArtifactsFresh ifaces _ ->
                                                Task.succeed (Just ifaces)

                                            Details.ArtifactsCached ->
                                                File.readBinary Details.interfacesDecoder
                                                    (Stuff.interfacesWithBuildDir root maybeBuildDir)
                                in
                                loadDepIfaces
                                    |> Task.andThen
                                        (\maybeIfaces ->
                                            case maybeIfaces of
                                                Nothing ->
                                                    Task.succeed ()

                                                Just depIfaces ->
                                                    workerLoop
                                                        { root = root
                                                        , maybeBuildDir = maybeBuildDir
                                                        , projectType = projectType
                                                        , pkg = pkg
                                                        , needsTypedOpt = needsTypedOpt
                                                        , foreignMap = detailsData.foreigns
                                                        , depIfaces = depIfaces
                                                        , jobDir = jobDir
                                                        , workerId = workerId
                                                        }
                                                        0
                                                        Dict.empty
                                        )
                    )

        _ ->
            Task.succeed ()


type alias WorkerEnv =
    { root : FilePath
    , maybeBuildDir : Maybe String
    , projectType : Parse.ProjectType
    , pkg : Pkg.Name
    , needsTypedOpt : Bool
    , foreignMap : Dict ModuleName.Raw Details.Foreign
    , depIfaces : Details.Interfaces
    , jobDir : FilePath
    , workerId : Int
    }


workerLoop : WorkerEnv -> Int -> Dict ModuleName.Raw I.Interface -> Task Never ()
workerLoop env seq ifaceCache =
    let
        inPath =
            workerInPath env.jobDir env.workerId seq
    in
    waitForFile inPath 60000
        |> Task.andThen
            (\found ->
                if not found then
                    Task.succeed ()

                else
                    File.readUtf8 inPath
                        |> Task.andThen
                            (\content ->
                                if String.trim content == "DONE" then
                                    Task.succeed ()

                                else
                                    let
                                        specs =
                                            String.lines content
                                                |> List.filter (not << String.isEmpty)
                                    in
                                    compileSpecs env ifaceCache [] specs
                                        |> Task.andThen
                                            (\( revLines, nextCache ) ->
                                                let
                                                    outText =
                                                        String.join "\n" (List.reverse revLines)
                                                in
                                                atomicWriteText (workerOutPath env.jobDir env.workerId seq) outText
                                                    |> Task.andThen (\_ -> workerLoop env (seq + 1) nextCache)
                                            )
                            )
            )


compileSpecs :
    WorkerEnv
    -> Dict ModuleName.Raw I.Interface
    -> List String
    -> List String
    -> Task Never ( List String, Dict ModuleName.Raw I.Interface )
compileSpecs env ifaceCache revLines specs =
    case specs of
        [] ->
            Task.succeed ( revLines, ifaceCache )

        spec :: rest ->
            case splitOnce "=" spec of
                Nothing ->
                    compileSpecs env ifaceCache revLines rest

                Just ( modName, path ) ->
                    compileOneSpec env ifaceCache modName path
                        |> Task.andThen
                            (\( line, nextCache ) ->
                                compileSpecs env nextCache (line :: revLines) rest
                            )


compileOneSpec :
    WorkerEnv
    -> Dict ModuleName.Raw I.Interface
    -> ModuleName.Raw
    -> FilePath
    -> Task Never ( String, Dict ModuleName.Raw I.Interface )
compileOneSpec env ifaceCache modName path =
    File.readUtf8 path
        |> Task.andThen
            (\source ->
                case Parse.fromByteString env.projectType source of
                    Err _ ->
                        Task.succeed ( "ERR\t" ++ modName, ifaceCache )

                    Ok ((Src.Module srcData) as modul) ->
                        let
                            importNames : List ModuleName.Raw
                            importNames =
                                List.map Src.getImportName srcData.imports
                        in
                        resolveImports env.root env.maybeBuildDir env.foreignMap env.depIfaces ifaceCache Dict.empty importNames
                            |> Task.andThen
                                (\maybeResolved ->
                                    case maybeResolved of
                                        Nothing ->
                                            Task.succeed ( "ERR\t" ++ modName, ifaceCache )

                                        Just ( ifaces, nextCache ) ->
                                            if env.needsTypedOpt then
                                                Compile.compileTyped env.pkg ifaces modul
                                                    |> Task.andThen
                                                        (\res ->
                                                            case res of
                                                                Err _ ->
                                                                    Task.succeed ( "ERR\t" ++ modName, nextCache )

                                                                Ok (Compile.TypedArtifacts ta) ->
                                                                    let
                                                                        iface =
                                                                            I.fromModule env.pkg ta.canonical ta.annotations

                                                                        typedArtifact =
                                                                            { typedGraph = ta.typedObjects
                                                                            , typeEnv = ta.typeEnv
                                                                            }
                                                                    in
                                                                    writeWorkerArtifacts env.root env.maybeBuildDir modName iface Nothing (Just typedArtifact)
                                                                        |> Task.map (\changed -> ( formatOk modName changed, Dict.insert modName iface nextCache ))
                                                        )

                                            else
                                                Compile.compile env.pkg ifaces modul
                                                    |> Task.andThen
                                                        (\res ->
                                                            case res of
                                                                Err _ ->
                                                                    Task.succeed ( "ERR\t" ++ modName, nextCache )

                                                                Ok (Compile.Artifacts canonical annotations objects) ->
                                                                    let
                                                                        iface =
                                                                            I.fromModule env.pkg canonical annotations
                                                                    in
                                                                    writeWorkerArtifacts env.root env.maybeBuildDir modName iface (Just objects) Nothing
                                                                        |> Task.map (\changed -> ( formatOk modName changed, Dict.insert modName iface nextCache ))
                                                        )
                                )
            )


formatOk : ModuleName.Raw -> Bool -> String
formatOk modName changed =
    "OK\t"
        ++ modName
        ++ "\t"
        ++ (if changed then
                "1"

            else
                "0"
           )


writeWorkerArtifacts :
    FilePath
    -> Maybe String
    -> ModuleName.Raw
    -> I.Interface
    -> Maybe Opt.LocalGraph
    -> Maybe TMod.TypedModuleArtifact
    -> Task Never Bool
writeWorkerArtifacts root maybeBuildDir modName iface maybeUntyped maybeTyped =
    let
        eciPath : FilePath
        eciPath =
            Stuff.eciWithBuildDir root maybeBuildDir modName
    in
    File.readBinary I.interfaceDecoder eciPath
        |> Task.andThen
            (\maybeOld ->
                let
                    changed : Bool
                    changed =
                        maybeOld /= Just iface
                in
                (if changed then
                    File.writeBinary I.interfaceEncoder eciPath iface

                 else
                    Task.succeed ()
                )
                    |> Task.andThen
                        (\_ ->
                            case maybeUntyped of
                                Just objects ->
                                    File.writeBinary Opt.localGraphEncoder (Stuff.ecoWithBuildDir root maybeBuildDir modName) objects

                                Nothing ->
                                    Task.succeed ()
                        )
                    |> Task.andThen
                        (\_ ->
                            case maybeTyped of
                                Just artifact ->
                                    File.writeBinary TMod.typedModuleArtifactEncoder (Stuff.ecotWithBuildDir root maybeBuildDir modName) artifact

                                Nothing ->
                                    Task.succeed ()
                        )
                    |> Task.map (\_ -> changed)
            )


resolveImports :
    FilePath
    -> Maybe String
    -> Dict ModuleName.Raw Details.Foreign
    -> Details.Interfaces
    -> Dict ModuleName.Raw I.Interface
    -> Dict ModuleName.Raw I.Interface
    -> List ModuleName.Raw
    -> Task Never (Maybe ( Dict ModuleName.Raw I.Interface, Dict ModuleName.Raw I.Interface ))
resolveImports root maybeBuildDir foreignMap depIfaces cache acc names =
    case names of
        [] ->
            Task.succeed (Just ( acc, cache ))

        dep :: rest ->
            if String.startsWith "Elm.Kernel." dep || String.startsWith "Eco.Kernel." dep then
                resolveImports root maybeBuildDir foreignMap depIfaces cache acc rest

            else
                case Dict.get dep cache of
                    Just iface ->
                        resolveImports root maybeBuildDir foreignMap depIfaces cache (Dict.insert dep iface acc) rest

                    Nothing ->
                        case Dict.get dep foreignMap of
                            Just (Details.Foreign home []) ->
                                case Data.Map.get ModuleName.toComparableCanonical (ModuleName.Canonical home dep) depIfaces of
                                    Just (I.Public iface) ->
                                        resolveImports root maybeBuildDir foreignMap depIfaces cache (Dict.insert dep iface acc) rest

                                    _ ->
                                        Task.succeed Nothing

                            Just (Details.Foreign _ (_ :: _)) ->
                                Task.succeed Nothing

                            Nothing ->
                                File.readBinary I.interfaceDecoder (Stuff.eciWithBuildDir root maybeBuildDir dep)
                                    |> Task.andThen
                                        (\maybeIface ->
                                            case maybeIface of
                                                Just iface ->
                                                    resolveImports root
                                                        maybeBuildDir
                                                        foreignMap
                                                        depIfaces
                                                        (Dict.insert dep iface cache)
                                                        (Dict.insert dep iface acc)
                                                        rest

                                                Nothing ->
                                                    Task.succeed Nothing
                                        )



-- ====== IPC & HELPERS ======


workerInPath : FilePath -> Int -> Int -> FilePath
workerInPath jobDir workerId seq =
    jobDir ++ "/w" ++ String.fromInt workerId ++ "-" ++ String.fromInt seq ++ ".in"


workerOutPath : FilePath -> Int -> Int -> FilePath
workerOutPath jobDir workerId seq =
    jobDir ++ "/w" ++ String.fromInt workerId ++ "-" ++ String.fromInt seq ++ ".out"


atomicWriteText : FilePath -> String -> Task Never ()
atomicWriteText targetPath content =
    let
        tmpPath =
            targetPath ++ ".tmp"
    in
    File.writeUtf8 tmpPath content
        |> Task.andThen
            (\_ ->
                FileSystem.move (OsPath.toPath targetPath) (OsPath.toPath tmpPath)
                    |> Task.map (\_ -> ())
                    |> Task.onError (\_ -> Task.succeed ())
            )


waitForFile : FilePath -> Int -> Task Never Bool
waitForFile path remaining =
    if remaining <= 0 then
        Task.succeed False

    else
        File.exists path
            |> Task.andThen
                (\exists ->
                    if exists then
                        Task.succeed True

                    else
                        Process.sleep 2
                            |> Task.andThen (\_ -> waitForFile path (remaining - 1))
                )


unitEncoder : () -> Bytes.Encode.Encoder
unitEncoder _ =
    Bytes.Encode.unsignedInt8 1


unitDecoder : Bytes.Decode.Decoder ()
unitDecoder =
    Bytes.Decode.unsignedInt8
        |> Bytes.Decode.map (\_ -> ())


encodeProjectType : Parse.ProjectType -> String
encodeProjectType pt =
    case pt of
        Parse.Application ->
            "app"

        Parse.Package ( author, project ) ->
            "pkg:" ++ author ++ "/" ++ project

        Parse.KernelApplication ( author, project ) ->
            "kapp:" ++ author ++ "/" ++ project


decodeProjectType : String -> Parse.ProjectType
decodeProjectType s =
    if String.startsWith "pkg:" s then
        case splitOnce "/" (String.dropLeft 4 s) of
            Just ( a, p ) ->
                Parse.Package ( a, p )

            Nothing ->
                Parse.Application

    else if String.startsWith "kapp:" s then
        case splitOnce "/" (String.dropLeft 5 s) of
            Just ( a, p ) ->
                Parse.KernelApplication ( a, p )

            Nothing ->
                Parse.Application

    else
        Parse.Application


splitOnce : String -> String -> Maybe ( String, String )
splitOnce sep str =
    case String.indexes sep str of
        idx :: _ ->
            Just ( String.left idx str, String.dropLeft (idx + String.length sep) str )

        [] ->
            Nothing


traverseTasks : (a -> Task Never b) -> List a -> Task Never (List b)
traverseTasks f xs =
    List.foldr
        (\x acc ->
            Task.andThen (\y -> Task.map (\ys -> y :: ys) acc) (f x)
        )
        (Task.succeed [])
        xs
