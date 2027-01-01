module Compiler.Facts.Files exposing (Done, write, writeBack, renamed, spoil, Facts, read, readOf, readIndex, readIndexOf, readParts, openParts)

{-| Writes the facts of a build into the store and reads them again (`Compiler.Facts.Parts`, `Compiler.Facts.UnitFile`, `Compiler.Facts.IndexFile`).

Each part has a file named by the hash of its bytes, so a part that is the same as in the last build is not written
again, and two builds that write at the same time do not harm each other. The index is written last and replaces the one
of the build before. So whoever finds an index finds the parts that it names, or, if one is gone or damaged, has no facts.

A file that is named by the hash of its bytes is hashed once when it is read (`Store.readNamed`): the store compares the hash with the name
and with the hash that the file has for itself.

@docs Done, write, writeBack, renamed, spoil, Facts, read, readOf, readIndex, readIndexOf, readParts, openParts

-}

import Bytes exposing (Bytes)
import Bytes.Encode as BE
import Compiler.Facts.Assemble as Assemble
import Compiler.Facts.Gather as Gather exposing (Gathered)
import Compiler.Facts.IndexFile as IndexFile
import Compiler.Facts.Parts as Parts
import Compiler.Facts.Rows as Rows
import Compiler.Facts.UnitFile as UnitFile
import Compiler.GenerateMlir.Store as Store exposing (Store)
import Compiler.GenerateMlir.Units as Units
import Task exposing (Task)
import Time


{-| What came of it: the entries of the store that are in use, the times of the steps in milliseconds, and the counts as `--stats` prints them.
`index` has the bytes of the index that was written, by which the build knows its own index from that of another build (`readIndexOf`).
-}
type alias Done =
    { entries : List String
    , times : List ( String, Int )
    , line : String
    , whole : Maybe Assemble.Whole
    , index : Maybe Bytes
    }


refused : String -> Done
refused reason =
    { entries = [], times = [], line = "written=0 reason=" ++ reason, whole = Nothing, index = Nothing }


{-| What is known while the parts are written, the last part first.
-}
type alias Progress =
    { made : List { file : String, unit : String, asks : List String, asked : Assemble.Asked }
    , written : Int
    , bytes : Int
    , failed : Bool
    , makeMs : Int
    , writeMs : Int
    }


timed : (() -> a) -> Task Never ( a, Int )
timed f =
    clocked (\() -> Task.succeed (f ()))


clocked : (() -> Task Never a) -> Task Never ( a, Int )
clocked f =
    Time.now
        |> Task.andThen
            (\t0 ->
                Task.succeed ()
                    |> Task.andThen f
                    |> Task.andThen (\a -> Time.now |> Task.map (\t1 -> ( a, Time.posixToMillis t1 - Time.posixToMillis t0 )))
            )


{-| Writes the facts, given the hashes of the files of the monomorphizer and the key of the index. When a file cannot be written the
index is not either.
-}
write : Assemble.StateFiles -> Gathered -> String -> Maybe Store -> Task Never Done
write files gathered key maybeStore =
    case maybeStore of
        Nothing ->
            Task.succeed (refused "no-store")

        Just store ->
            timed (\() -> Assemble.prepare files (Gather.withLayouts gathered))
                |> Task.andThen
                    (\( prepared, prepareMs ) ->
                        case prepared of
                            Err reason ->
                                Task.succeed (refused reason)

                            Ok env ->
                                List.foldl
                                    (\unit -> Task.andThen (writePart store env unit))
                                    (Task.succeed { made = [], written = 0, bytes = 0, failed = False, makeMs = 0, writeMs = 0 })
                                    (Assemble.labels env)
                                    |> Task.andThen (writeIndex store files key env prepareMs)
                    )


writePart : Store -> Assemble.Env -> Units.UnitId -> Progress -> Task Never Progress
writePart store env unit progress =
    timed
        (\() ->
            let
                ( part, asked ) =
                    Assemble.partOf env unit

                bytes : Bytes
                bytes =
                    UnitFile.encode part
            in
            ( { file = Rows.hashOf bytes, unit = part.unit, asks = List.map .part part.asks, asked = asked }, bytes )
        )
        |> Task.andThen
            (\( ( made, bytes ), makeMs ) ->
                clocked (\() -> writeNamed store made.file bytes)
                    |> Task.map
                        (\( ( written, ok ), writeMs ) ->
                            { made = made :: progress.made
                            , written = progress.written + written
                            , bytes = progress.bytes + Bytes.width bytes
                            , failed = progress.failed || not ok
                            , makeMs = progress.makeMs + makeMs
                            , writeMs = progress.writeMs + writeMs
                            }
                        )
            )


{-| Writes a file under the hash of its bytes, if it is not there. Returns how many were written, and whether it is there now.
-}
writeNamed : Store -> String -> Bytes -> Task Never ( Int, Bool )
writeNamed store name bytes =
    -- A file that is there may be damaged, and no build has looked at it since if the last index does not name it.
    Store.readNamed store Store.PartEntry name (\_ -> Just ())
        |> Task.andThen
            (\there ->
                case there of
                    Store.Found () ->
                        Task.succeed ( 0, True )

                    _ ->
                        Store.writeEntry store Store.PartEntry name bytes |> Task.map (Tuple.pair 1)
            )


