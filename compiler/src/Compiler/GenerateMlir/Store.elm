module Compiler.GenerateMlir.Store exposing
    ( Store, open, pathOf
    , Found(..), Kind(..)
    , readEntry, readNamed, writeEntry
    , readFragment, writeFragment
    , touchEntry, touchFragment
    , encodeEntry, decodeEntry, layoutVersion
    , encodePack, decodePack
    )

{-| A later build can use the MLIR of an earlier one again if it is kept on disk
and a damaged file is not taken for a good one. This module is the store that
does so. A _fragment_ is a piece of generated MLIR, and the store has two parts: an
_action cache_, entries found by a key that says what they were made for, and a
_content store_, fragments found by the hash of their own bytes.

What is stored under one _stamp_ is not used under another. The stamp is a string
made from the compiler build and its settings
(`Compiler.GenerateMlir.Slices.stamp`), and each stamp has a directory of its own.

    <root>/                                    the directory given to `open`
      FORMAT                                   `layoutVersion`, for people; not read back
      <stamp>/                                 the store of one stamp
        key/<xx>/<key>.ecuk                    an entry, `<xx>` the first two digits of `<key>`
        frag/<xx>/<hash>.mlirbc                a fragment, its bytes and nothing else
        man/<entry point>.ecum                 a manifest: what the last builds of an entry point used

An entry is, all integers little-endian,

    "ECUK"          4 bytes
    version         u32, `layoutVersion`
    kind            u32, what the entry is (`Kind`)
    length          u32, of the payload
    stamp           32 bytes, hex digits
    key             32 bytes, hex digits
    check           32 bytes, hex digits: `Eco.Hash.bytes128` of the payload
    payload

so a file that was cut short, changed, or moved to another entry's name is not
taken for the entry. A fragment is named by the hash of its bytes, which is
computed again when it is read.

**An IO failure is a result, not a crash.** An entry or fragment that is not
there or cannot be read is `Missing`. One that fails its check is `Damaged`, and
is removed if possible. A write that fails gives `False`.

**Two builds may use one store at a time.** A file is written under a temporary
name that was free and then moved into place, so a reader sees a whole file or
none. When two builds write one name, the file moved last stays. Files are not
flushed to the disk, so a power failure can damage one; the check finds that when
the file is read.

**What no build needs any more is removed** by `Compiler.GenerateMlir.StoreSweep`,
which goes by the manifests and by the time a file was last used. So a build that takes a
file which its manifest does not name sets the file's time to now (`touchEntry`,
`touchFragment`).

@docs Store, open, pathOf
@docs Found, Kind
@docs readEntry, readNamed, writeEntry
@docs readFragment, writeFragment
@docs touchEntry, touchFragment
@docs encodeEntry, decodeEntry, layoutVersion


# Packed entries

@docs encodePack, decodePack

-}

import Bytes exposing (Bytes)
import Bytes.Decode as BD
import Bytes.Encode as BE
import Dict exposing (Dict)
import Eco.Hash
import System.IO exposing (FilePath)
import Task exposing (Task)
import Time
import Utils.Main as Utils


{-| A store opened for one stamp. `dir` is the stamp's own directory, not the
root given to `open`. `opened` is the time of opening, in milliseconds since
the epoch.
-}
type alias Store =
    { dir : FilePath
    , stamp : String
    , opened : Int
    }


{-| The result of looking a file up.

`Found` carries what was read, once it has passed its check.

`Missing` means that there is no such file, or that it cannot be read.

`Damaged` means that the file was read and failed its check. It has been removed
if that was possible.

-}
type Found a
    = Found a
    | Missing
    | Damaged


