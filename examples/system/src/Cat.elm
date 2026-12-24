module Cat exposing (main)

{-| `cat`: copy each file named on the command line to stdout, or stdin when no file is named.

    eco make src/Cat.elm --output=cat && ./cat elm.json
    or: eco run src/Cat.elm -- elm.json

With `eco run`, the program's own arguments go after `--`.

It shows two ways to move bytes. Stdin is piped to stdout with `Stream.pipeTo`, piece by piece; a
named file is read whole with `FileSystem.readFile` and then written. An input that cannot be read
is reported on stderr and makes the exit status 1; the files after it are still copied.

-}

import FileSystem
import Stream
import System
import Path
import Task exposing (Task)


{-| The program: one task, made by `run` from the environment.
-}
main : Platform.Program System.Environment () ()
main =
    System.simpleProgram run


{-| Copies each named file to stdout in turn, or stdin when the command line names no file.
-}
run : System.Environment -> Task Never ()
run env =
    -- The first entry of args is the program itself, not an argument.
    case List.drop 1 env.args of
        [] ->
            Stream.pipeTo env.stdout env.stdin
                |> Task.onError (\err -> fail env ("cat: stdin: " ++ Stream.errorToString err))

        paths ->
            paths
                |> List.map (catFile env)
                |> Task.sequence
                |> Task.map (\_ -> ())


{-| Writes the contents of the file at `path` to stdout, or reports why it cannot be read.

A failure to write is ignored, as `Stream.log` does.

-}
catFile : System.Environment -> String -> Task Never ()
catFile env path =
    FileSystem.readFile (Path.fromPosixString path)
        |> Task.andThen (\contents -> Stream.log contents env.stdout)
        |> Task.onError (\err -> fail env ("cat: " ++ FileSystem.errorToString err))


{-| Writes `message` to stderr and sets the exit status to 1.

`System.setExitCode` does not end the program, so the work after a failure still runs.

-}
fail : System.Environment -> String -> Task Never ()
fail env message =
    Stream.logLine message env.stderr
        |> Task.andThen (\_ -> System.setExitCode 1)
