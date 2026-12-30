module Eco.NativeDriver exposing
    ( Settings, defaultSettings
    , lowerAndLink
    , lowerAndLinkBytes
    , lowerToJar
    , Launch, Cache(..), runJit, processId, runSupported
    )

{-| Lets an Elm program turn the output of the eco compiler into something that
runs.

The output meant is MLIR, a form of code that is not yet machine code. The
_native driver_, which lowers it to machine code, is written in C++.
`lowerAndLink` makes a native binary of a program's MLIR and `lowerToJar` makes
a jar. `runJit` hands the MLIR to eco-run, a separate program that runs it in
memory. It is the last step of the command `eco run`.

What works depends on how the calling program was itself built. `lowerAndLink`,
`lowerAndLinkBytes` and `runJit` need a native program that has the native
driver linked in, as the native `eco` has. In any other native program, on the
JVM and under JavaScript, their Tasks fail. `lowerToJar` can work on all three,
and its docstring says what it needs on each.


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


{-| How far one lowering optimizes a program, and how it divides the work
between threads. For `lowerAndLink` a negative number keeps the driver's default
for that field. `runJit` reads only `optLevel`, and gives negative numbers
meanings of its own.

`optLevel` is LLVM's optimization level, 0 to 3. A number above 3 counts as 3.

`splitCodegen` is the number of parts to split the program into. 0 lets the
driver choose and 1 asks for no split. A larger number is a request: a small
program is normally not split at all.

`parallelOpt` is 1 to optimize each part on its own quickly, 2 to optimize each
part on its own in full, and 0 to optimize the program as a whole. Neither this
field nor `splitCodegen` makes a difference to a shared library, and this one
makes none to an object file that is not split.

-}
type alias Settings =
    { optLevel : Int
    , splitCodegen : Int
    , parallelOpt : Int
    }


{-| Settings that keep the native driver's default for every field: level 2, a
split the driver chooses, and each part optimized in full. With `runJit` they
leave the level to eco-run.
-}
defaultSettings : Settings
defaultSettings =
    { optLevel = -1, splitCodegen = -1, parallelOpt = -1 }


{-| Lowers the MLIR file at `mlirPath`, text or bytecode, to a native binary at
`outputPath`.

The extension of `outputPath` decides the kind of binary: `.o` gives an object
file, `.so` or `.node` a shared library, and anything else an executable. A
shared library can be made only on Linux.

`rootModule` is the name of the program's root module. It is stored in a shared
library and otherwise ignored. A `.node` file is an addon for Node.js. Its `Elm`
object holds the program under the key `rootModule`, or `Main` when `rootModule`
is `""`. A name with dots in it is still one key.

The Task needs the native driver, as the module's introduction says. When the
driver itself fails, the error holds only its return code, and the reason is
written to standard error.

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


{-| Lowers the MLIR in `bytes`, text or bytecode, to a native binary at
`outputPath`, as `lowerAndLink` does for a file with `defaultSettings` and the
root module `""`. Empty `bytes` make the Task fail.
-}
lowerAndLinkBytes : Bytes -> String -> Task String ()
lowerAndLinkBytes bytes outputPath =
    Eco.Kernel.NativeDriver.lowerAndLinkBytes bytes outputPath


{-| Lowers the MLIR file at `mlirPath`, text or bytecode, to a jar at `jarPath`
that `java -jar` runs. It holds the program's classes and those of eco's JVM
runtime. `rootModule` is ignored.

A native program lowers in its own process, and needs eco's JVM back end linked
in. On the JVM and under JavaScript the Task runs the tool `eco-jvmc`, which is
the one the environment variable `ECO_JVMC` names, or else is looked for near
the running program and then on `PATH`.

All three need eco's runtime jar. The environment variable
`ECO_JVM_RUNTIME_JAR` names it. Without that it is looked for under the
directory `ECO_RUNTIME_DIR` names, or, when that is not set either, in eco's
installation and build tree.

The error begins with `Eco.NativeDriver.lowerToJar:` and goes on with the
reason.

-}
lowerToJar : String -> String -> String -> Task String ()
lowerToJar mlirPath jarPath rootModule =
    Eco.Kernel.NativeDriver.lowerToJar mlirPath jarPath rootModule


{-| Whether eco-run may keep the machine code it makes, to reuse in later runs.

`CacheIn` names the directory to keep it in. eco-run can still decide not to use
the directory. An empty name means the same as `NoCache`.

`NoCache` turns the cache off.

-}
type Cache
    = CacheIn String
    | NoCache


{-| A program for `runJit` to run, and what to run it with.

`mlirPath` is the file with the program's MLIR. eco-run deletes it once it has
read it. `programName` is the name the program is started under, its `argv[0]`,
and `guestArgs` are the arguments after that. With an empty `programName`
eco-run uses the file name in `mlirPath` without its extension.

-}
type alias Launch =
    { mlirPath : String
    , programName : String
    , cache : Cache
    , guestArgs : List String
    }


{-| Runs a program with eco-run in place of the current one. The Task never
succeeds: once eco-run has started, this process does not come back to it. The
Task fails, saying why, when eco-run cannot be found or started, and in a
program without the native driver, which includes every program on the JVM or
under JavaScript.

On Linux and macOS eco-run takes over this process. On Windows it is started as
a second process, and this one waits for it and ends with its exit code.

eco-run is the file the environment variable `ECO_RUN` names, and it is an error
if that is not an executable file. When the variable is not set or is empty,
eco-run is looked for beside the running executable, and then in the build tree
that executable was built in, if it is still inside it.

Only `optLevel` is used of `settings`. -2 starts eco-run with `--optimize`, any
other negative number leaves the level to eco-run, and a number above 3 counts
as 3.

Once eco-run is found, and before it is started, other files beside
`launch.mlirPath` are deleted if they were last written more than a day ago and
their names match its name up to the last `-` and go on with digits and `.mlir`.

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


{-| A Task that gives the operating system's id of the running process.
-}
processId : Task Never Int
processId =
    Eco.Kernel.NativeDriver.processId


{-| A Task that fails, with a message for the user, in a native program built
for Windows with `eco run` turned off, and succeeds in every other program.

Success does not mean that `runJit` will work: on the JVM and under JavaScript
this Task succeeds, and `runJit` always fails.

-}
runSupported : Task String ()
runSupported =
    Eco.Kernel.NativeDriver.runSupported
