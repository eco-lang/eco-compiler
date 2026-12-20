module Eco.NativeDriver exposing
    ( Settings, defaultSettings
    , lowerAndLink
    , lowerAndLinkBytes
    , lowerToJar
    , Launch, Cache(..), runJit, processId, runSupported
    )

{-| In-process MLIR lowering and native linking, lowering to a runnable jar,
and handing a program to eco-run, which runs it in memory (`eco run`).

The native functions are only meaningful when called from the unified `eco`
binary, which statically links the `EcoNativeDriverStatic` library that
provides the actual MLIR → ELF pipeline. Other front-end builds (Stage 1
guida.js, Stages 2–4 eco-boot*.js, eco-compiler) link only a stub that
returns a Task failure if these are invoked. The bootstrap stages never
reach the call site, so the stubs stay unexercised.

`runJit` is the last step of `eco run` (plans/eco-run-jit-09-cli.md): it
replaces the `eco` process with eco-run. `processId` names the hand-off file
it reads, and `runSupported` says whether this build may start it at all.
Only the unified `eco` has a working `runJit`; in the JavaScript `eco` it fails
after the MLIR is written, and `processId` and `runSupported` work everywhere.


# Settings

@docs Settings, defaultSettings


# Lowering

@docs lowerAndLink, lowerAndLinkBytes


# JVM

@docs lowerToJar


# Running a program

@docs Launch, Cache, runJit, processId, runSupported

-}

import Bytes exposing (Bytes)
import Eco.Kernel.NativeDriver
import Task exposing (Task)


{-| The backend settings of one lowering, `EcoNativeOptions` in
`runtime/src/codegen/EcoNativeDriver.h`: `optLevel` 0 to 3 (above 3 is 3),
`splitCodegen` 0 for automatic, 1 for none or a partition count, and
`parallelOpt` 0 for the None tier, 1 for Dev and 2 for Cgu. A negative value
keeps the driver's default for that setting.
-}
type alias Settings =
    { optLevel : Int
    , splitCodegen : Int
    , parallelOpt : Int
    }


{-| The driver's defaults: every setting -1.
-}
defaultSettings : Settings
defaultSettings =
    { optLevel = -1, splitCodegen = -1, parallelOpt = -1 }


{-| Lower the MLIR text at `mlirPath` to an ELF executable at `outputPath`,
with the backend `settings`.

`rootModule` is the program's root module name (e.g. "Top"). It is baked
into the output as the `__eco_root_module` symbol so the N-API addon
exposes the app at `Elm.<RootModule>` — the same path host JS uses with
the JS target. Pass "" to omit the symbol (the addon falls back to "Main").

Runs the full pipeline in-process: parse MLIR, run the Eco → LLVM pass
pipeline, translate to LLVM IR, run RS4GC + opt + object emission, then
link via the system `ld` with the runtime and kernel static libraries
baked into the binary.

Fails with a `String` error message if any pipeline stage returns
nonzero. The most common failure is the "native driver unavailable"
case (rc=-1) — returned when this binary doesn't link
EcoNativeDriverStatic and only the weak stub of
`eco_native_lower_and_link` is present (e.g. eco-compiler, or any
AOT-compiled user program produced by `eco`).
-}
lowerAndLink : Settings -> String -> String -> String -> Task String ()
lowerAndLink settings mlirPath outputPath rootModule =
    Eco.Kernel.NativeDriver.lowerAndLink
        settings.optLevel
        settings.splitCodegen
        settings.parallelOpt
        mlirPath
        outputPath
        rootModule


{-| In-memory MLIR variant: lower MLIR text bytes directly to an ELF at
`outputPath` without a temp `.mlir` file on disk, with the driver's default
settings. Used by Phase 2 of the single-binary plan.

Same failure semantics as `lowerAndLink` — fails with a `String` error
message on any pipeline-stage failure.
-}
lowerAndLinkBytes : Bytes -> String -> Task String ()
lowerAndLinkBytes bytes outputPath =
    Eco.Kernel.NativeDriver.lowerAndLinkBytes bytes outputPath


