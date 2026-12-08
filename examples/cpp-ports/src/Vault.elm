port module Vault exposing (main)

{-| The program `vault.cpp` hosts (plans/native-port-values.md, Appendix B): it asks the host to read
`notes.txt`, has it sealed, and asks the host to write the sealed bytes to `notes.txt.sealed`. Bytes go
out and in on their own and inside records.

-}

import Bytes exposing (Bytes)
import Platform


port readFile : String -> Cmd msg


port fileRead : ({ path : String, contents : Bytes } -> msg) -> Sub msg


port seal : Bytes -> Cmd msg


port sealed : (Bytes -> msg) -> Sub msg


port writeFile : { path : String, contents : Bytes } -> Cmd msg


type Msg
    = GotFile { path : String, contents : Bytes }
    | GotSealed Bytes


main : Program () () Msg
main =
    Platform.worker
        { init = \() -> ( (), readFile "notes.txt" )
        , update = update
        , subscriptions = \_ -> Sub.batch [ fileRead GotFile, sealed GotSealed ]
        }


update : Msg -> () -> ( (), Cmd Msg )
update msg () =
    case msg of
        GotFile file ->
            ( (), seal file.contents )

        GotSealed data ->
            ( (), writeFile { path = "notes.txt.sealed", contents = data } )
