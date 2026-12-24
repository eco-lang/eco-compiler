module System.IO exposing
    ( Program, Model, Msg, run, runOrHandOver
    , environment
    , FilePath, Handle(..)
    , stdout, stderr
    , writeString, writeBytes
    , LockSharedExclusive(..)
    , write
    , writeLn, print, printLn, readLine, flush, isTerminal
    , crashOnError
    , MVar(..)
    , Stream, ChItem(..)
    )

{-| The compiler does its work in a `Task`, and Elm runs programs, not tasks.
This module turns a task into a headless program that can be run. It also has a
few console and file operations, built on eco/system's `System`, `Stream`,
`Terminal` and `FileSystem` modules, and defines some types for MVars, channels
and file locks.

`run` builds the program. Its model holds nothing that matters and each of its
messages is a task to perform. Once the task it was given completes, the
program goes on performing the empty task `Task.succeed ()` without end, so
completing the task does not end the program.

`runOrHandOver` builds a program that may instead hand the whole run over to
another executable: it first performs a _dispatch_ task, and when that names a
program, it starts it with eco/system's `ChildProcess.spawn`, sharing this
program's standard streams, and ends with the exit code `spawn` reports.
`ChildProcess.run`, which is a task, would not do: it gives the child no input
and collects its output.

The program reaches its standard streams through `environment`, eco/system's
`System.environment`, since its flags are `()` and not a `System.Environment`. A
_handle_ names standard output or standard error, and `stdout` and `stderr` are
the two there are.

Console output is best-effort. `write`, `writeLn`, `print` and `printLn` cannot
fail: an error from the write is discarded and the task succeeds. The task
completes once the write has succeeded or failed. `readLine`, `writeString` and
`writeBytes` can fail with an `IOError`, as `System.IOError` describes, and
`crashOnError` turns such a failure into a crash. `flush` does nothing, since
nothing here holds output back. `isTerminal` asks `Terminal.isTerminal` whether a
handle is a terminal; it cannot fail.

`LockSharedExclusive`, `MVar`, `ChItem` and `Stream` are defined here, but this
module has no operations on them. Those are in `Utils.Main`. An _MVar_ is a cell
through which concurrent tasks hand values to one another, and a _channel_ is a
queue of values passed between them, built from MVars.


# Running a program

@docs Program, Model, Msg, run, runOrHandOver
@docs environment


# Handles and files

@docs FilePath, Handle
@docs stdout, stderr
@docs writeString, writeBytes
@docs LockSharedExclusive


# Console

@docs write
@docs writeLn, print, printLn, readLine, flush, isTerminal


# Failures

@docs crashOnError


# Shared types

@docs MVar
@docs Stream, ChItem

-}

import Bytes exposing (Bytes)
import Codec.Utf8 as Utf8
import FileSystem
import Stream
import System
import ChildProcess
import System.Crash exposing (crash)
import System.Exit as Exit
import System.IOError as IOErr exposing (IOError)
import System.OsPath as OsPath
import Task exposing (Task)
import Terminal



-- ====== PROGRAM ======


{-| A headless program built by `run` or `runOrHandOver`, which takes no flags.
-}
type alias Program =
    Platform.Program () Model Msg


{-| Creates a headless program that performs `app`.

Completing `app` does not end the program. It then performs
`Task.succeed ()`, and again each time that completes, without end.

-}
run : Task Never () -> Program
run app =
    Platform.worker
        { init = \() -> update (Perform app) Performing
        , update = update
        , subscriptions = subscriptions
        }


{-| Creates a headless program that first performs `dispatch`.

When `dispatch` gives `Nothing`, the program performs `app` exactly as `run`
does. When it gives `Just ( program, arguments )`, `app` is never performed:
the program starts `program` with `arguments`, passed unchanged (no shell), in
the same working directory and environment and with the same standard input,
output and error, waits for it to end, and exits with the code
`ChildProcess.spawn` reports. `ChildProcess.spawn` also says how it reports a
child that could not be started, and where it cannot be used.

While it waits for the child, the program subscribes to the interrupt and
terminate signals and does nothing when one arrives. Ctrl-C can reach both
processes, and this one must outlive the child to hand its exit code on.
`System.onSignalInterrupt` and `System.onSignalTerminate` say where such a
subscription has no effect.

-}
runOrHandOver : Task Never (Maybe ( String, List String )) -> Task Never () -> Program
runOrHandOver dispatch app =
    Platform.worker
        { init = \() -> ( Dispatching app, Task.perform HandOver dispatch )
        , update = update
        , subscriptions = subscriptions
        }