writeIndex : Store -> Assemble.StateFiles -> String -> Assemble.Env -> Int -> Progress -> Task Never Done
writeIndex store files key env prepareMs progress =
    if progress.failed then
        Task.succeed (refused "write-failed")

    else
        let
            made : List { file : String, unit : String, asks : List String, asked : Assemble.Asked }
            made =
                List.reverse progress.made
        in
        timed
            (\() ->
                let
                    ( index, withoutPlace ) =
                        Assemble.indexOf env files made
                in
                ( IndexFile.encodeIndex index, withoutPlace )
            )
            |> Task.andThen
                (\( ( bytes, withoutPlace ), indexMs ) ->
                    clocked (\() -> Store.writeEntry store Store.IndexEntry key bytes)
                        |> Task.map
                            (\( ok, writeMs ) ->
                                if ok then
                                    { entries = key :: List.map .file made
                                    , times = [ ( "hashes and parts", prepareMs ), ( "making the parts", progress.makeMs ), ( "writing the parts", progress.writeMs ), ( "making the index", indexMs ), ( "writing the index", writeMs ) ]
                                    , line =
                                        String.join " "
                                            [ "written=1"
                                            , "parts=" ++ String.fromInt (List.length made)
                                            , "partsWritten=" ++ String.fromInt progress.written
                                            , "partBytes=" ++ String.fromInt progress.bytes
                                            , "asksWithoutPlace=" ++ String.fromInt withoutPlace.lost
                                            , "asksOfNoTable=" ++ String.fromInt withoutPlace.absent
                                            , "indexBytes=" ++ String.fromInt (Bytes.width bytes)
                                            ]
                                    , whole = Just (Assemble.wholeOf env)
                                    , index = Just bytes
                                    }

                                else
                                    refused "write-failed"
                            )
                )


{-| Writes the facts of a build that made a part of the program and left the rest as it was: the files of the parts that it made, and then the index of
the whole program, which names them and the files of the other parts, which the last build wrote. The order is that of `write`, so whoever finds the
index finds what it names. When a file cannot be written the index is not either. Each file is given with the hash of its bytes, which names it.
-}
writeBack : Store -> String -> { parts : List ( String, Bytes ), index : Parts.Index } -> Task Never Done
writeBack store key facts =
    clocked
        (\() ->
            List.foldl
                (\( hash, bytes ) ->
                    Task.andThen
                        (\( written, size, ok ) ->
                            writeNamed store hash bytes
                                |> Task.map (\( n, there ) -> ( written + n, size + Bytes.width bytes, ok && there ))
                        )
                )
                (Task.succeed ( 0, 0, True ))
                facts.parts
        )
        |> Task.andThen
            (\( ( written, size, ok ), filesMs ) ->
                if not ok then
                    Task.succeed (refused "write-failed")

                else
                    timed (\() -> IndexFile.encodeIndex facts.index)
                        |> Task.andThen
                            (\( bytes, indexMs ) ->
                                clocked (\() -> Store.writeEntry store Store.IndexEntry key bytes)
                                    |> Task.map
                                        (\( wrote, writeMs ) ->
                                            if wrote then
                                                { entries = key :: List.map .file facts.index.parts
                                                , times = [ ( "writing the parts", filesMs ), ( "making the index", indexMs ), ( "writing the index", writeMs ) ]
                                                , line =
                                                    String.join " "
                                                        [ "written=1"
                                                        , "parts=" ++ String.fromInt (List.length facts.index.parts)
                                                        , "partsMade=" ++ String.fromInt (List.length facts.parts)
                                                        , "filesWritten=" ++ String.fromInt written
                                                        , "fileBytes=" ++ String.fromInt size
                                                        , "indexBytes=" ++ String.fromInt (Bytes.width bytes)
                                                        ]
                                                , whole = Nothing
                                                , index = Just bytes
                                                }

                                            else
                                                refused "write-failed"
                                        )
                            )
            )


{-| Gives the index the hashes of new files of the monomorphizer. This is for a build that writes such files and ends early because the program
is still the same. Then all else in the facts still holds, if they are those of that program: the index has to name the files `from`,
which are those that this build has read. When a build in between left other files and no facts, it is that of an older program. It is of
no use then and is removed (`Store.readEntry`). Nothing is written then, nor when there is no index.
-}
renamed : { from : IndexFile.FileHashes, to : IndexFile.FileHashes } -> String -> Store -> Task Never Bool
renamed files key store =
    Store.readEntry store Store.IndexEntry key (IndexFile.withFiles files)
        |> Task.andThen
            (\found ->
                case found of
                    Store.Found bytes ->
                        Store.writeEntry store Store.IndexEntry key bytes

                    _ ->
                        Task.succeed False
            )


