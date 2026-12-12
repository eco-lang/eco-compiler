module Eco.NativeDriver exposing
    ( Settings, defaultSettings
    , lowerAndLink
    , lowerAndLinkBytes
    , lowerToJar
    )

{-| In-process MLIR lowering and native linking, and lowering to a runnable jar.

The native functions are only meaningful when called from the unified `eco`
binary, which statically links the `EcoNativeDriverStatic` library that
provides the actual MLIR → ELF pipeline. Other front-end builds (Stage 1
guida.js, Stages 2–4 eco-boot*.js, eco-compiler) link only a stub that
returns a Task failure if these are invoked. The bootstrap stages never
reach the call site, so the stubs stay unexercised.


# Settings

@docs Settings, defaultSettings


# Lowering

@docs lowerAndLink, lowerAndLinkBytes


# JVM

@docs lowerToJar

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