{-| What an entry holds. The kind is written in the entry, and one read as
another kind fails its check.

`UnitEntry` is the record of an output unit
(`Compiler.GenerateMlir.UnitRecord`), found by a hash of what the unit is
generated from.

`StateEntry` is the state that monomorphization keeps between builds for an entry
point (`Compiler.Monomorphize.Solver.SpecState`), found by a hash of the name of
the entry module. So a later build can write another state under the same key.

`ManifestEntry` lists the files that the last builds of an entry point used
(`Compiler.GenerateMlir.StoreSweep`). It has the same key as the state of that entry
point, and a folder of its own.

`OutputEntry` is the kept output of an entry point
(`Compiler.Pipeline.KeptOutput`), found like its state.

`PoolEntry` is the record of all units of type descriptors together
(`Compiler.GenerateMlir.UnitRecord.PoolRecord`), found by a hash of what the
descriptors are made from (`Compiler.GenerateMlir.Slices.poolKey`).

`PartEntry` has the facts about a part of a program (`Compiler.Facts.Parts.Part`), found by the hash of its own bytes, and
`IndexEntry` the index of the parts of an entry point, found like its state.

-}
type Kind
    = UnitEntry
    | StateEntry
    | ManifestEntry
    | OutputEntry
    | PoolEntry
    | PartEntry
    | IndexEntry


{-| Returns the number that stands for `kind` in an entry's header. Each kind
needs a number of its own, and changing one makes the stored entries of that kind
fail their check.
-}
kindTag : Kind -> Int
kindTag kind =
    case kind of
        UnitEntry ->
            1

        StateEntry ->
            2

        ManifestEntry ->
            3

        OutputEntry ->
            4

        PoolEntry ->
            5

        PartEntry ->
            6

        IndexEntry ->
            7


{-| The version of the directory layout and of the entry header. An entry whose
header has another version fails its check.
-}
layoutVersion : Int
layoutVersion =
    1


{-| The four characters an entry's file starts with, which mark it as one.
-}
magic : String
magic =
    "ECUK"


{-| Opens the store in the directory `root` for `stamp`, creating it if needed, or
gives `Nothing` when it cannot be created or the stamp is empty.
-}
open : FilePath -> String -> Task Never (Maybe Store)
open root stamp =
    if String.isEmpty stamp then
        Task.succeed Nothing

    else
        let
            dir : FilePath
            dir =
                root ++ "/" ++ stamp
        in
        Utils.dirCreateIfPossible dir
            |> Task.andThen
                (\made ->
                    if made then
                        writeFormat root
                            |> Task.andThen (\_ -> Time.now)
                            |> Task.map (\now -> Just { dir = dir, stamp = stamp, opened = Time.posixToMillis now })

                    else
                        Task.succeed Nothing
                )


{-| Writes `FORMAT` in the directory `root` if there is no such file, and returns
whether it is there.
-}
writeFormat : FilePath -> Task Never Bool
writeFormat root =
    let
        path : FilePath
        path =
            root ++ "/FORMAT"
    in
    Utils.dirDoesFileExist path
        |> Task.andThen
            (\there ->
                if there then
                    Task.succeed True

                else
                    writeFile path (BE.encode (BE.string ("eco mlir-cache " ++ String.fromInt layoutVersion ++ "\n")))
            )


{-| Returns the path of the file `name`, a key or a hash, in the folder `folder`
of the store. The `folder` is `"key"` for an entry and `"frag"` for a fragment, and
the `extension`, with its dot, `".ecuk"` or `".mlirbc"`.
-}
pathOf : Store -> String -> String -> String -> FilePath
pathOf store folder name extension =
    String.concat [ store.dir, "/", folder, "/", String.left 2 name, "/", name, extension ]


{-| Returns the path of the entry `key`. Manifests have a folder of their own.
-}
entryPath : Store -> Kind -> String -> FilePath
entryPath store kind key =
    case kind of
        ManifestEntry ->
            String.concat [ store.dir, "/man/", key, ".ecum" ]

        _ ->
            pathOf store "key" key ".ecuk"


{-| Returns the path of the fragment whose bytes hash to `hash`.
-}
fragmentPath : Store -> String -> FilePath
fragmentPath store hash =
    pathOf store "frag" hash ".mlirbc"



-- ====== ENTRIES ======


{-| Reads the payload of the entry `key` and decodes it with `decode`. An entry
whose payload `decode` gives `Nothing` for is `Damaged` too, and so is removed if
possible.
-}
readEntry : Store -> Kind -> String -> (Bytes -> Maybe a) -> Task Never (Found a)
readEntry store kind key decode =
    readChecked (entryPath store kind key)
        (\bytes ->
            decodeEntry kind store.stamp key bytes
                |> Maybe.andThen decode
        )


