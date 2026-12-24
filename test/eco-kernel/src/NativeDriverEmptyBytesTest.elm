module NativeDriverEmptyBytesTest exposing (main)

{-| `Eco.NativeDriver.lowerAndLinkBytes` given an empty `Bytes`, here the contents of an empty file.

Natively the empty `Bytes` is a constant word and not a heap object. A kernel that resolved it as a
heap pointer would abort, or read memory it should not. The task must fail instead.

The CHECK lines assert that the file was read as 0 bytes and that the task failed, not the message
it failed with. A host without the native driver fails the task as well.

-}

-- CHECK: width: 0
-- CHECK: empty mlir: failed
-- CHECK-NOT: empty mlir: ok


import Bytes
import Bytes.Encode
import Eco.NativeDriver as NativeDriver
import FileSystem
import Path
import Platform
import Task exposing (Task)


{-| The directory that the test makes and writes its empty file in.
-}
dir : String
dir =
    "/tmp/eco-kernel-NativeDriverEmptyBytesTest"


{-| Carries the lines to log once `run` has ended.
-}
type Msg
    = Done (List String)


{-| Writes an empty file, reads it back and gives the contents to `lowerAndLinkBytes`. Succeeds with
one line that says whether that worked, or `setup failed` when the file could not be made or read.
-}
run : Task Never (List String)
run =
    FileSystem.makeDirectory { recursive = True } (Path.fromPosixString dir)
        |> Task.andThen (\_ -> FileSystem.writeFile (Bytes.Encode.encode (Bytes.Encode.sequence [])) (Path.fromPosixString (dir ++ "/empty.mlir")))
        |> Task.andThen (\_ -> FileSystem.readFile (Path.fromPosixString (dir ++ "/empty.mlir")))
        |> Task.mapError (\_ -> "setup failed")
        |> Task.andThen
            (\bytes ->
                let
                    -- printed before the kernel call, so a crash in it still shows the input was read
                    _ =
                        Debug.log ("width: " ++ String.fromInt (Bytes.width bytes)) ()
                in
                NativeDriver.lowerAndLinkBytes bytes (dir ++ "/out")
                    |> Task.map (\_ -> [ "empty mlir: ok" ])
                    |> Task.onError (\_ -> Task.succeed [ "empty mlir: failed" ])
            )
        |> Task.onError (\e -> Task.succeed [ e ])


{-| Starts `run`.
-}
init : () -> ( (), Cmd Msg )
init _ =
    ( (), Task.perform Done run )


{-| Logs the lines that `run` produced.
-}
update : Msg -> () -> ( (), Cmd Msg )
update (Done lines) m =
    let
        _ =
            List.map (\l -> Debug.log l ()) lines
    in
    ( m, Cmd.none )


main : Program () () Msg
main =
    Platform.worker
        { init = init
        , update = update
        , subscriptions = \_ -> Sub.none
        }