{-| The state of a program built by `run` or `runOrHandOver`.

`Dispatching` is a program of `runOrHandOver` whose dispatch task has not
completed yet; it holds the task to perform if nothing is handed over.
`Performing` is a program performing its tasks, as `run` describes.
`WaitingForChild` is a program that handed its run over to a child process
and waits for it to end.

-}
type Model
    = Dispatching (Task Never ())
    | Performing
    | WaitingForChild


{-| A message of a program built by `run` or `runOrHandOver`.

`Perform` is a task for the program to perform.

`HandOver` is the result of the dispatch task of `runOrHandOver`: the program to
start and its arguments, or `Nothing` to perform the program's own task.

`ChildStarted` reports the start of the child process of a hand-over. It also
arrives for a child that could not be started, and nothing is done about it.

`ChildExited` reports the child's end, with the exit code `ChildProcess.spawn`
gives.

`Ignored` is a message that nothing is done about, such as a signal received
while waiting for the child.

-}
type Msg
    = Perform (Task Never ())
    | HandOver (Maybe ( String, List String ))
    | ChildStarted
    | ChildExited Int
    | Ignored


{-| Handles one message.

`Perform` performs its task and answers its completion with the message
`Perform (Task.succeed ())`, which is performed in turn. `HandOver Nothing`
performs the task a `Dispatching` program holds in the same way; `HandOver (Just …)`
spawns the child. `ChildExited` ends the process with the code it carries.

-}
update : Msg -> Model -> ( Model, Cmd Msg )
update msg model =
    case msg of
        Perform task ->
            ( Performing, Task.perform (\() -> Perform (Task.succeed ())) task )

        HandOver Nothing ->
            case model of
                Dispatching app ->
                    update (Perform app) Performing

                _ ->
                    ( model, Cmd.none )

        HandOver (Just ( program, arguments )) ->
            let
                defaults : ChildProcess.SpawnOptions Msg
                defaults =
                    ChildProcess.defaultSpawnOptions (ChildProcess.Integrated (\_ -> ChildStarted)) ChildExited
            in
            ( WaitingForChild
            , ChildProcess.spawn program arguments { defaults | shell = ChildProcess.NoShell }
            )

        ChildStarted ->
            ( model, Cmd.none )

        ChildExited code ->
            ( model
            , Task.perform (\() -> Ignored)
                (Exit.exitWith
                    (if code == 0 then
                        Exit.ExitSuccess

                     else
                        Exit.ExitFailure code
                    )
                )
            )

        Ignored ->
            ( model, Cmd.none )


{-| Subscribes to the interrupt and terminate signals while the program waits for
a child process, so that they do not end it before the child, and to nothing
otherwise.
-}
subscriptions : Model -> Sub Msg
subscriptions model =
    case model of
        WaitingForChild ->
            Sub.batch
                [ System.onSignalInterrupt Ignored
                , System.onSignalTerminate Ignored
                ]

        _ ->
            Sub.none


{-| A task that gives the program's environment, which holds its arguments and
standard streams among other things. It is `System.environment`.
-}
environment : Task x System.Environment
environment =
    System.environment



-- ====== FILES AND HANDLES ======


{-| A path in the file system, as text.

This is a name for `String`, not a new type. Any `String` is accepted where a
`FilePath` is expected, and nothing checks that it is a path.

-}
type alias FilePath =
    String


{-| One of the two standard streams a program writes to.

`Stdout` is standard output, and `Stderr` is standard error.

-}
type Handle
    = Stdout
    | Stderr


{-| The handle of standard output.
-}
stdout : Handle
stdout =
    Stdout


{-| The handle of standard error.
-}
stderr : Handle
stderr =
    Stderr


{-| Returns the stream of `env` that the handle names.
-}
streamOf : Handle -> System.Environment -> Stream.Writable Bytes
streamOf handle env =
    case handle of
        Stdout ->
            env.stdout

        Stderr ->
            env.stderr



-- ====== FILE OPERATIONS ======


