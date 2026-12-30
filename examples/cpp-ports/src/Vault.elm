port module Vault exposing (main)

{-| An example of passing `Bytes` between Elm and C++ through ports, on their own and as a field of
a record. The C++ half is `vault.cpp`.

The program decides what happens and in what order, and the host does the work. Each step is a
command sent out on one port:

1.  `readFile` asks for the contents of `notes.txt`, which arrive on `fileRead`.
2.  `seal` asks for those bytes to be sealed, and the result arrives on `sealed`.
3.  `writeFile` asks for the sealed bytes to be written to `notes.txt.sealed`. It has no answer.

Sealing stands in for whatever work on bytes a host might do. `vault.cpp` only combines each byte
with a fixed one, which is not encryption.

-}

import Bytes exposing (Bytes)
import Platform


{-| Asks the host to read the file at a path. The contents arrive on `fileRead`.
-}
port readFile : String -> Cmd msg


{-| Subscribes to the files the host has read. `path` is the file's path, and the contents are
`Bytes` inside a record.

This example gives the host no way to report that a file could not be read. `vault.cpp` ends the run
in that case.

-}
port fileRead : ({ path : String, contents : Bytes } -> msg) -> Sub msg


{-| Asks the host to seal some bytes. The result arrives on `sealed`.
-}
port seal : Bytes -> Cmd msg


{-| Subscribes to the bytes the host has sealed.
-}
port sealed : (Bytes -> msg) -> Sub msg


{-| Asks the host to write `contents` to the file at `path`. Nothing comes back.
-}
port writeFile : { path : String, contents : Bytes } -> Cmd msg


{-| The host's answers.

`GotFile` carries a file that `readFile` asked for.

`GotSealed` carries the result of `seal`.

-}
type Msg
    = GotFile { path : String, contents : Bytes }
    | GotSealed Bytes


{-| A program that asks for `notes.txt` when it starts and then waits for the host's answers. Its
model is `()`, because each answer holds all that the next step needs.
-}
main : Program () () Msg
main =
    Platform.worker
        { init = \() -> ( (), readFile "notes.txt" )
        , update = update
        , subscriptions = \_ -> Sub.batch [ fileRead GotFile, sealed GotSealed ]
        }


{-| Takes the next step: a file that has been read is sealed, and sealed bytes are written.
-}
update : Msg -> () -> ( (), Cmd Msg )
update msg () =
    case msg of
        GotFile file ->
            ( (), seal file.contents )

        GotSealed data ->
            ( (), writeFile { path = "notes.txt.sealed", contents = data } )