{-| Reads the payload of an entry that is named by the hash of its payload, and
decodes it with `decode`: `hash` is the key of the entry, and the payload must
have this hash. The payload is hashed once for it, as for any entry. An entry
under this key with another payload is `Damaged`, and so is removed if possible.
-}
readNamed : Store -> Kind -> String -> (Bytes -> Maybe a) -> Task Never (Found a)
readNamed store kind hash decode =
    readChecked (entryPath store kind hash)
        (\bytes ->
            hashedEntry kind store.stamp hash bytes
                |> Maybe.andThen
                    (\( found, payload ) ->
                        if found == hash then
                            decode payload

                        else
                            Nothing
                    )
        )


{-| Writes the entry `key`, replacing what is there, and returns whether that
succeeded.
-}
writeEntry : Store -> Kind -> String -> Bytes -> Task Never Bool
writeEntry store kind key payload =
    writeFile (entryPath store kind key) (encodeEntry kind store.stamp key payload)


{-| Builds the bytes of an entry's file.

`decodeEntry` reads `stamp` and `key` as 32 bytes each, so an entry with one of
another length cannot be read back. Nothing here checks that.

-}
encodeEntry : Kind -> String -> String -> Bytes -> Bytes
encodeEntry kind stamp key payload =
    BE.encode
        (BE.sequence
            [ BE.string magic
            , BE.unsignedInt32 Bytes.LE layoutVersion
            , BE.unsignedInt32 Bytes.LE (kindTag kind)
            , BE.unsignedInt32 Bytes.LE (Bytes.width payload)
            , BE.string stamp
            , BE.string key
            , BE.string (Eco.Hash.bytes128 payload)
            , BE.bytes payload
            ]
        )


{-| Returns the payload of an entry's file `bytes`, or `Nothing` unless it is a
whole entry of this kind, stamp and key.
-}
decodeEntry : Kind -> String -> String -> Bytes -> Maybe Bytes
decodeEntry kind stamp key bytes =
    Maybe.map Tuple.second (hashedEntry kind stamp key bytes)


{-| Returns the hash of the payload of an entry's file `bytes` and the payload,
or `Nothing` unless it is a whole entry of this kind, stamp and key: the hash is
the one that the file has for its payload too.
-}
hashedEntry : Kind -> String -> String -> Bytes -> Maybe ( String, Bytes )
hashedEntry kind stamp key bytes =
    let
        headerWidth : Int
        headerWidth =
            112

        header : BD.Decoder ( String, List Int, List String )
        header =
            BD.map3 (\m ns ss -> ( m, ns, ss ))
                (BD.string 4)
                (BD.map3 (\a b c -> [ a, b, c ]) (BD.unsignedInt32 Bytes.LE) (BD.unsignedInt32 Bytes.LE) (BD.unsignedInt32 Bytes.LE))
                (BD.map3 (\a b c -> [ a, b, c ]) (BD.string 32) (BD.string 32) (BD.string 32))

        payloadWidth : Int
        payloadWidth =
            Bytes.width bytes - headerWidth

        accept : ( ( String, List Int, List String ), Bytes ) -> Maybe ( String, Bytes )
        accept ( ( m, ns, ss ), payload ) =
            if (m == magic) && (ns == [ layoutVersion, kindTag kind, payloadWidth ]) then
                let
                    hash : String
                    hash =
                        Eco.Hash.bytes128 payload
                in
                if ss == [ stamp, key, hash ] then
                    Just ( hash, payload )

                else
                    Nothing

            else
                Nothing
    in
    if payloadWidth < 0 then
        Nothing

    else
        BD.decode (BD.map2 Tuple.pair header (BD.bytes payloadWidth)) bytes
            |> Maybe.andThen accept



-- ====== PACKED ENTRIES ======