{-| Writes `content` as UTF-8 text to the file at `path`, creating the file or
replacing what it held. An empty `path` fails with `FileNotFound ""`.
-}
writeString : FilePath -> String -> Task IOError ()
writeString path content =
    if String.isEmpty path then
        Task.fail (IOErr.FileNotFound path)

    else
        FileSystem.writeFile (Utf8.encode content) (OsPath.toPath path)
            |> Task.map (\_ -> ())
            |> Task.mapError (IOErr.fromFileSystem path)


{-| Writes `bytes` to the file at `path`, creating the file or replacing what it
held. An empty `path` fails with `FileNotFound ""`.
-}
writeBytes : FilePath -> Bytes -> Task IOError ()
writeBytes path bytes =
    if String.isEmpty path then
        Task.fail (IOErr.FileNotFound path)

    else
        FileSystem.writeFile bytes (OsPath.toPath path)
            |> Task.map (\_ -> ())
            |> Task.mapError (IOErr.fromFileSystem path)



-- ====== FILE LOCKING ======


{-| The kind of lock to take on a file.

`LockExclusive` is the only constructor, so there is no way to ask for a shared
lock. `Utils.Main.lockWithFileLock`, which is given this type, takes no lock.

-}
type LockSharedExclusive
    = LockExclusive



-- ====== CONSOLE I/O ======


{-| Writes `content` to the stream the handle names, with no newline added, and
completes once the write has succeeded or failed.

The write cannot fail. Any error from the stream, a broken pipe included, is
discarded and the task succeeds, so a caller cannot learn that the output was
lost.

-}
write : Handle -> String -> Task Never ()
write handle content =
    environment
        |> Task.andThen (\env -> Stream.logString content (streamOf handle env))


{-| Writes `content` followed by a newline to the stream the handle names. Like
`write`, it cannot fail, and any error is discarded.
-}
writeLn : Handle -> String -> Task Never ()
writeLn handle content =
    write handle (content ++ "\n")


{-| Writes the text to standard output with no newline added. Like `write`, it
cannot fail, and any error is discarded.
-}
print : String -> Task Never ()
print =
    write stdout


{-| Writes `s` followed by a newline to standard output. Like `write`, it
cannot fail, and any error is discarded.
-}
printLn : String -> Task Never ()
printLn s =
    print (s ++ "\n")


{-| A task that reads the next line of standard input, without its line ending.
It gives `Nothing` at the end of input, so an empty line and the end of input
differ.
-}
readLine : Task IOError (Maybe String)
readLine =
    environment
        |> Task.andThen (\env -> Stream.readLine env.stdin)
        |> Task.map Just
        |> Task.onError
            (\err ->
                case err of
                    Stream.Closed ->
                        Task.succeed Nothing

                    _ ->
                        Task.fail (IOErr.fromStream err)
            )


{-| A task that does nothing and succeeds. Nothing in this module holds output
back, so there is nothing to flush.
-}
flush : Task Never ()
flush =
    Task.succeed ()


{-| Asks whether the stream `handle` names is a terminal, as
`Terminal.isTerminal` tells it.
-}
isTerminal : Handle -> Task Never Bool
isTerminal handle =
    case handle of
        Stdout ->
            Terminal.isTerminal Terminal.Stdout

        Stderr ->
            Terminal.isTerminal Terminal.Stderr


{-| Turns a task that can fail with an `IOError` into one that cannot, by
crashing the program when it fails.

The crash message is `"IO error: "` followed by the error as
`System.IOError.toString` renders it, and the crash is `System.Crash.crash`.

-}
crashOnError : Task IOError a -> Task Never a
crashOnError =
    Task.onError (\err -> crash ("IO error: " ++ IOErr.toString err))



-- ====== MVARS ======


{-| A reference to an MVar, a cell held by the host through which concurrent
tasks hand values to one another, as `Eco.MVar` describes.

The `Int` is the number the host gave the MVar. The type parameter says what
the MVar holds, but nothing checks it: the constructor is exposed, so an `MVar`
can be made from any `Int`, for any `a`.

-}
type MVar a
    = MVar Int



-- ====== CHANNELS ======


{-| One link of a channel: a value, and the stream from which the value after
it will be read.
-}
type ChItem a
    = ChItem a (Stream a)


{-| A channel's chain of items from some point on: an MVar that, once filled,
holds the next `ChItem`. Until then it is the hole at the end of the channel,
which the next value written to the channel fills.

This is a name for `MVar (ChItem a)`, not a new type.

-}
type alias Stream a =
    MVar (ChItem a)
