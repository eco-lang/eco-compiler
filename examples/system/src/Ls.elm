module Ls exposing (main)

{-| `ls`: list the directory named on the command line (or the current directory), one entry per
line, with a trailing `/` on directories.

    eco make src/Ls.elm --output=ls && ./ls /tmp
    or: eco run src/Ls.elm -- /tmp

It shows how to list a directory with `FileSystem.listDirectory`, and how to handle the failure of
a chain of tasks in one place, at its end. Arguments after the first are ignored.

-}

import FileSystem
import Stream
import System
import Path exposing (Path)
import Task exposing (Task)


{-| The program: one task, made by `run` from the environment.
-}
main : Platform.Program System.Environment () ()
main =
    System.simpleProgram run


{-| Prints the sorted names of the directory's entries, or reports on stderr why it cannot be listed
and sets the exit status to 1.

An empty directory prints one empty line.

-}
run : System.Environment -> Task Never ()
run env =
    directory env
        |> Task.andThen FileSystem.listDirectory
        |> Task.map (List.map entryName >> List.sort >> String.join "\n")
        |> Task.andThen (\listing -> Stream.logLine listing env.stdout)
        |> Task.onError
            (\err ->
                Stream.logLine ("ls: " ++ FileSystem.errorToString err) env.stderr
                    |> Task.andThen (\_ -> System.setExitCode 1)
            )


{-| Gives the directory to list: the first argument, or the current directory when there is none.
-}
directory : System.Environment -> Task FileSystem.Error Path
directory env =
    -- The first entry of args is the program itself, not an argument.
    case List.drop 1 env.args of
        dir :: _ ->
            Task.succeed (Path.fromPosixString dir)

        [] ->
            FileSystem.currentWorkingDirectory


{-| Returns the name of an entry, followed by `/` for a directory.

A symbolic link to a directory gets no `/`: `FileSystem.listDirectory` reports the link itself.

-}
entryName : { path : Path, entityType : FileSystem.EntityType } -> String
entryName entry =
    Path.filenameWithExtension entry.path
        ++ (if entry.entityType == FileSystem.Directory then
                "/"

            else
                ""
           )