{-| Lower the eco MLIR file at `mlirPath` (text or bytecode) to a runnable jar
at `jarPath`: the program's classes plus the JVM runtime's, Main-Class
`eco.program.Main`, so `java -jar jarPath` runs it (plans/jvm-phase2-08-driver.md).

`rootModule` is the program's root module name; it is not baked into the jar
(the main class is always `eco.program.Main`) and is taken for parity with
`lowerAndLink`.

Each host does the lowering its own way. The unified `eco` runs it in process
(`eco_jvm_lower_to_jar`, linked from `EcoJvmDriverStatic`); the JavaScript and
JVM hosts run the `eco-jvmc` tool, found through the `ECO_JVMC` environment
variable, then beside the compiler, then on `PATH`. The runtime jar is
`ECO_JVM_RUNTIME_JAR` when set, else the installation's
`lib/eco-runtime/jvm/eco-runtime.jar`, else the build tree's.

Fails with a `String` beginning `Eco.NativeDriver.lowerToJar: `, followed by
`eco-jvmc`'s error lines when the lowering rejects the program.

-}
lowerToJar : String -> String -> String -> Task String ()
lowerToJar mlirPath jarPath rootModule =
    Eco.Kernel.NativeDriver.lowerToJar mlirPath jarPath rootModule


{-| Where eco-run keeps compiled objects between runs, or no cache at all.
-}
type Cache
    = CacheIn String
    | NoCache


{-| What `runJit` hands to eco-run: the MLIR file, the guest's argv[0], the
cache, and the guest's other arguments.
-}
type alias Launch =
    { mlirPath : String
    , programName : String
    , cache : Cache
    , guestArgs : List String
    }


{-| Replace this process with eco-run running the program in `launch.mlirPath`
(plans/eco-run-jit-09-cli.md). It never succeeds: on success the process is
eco-run's, which exits with the program's status.

eco-run is looked for as the `ECO_RUN` environment variable, then beside the
running executable, then in the build tree this executable was built in, when
it lies inside that tree. It is started as
`eco-run -O<optLevel> --program-name=<programName> (--cache-dir=<dir> | --no-cache) --delete-input <mlirPath> -- <guestArgs>`:
`CacheIn dir` becomes `--cache-dir=<dir>` and `NoCache` becomes `--no-cache`.
Only `settings.optLevel` is passed; eco-run lowers each part of the program on
its first call, so `splitCodegen` and `parallelOpt` are not used. Two negative
values are codes (`runtime/src/codegen/EcoNativeAPI.h`): `-2` sends
`--optimize` in the place of `-O<optLevel>` (eco-run then starts at `-O0` and
compiles hot parts again at `-O2`), and any other negative value leaves the
level out.

Fails with a `String` saying why eco-run could not be found or started. Only
the unified `eco` (Stage 9) has a working implementation; elsewhere it fails
with a message naming the kept MLIR file or the missing native driver.

-}
runJit : Settings -> Launch -> Task String Never
runJit settings launch =
    Eco.Kernel.NativeDriver.runJit
        settings.optLevel
        launch.mlirPath
        launch.programName
        (case launch.cache of
            CacheIn dir ->
                dir

            NoCache ->
                ""
        )
        launch.guestArgs
        |> Task.andThen (\() -> Task.fail "Eco.NativeDriver.runJit: eco-run returned control to eco")


{-| The operating system's id of this process (under the JavaScript `eco`,
Node's).
-}
processId : Task Never Int
processId =
    Eco.Kernel.NativeDriver.processId


{-| Fails with `eco run is not supported on Windows yet` on Windows when `eco`
was built with the CMake option `ECO_RUN_WINDOWS=OFF` (the default is ON), and
succeeds otherwise. It always succeeds in the JavaScript `eco`.
-}
runSupported : Task String ()
runSupported =
    Eco.Kernel.NativeDriver.runSupported
