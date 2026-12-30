module FileSpecialFilesTest exposing (main)

{-| Checks reads and writes of eco/system's `FileSystem` on files that do not behave as an ordinary
small file does, and the steps by which the eco compiler replaces a file. If one of them went
wrong, the compiler could lose data or abort:

  - `proc`: `/proc/self/status`, whose size is reported as 0, is still read;
  - `directory`: reading a directory fails with `DirectoryFound`;
  - `dev-full`: writing to `/dev/full` fails with `NoSpace`;
  - `huge`: reading a sparse file of 1 TiB and one byte, meant to be larger than the heap, fails
    with an error that the program can handle instead of aborting it;
  - `atomic`: a temporary file written with `createNew` and `sync`, then moved over the target,
    gives the target the new contents, and `atomic-left` shows that the temporary name is gone;
  - `atomic-again`: `createNew` fails with `FileExists` when the temporary name is taken.

-}

-- LINUX-ONLY: procfs, /dev/full
-- CHECK: proc: ok True
-- CHECK: directory: err DirectoryFound @
-- CHECK: dev-full: err NoSpace @full
-- CHECK: huge: err
-- CHECK: atomic: ok new
-- CHECK: atomic-left: ok [target]
-- CHECK: atomic-again: err FileExists @target.tmp-1
-- EXIT: 0

import FileSystem
import FileTestHelp exposing (attempt, bytes, child, file, fromBytes, withTempDir)
import Path
import System
import Task exposing (Task)


main : Platform.Program System.Environment () ()
main =
    FileTestHelp.program
        (\_ ->
            withTempDir
                (\dir ->
                    let
                        target =
                            child dir "target"

                        tmp =
                            child dir "target.tmp-1"

                        huge =
                            child dir "huge"
                    in
                    Task.sequence
                        [ attempt (\s -> if String.startsWith "Name:" s then "True" else "False")
                            (file (FileSystem.readFile (Path.fromPosixString "/proc/self/status")) |> Task.map fromBytes)
                            |> Task.map ((++) "proc: ")
                        , attempt (\_ -> "read")
                            (file (FileSystem.readFile dir))
                            |> Task.map (\s -> "directory: " ++ String.replace (" @" ++ Path.filenameWithExtension dir) " @" s)
                        , attempt (\_ -> "written")
                            (file (FileSystem.writeFile (bytes "x") (Path.fromPosixString "/dev/full")))
                            |> Task.map ((++) "dev-full: ")
                        , file (FileSystem.writeFile (bytes "") huge)
                            |> Task.andThen (\_ -> file (FileSystem.truncateFile 1099511627777 huge))
                            |> Task.andThen (\_ -> attempt (\_ -> "read") (file (FileSystem.readFile huge)))
                            |> Task.map ((++) "huge: ")
                        , file (FileSystem.writeFile (bytes "old") target)
                            |> Task.andThen (\_ -> file (FileSystem.writeFileWith { createNew = True, sync = True } (bytes "new") tmp))
                            |> Task.andThen (\_ -> file (FileSystem.move target tmp))
                            |> Task.andThen (\_ -> attempt fromBytes (file (FileSystem.readFile target)))
                            |> Task.map ((++) "atomic: ")
                        , attempt (\entries -> "[" ++ String.join "," (List.map (.path >> Path.toPosixString) entries) ++ "]")
                            (file (FileSystem.listDirectory dir |> Task.map (List.filter (\e -> Path.toPosixString e.path /= "huge"))))
                            |> Task.map ((++) "atomic-left: ")
                        , file (FileSystem.writeFile (bytes "x") tmp)
                            |> Task.andThen (\_ -> attempt (\_ -> "written") (file (FileSystem.writeFileWith { createNew = True, sync = True } (bytes "y") tmp)))
                            |> Task.map ((++) "atomic-again: ")
                        ]
                        |> Task.onError (\e -> Task.succeed [ "error: " ++ e ])
                )
        )