{-| Puts bytes that are no index in the place of the index. This is for a build whose check of the facts has failed: the facts that it wrote must not serve
the next build, which then finds a damaged index, makes everything, and says so. Without this the same build once more would find nothing to compare and
would pass.
-}
spoil : Store -> String -> Task Never Bool
spoil store key =
    Store.writeEntry store Store.IndexEntry key (BE.encode (BE.sequence []))


{-| The facts of a build, as read again.
-}
type alias Facts =
    { index : Parts.Index
    , parts : List Parts.Part
    }


{-| Reads the index with the key `key` and all parts that it names. The result is `Err` with a reason when there are no facts that can be trusted.
-}
read : Store -> String -> Task Never (Result String Facts)
read store key =
    readIndex store key |> Task.andThen (withParts store)


{-| Does what `read` does for the index that this build wrote (`readIndexOf`).
-}
readOf : Store -> String -> Bytes -> Task Never (Result String Facts)
readOf store key written =
    readIndexOf store key written |> Task.andThen (withParts store)


withParts : Store -> Result String Parts.Index -> Task Never (Result String Facts)
withParts store found =
    case found of
        Err reason ->
            Task.succeed (Err reason)

        Ok index ->
            readParts store index.parts |> Task.map (Result.map (\parts -> { index = index, parts = parts }))


{-| Reads only the index.
-}
readIndex : Store -> String -> Task Never (Result String Parts.Index)
readIndex store key =
    Store.readEntry store Store.IndexEntry key IndexFile.decodeIndex
        |> Task.map
            (\found ->
                case found of
                    Store.Missing ->
                        Err "no-index"

                    Store.Damaged ->
                        Err "damaged-index"

                    Store.Found index ->
                        Ok index
            )


{-| Reads the index with the key `key` if it is the one that this build wrote, whose bytes are `written`. The index of an entry point has one place in
the store, so another build of the same entry point that ran in the meantime has put its own there. The result is then `Err "another-index"`: what is
there says nothing of this build, and is left as it is.
-}
readIndexOf : Store -> String -> Bytes -> Task Never (Result String Parts.Index)
readIndexOf store key written =
    let
        hash : String
        hash =
            Rows.hashOf written
    in
    Store.readEntry store
        Store.IndexEntry
        key
        (\bytes ->
            if Bytes.width bytes == Bytes.width written && Rows.hashOf bytes == hash then
                Maybe.map Ok (IndexFile.decodeIndex bytes)

            else
                Just (Err "another-index")
        )
        |> Task.map
            (\found ->
                case found of
                    Store.Missing ->
                        Err "no-index"

                    Store.Damaged ->
                        Err "damaged-index"

                    Store.Found result ->
                        result
            )


{-| Reads these parts, all of each (`UnitFile.decode`). When one is missing or damaged, none is returned.
-}
readParts : Store -> List Parts.PartRow -> Task Never (Result String (List Parts.Part))
readParts store rows =
    eachPart (readPart store (\bytes -> Maybe.map (\part -> ( part.label, part )) (UnitFile.decode bytes))) rows


{-| Opens the files of these parts (`UnitFile.open`): each is checked against the hash that names it, its head is read and its label compared with that
of the index, and nothing else of it is read. When one is missing or damaged, none is returned. What is then read of a file by position can still be
found damaged, by the reader that comes to it.
-}
openParts : Store -> List Parts.PartRow -> Task Never (Result String (List UnitFile.File))
openParts store rows =
    eachPart (readPart store (\bytes -> UnitFile.open bytes |> Maybe.andThen (\file -> Maybe.map (\label -> ( label, file )) (UnitFile.labelOf file)))) rows


eachPart : (Parts.PartRow -> Task Never (Result String a)) -> List Parts.PartRow -> Task Never (Result String (List a))
eachPart readOne rows =
    List.foldl
        (\row ->
            Task.andThen
                (\acc ->
                    case acc of
                        Err _ ->
                            Task.succeed acc

                        Ok parts ->
                            readOne row |> Task.map (Result.map (\part -> part :: parts))
                )
        )
        (Task.succeed (Ok []))
        rows
        |> Task.map (Result.map List.reverse)


{-| Reads the file of a part with `decode`, which gives the label that the file has and what the caller wants of it. A file that is not there is
`no-part`. One whose bytes do not have the hash that names it, or that `decode` gives nothing for, is `damaged-part`, and the store removes it. One that
is the file of another part than the index says is `wrong-part`.
-}
readPart : Store -> (Bytes -> Maybe ( String, a )) -> Parts.PartRow -> Task Never (Result String a)
readPart store decode row =
    Store.readNamed store Store.PartEntry row.file decode
        |> Task.map
            (\found ->
                case found of
                    Store.Missing ->
                        Err "no-part"

                    Store.Damaged ->
                        Err "damaged-part"

                    Store.Found ( label, part ) ->
                        if label == row.label then
                            Ok part

                        else
                            Err "wrong-part"
            )
