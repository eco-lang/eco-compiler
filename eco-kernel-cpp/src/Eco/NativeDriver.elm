module Eco.NativeDriver exposing
    ( Settings, defaultSettings
    , lowerAndLink, lowerAndLinkConfigured, lowerAndLinkBytes
    )

{-| In-process MLIR lowering and native linking.

These functions are only meaningful when called from the unified `eco`
binary, which statically links the `EcoNativeDriverStatic` library that
provides the actual MLIR → ELF pipeline. Other front-end builds (Stage 1
guida.js, Stages 2–4 eco-boot\*.js, eco-compiler) link only a stub that
returns a Task failure if these are invoked. The bootstrap stages never
reach the call site, so the stubs stay unexercised.


# Settings

@docs Settings, defaultSettings


# Lowering

@docs lowerAndLink, lowerAndLinkConfigured, lowerAndLinkBytes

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


{-| Lower or run MLIR with the complete native options encoded as a flat JSON
object. `guestArgs` is a JSON string array forwarded only to the guest program.

Driver failures fail the task. Successful native output returns 0; JIT execution
returns the guest's nonnegative exit status, which is not a driver failure.
The original `lowerAndLink` API remains available for existing callers.

-}
lowerAndLinkConfigured : String -> String -> String -> String -> Task String Int
lowerAndLinkConfigured optionsJson mlirPath outputPath rootModule =
    Eco.Kernel.NativeDriver.lowerAndLinkConfigured optionsJson mlirPath outputPath rootModule


{-| In-memory MLIR variant: lower MLIR text bytes directly to an ELF at
`outputPath` without a temp `.mlir` file on disk, with the driver's default
settings. Used by Phase 2 of the single-binary plan.

Same failure semantics as `lowerAndLink` — fails with a `String` error
message on any pipeline-stage failure.

-}
lowerAndLinkBytes : Bytes -> String -> Task String ()
lowerAndLinkBytes bytes outputPath =
    Eco.Kernel.NativeDriver.lowerAndLinkBytes bytes outputPath