{-| Builds a payload that holds many small records, each under a key of its own,
where a file for each would be too many. The entry around it is checked, and
removed when damaged, as a whole.
-}
encodePack : List ( String, Bytes ) -> Bytes
encodePack records =
    BE.encode
        (BE.sequence
            (BE.unsignedInt32 Bytes.LE (List.length records)
                :: List.concatMap
                    (\( key, bytes ) ->
                        [ BE.unsignedInt32 Bytes.LE (BE.getStringWidth key)
                        , BE.string key
                        , BE.unsignedInt32 Bytes.LE (Bytes.width bytes)
                        , BE.bytes bytes
                        ]
                    )
                    records
            )
        )


{-| Returns the records of a payload made by `encodePack`, by key, or `Nothing`
when the bytes cannot be read as one. Of several records under one key the last
is kept, and bytes left over after the records are ignored.
-}
decodePack : Bytes -> Maybe (Dict String Bytes)
decodePack payload =
    let
        u32 : BD.Decoder Int
        u32 =
            BD.unsignedInt32 Bytes.LE

        record : BD.Decoder ( String, Bytes )
        record =
            BD.map2 Tuple.pair (u32 |> BD.andThen BD.string) (u32 |> BD.andThen BD.bytes)
    in
    BD.decode
        (u32
            |> BD.andThen
                (\count ->
                    BD.loop ( count, Dict.empty )
                        (\( left, acc ) ->
                            if left <= 0 then
                                BD.succeed (BD.Done acc)

                            else
                                BD.map (\( key, bytes ) -> BD.Loop ( left - 1, Dict.insert key bytes acc )) record
                        )
                )
        )
        payload



-- ====== FRAGMENTS ======


{-| Reads the fragment whose bytes hash to `hash`, as `Eco.Hash.bytes128` hashes
them.
-}
readFragment : Store -> String -> Task Never (Found Bytes)
readFragment store hash =
    readChecked (fragmentPath store hash)
        (\bytes ->
            if Eco.Hash.bytes128 bytes == hash then
                Just bytes

            else
                Nothing
        )


{-| Writes a fragment under `hash`, and returns whether that succeeded. `hash`
must be the `Eco.Hash.bytes128` of `bytes`. That is not checked here, but
`readFragment` finds a fragment written under another hash `Damaged`.
-}
writeFragment : Store -> String -> Bytes -> Task Never Bool
writeFragment store hash bytes =
    writeFile (fragmentPath store hash) bytes



-- ====== USE ======


{-| Marks an entry as used now, so that no sweep takes it for an old one. Nothing
happens if it is gone.
-}
touchEntry : Store -> Kind -> String -> Task Never ()
touchEntry store kind key =
    Utils.dirTouchIfPossible store.opened (entryPath store kind key)


{-| Marks a fragment as used now, as `touchEntry` does an entry.
-}
touchFragment : Store -> String -> Task Never ()
touchFragment store hash =
    Utils.dirTouchIfPossible store.opened (fragmentPath store hash)



-- ====== FILES ======


{-| Reads the file at `path` and gives what `check` makes of its bytes. When
`check` gives `Nothing`, the file is removed if possible and the result is
`Damaged`.
-}
readChecked : FilePath -> (Bytes -> Maybe a) -> Task Never (Found a)
readChecked path check =
    Utils.readBytesIfPossible path
        |> Task.andThen
            (\maybeBytes ->
                case maybeBytes of
                    Nothing ->
                        Task.succeed Missing

                    Just bytes ->
                        case check bytes of
                            Just a ->
                                Task.succeed (Found a)

                            Nothing ->
                                Utils.dirRemoveFileIfPossible path
                                    |> Task.map (\_ -> Damaged)
            )


{-| Writes a file and returns whether that succeeded. When the first try fails, it
makes the file's directory and tries once more, because the directories inside a
store are made only as they are needed.
-}
writeFile : FilePath -> Bytes -> Task Never Bool
writeFile path bytes =
    Utils.writeBytesAtomicUnsynced path bytes
        |> Task.map (\_ -> True)
        |> Task.onError
            (\_ ->
                Utils.dirCreateIfPossible (Utils.fpTakeDirectory path)
                    |> Task.andThen
                        (\_ ->
                            Utils.writeBytesAtomicUnsynced path bytes
                                |> Task.map (\_ -> True)
                                |> Task.onError (\_ -> Task.succeed False)
                        )
            )
