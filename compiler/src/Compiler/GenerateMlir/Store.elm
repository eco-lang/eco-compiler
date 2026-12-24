module Compiler.GenerateMlir.Store exposing
    ( Store, open, pathOf
    , Found(..), Kind(..)
    , readEntry, writeEntry
    , readFragment, writeFragment
    , encodeEntry, decodeEntry, layoutVersion
    , encodePack, decodePack
    )

{-| The MLIR fragment cache on disk
(plans/incremental-front-end-04-mlir-fragment-cache.md, "What is written to the
cache", step C4): an _action cache_, small entries found by the hash of the inputs they
were made from, and a _content store_, fragments found by the hash of their
own bytes.

    <dir>/                                     eco-stuff/<ver>[/<builddir>]/mlir-cache
      FORMAT                                   `layoutVersion`, for people; never read
      <stamp>/                                 one directory per compiler build and configuration
        key/<xx>/<key>.ecuk                    an entry, `<xx>` the first two digits of `<key>`
        frag/<xx>/<hash>.mlirbc                a fragment, its bytes and nothing else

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

**Nothing here can fail a build.** An entry or fragment that is not there is
`Missing`. One that fails its check is `Damaged`: it is removed, and the reader
treats it as missing. A write that fails is reported as `False` and the build
goes on without the entry.

**Two builds may use one store at a time.** A file is written under a
temporary name that no other process uses and renamed into place, so a reader
sees a whole file or none, and two builds that write one name write the same
thing under it. Files are not flushed to the disk (a cold build of the compiler
writes about 1,100): what a power failure leaves of them fails its check.

@docs Store, open, pathOf
@docs Found, Kind
@docs readEntry, writeEntry
@docs readFragment, writeFragment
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
import Utils.Main as Utils


{-| A store opened for one stamp: `dir` is the stamp's directory.
-}
type alias Store =
    { dir : FilePath
    , stamp : String
    }


{-| The result of looking a file up. `Damaged` files have been removed.
-}
type Found a
    = Found a
    | Missing
    | Damaged


{-| What an entry holds. New kinds are added here with a number of their own.

`UnitEntry` is a unit's key record (`Compiler.GenerateMlir.UnitRecord`), found
by its unit key. `StateEntry` is the state file of an entry point
(`Compiler.Monomorphize.Solver.SpecState`), found by the hash of its name.

-}
type Kind
    = UnitEntry
    | StateEntry


kindTag : Kind -> Int
kindTag kind =
    case kind of
        UnitEntry ->
            1

        StateEntry ->
            2


{-| The version of the directory layout and of the entry header.
-}
layoutVersion : Int
layoutVersion =
    1


magic : String
magic =
    "ECUK"


{-| Opens the store in the directory `root` for `stamp`, creating it, or gives
`Nothing` when it cannot be created or the stamp is empty.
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
                        writeFormat root |> Task.map (\_ -> Just { dir = dir, stamp = stamp })

                    else
                        Task.succeed Nothing
                )


{-| Writes `FORMAT` if there is no such file.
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


{-| The path of an entry (`key`, `.ecuk`) or a fragment (`frag`, `.mlirbc`).
-}
pathOf : Store -> String -> String -> String -> FilePath
pathOf store folder name extension =
    String.concat [ store.dir, "/", folder, "/", String.left 2 name, "/", name, extension ]


entryPath : Store -> String -> FilePath
entryPath store key =
    pathOf store "key" key ".ecuk"


fragmentPath : Store -> String -> FilePath
fragmentPath store hash =
    pathOf store "frag" hash ".mlirbc"



-- ====== ENTRIES ======


{-| Reads the payload of the entry `key` and decodes it with `decode`. A payload
`decode` gives `Nothing` for is `Damaged` too.
-}
readEntry : Store -> Kind -> String -> (Bytes -> Maybe a) -> Task Never (Found a)
readEntry store kind key decode =
    readChecked (entryPath store key)
        (\bytes ->
            decodeEntry kind store.stamp key bytes
                |> Maybe.andThen decode
        )


{-| Writes the entry `key`, replacing what is there, and returns whether it is
written.
-}
writeEntry : Store -> Kind -> String -> Bytes -> Task Never Bool
writeEntry store kind key payload =
    writeFile (entryPath store key) (encodeEntry kind store.stamp key payload)


{-| The bytes of an entry's file.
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


{-| The payload of an entry's file `bytes`, when it is a whole entry of this
kind, stamp and key.
-}
decodeEntry : Kind -> String -> String -> Bytes -> Maybe Bytes
decodeEntry kind stamp key bytes =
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

        accept : ( ( String, List Int, List String ), Bytes ) -> Maybe Bytes
        accept ( ( m, ns, ss ), payload ) =
            if
                (m == magic)
                    && (ns == [ layoutVersion, kindTag kind, payloadWidth ])
                    && (ss == [ stamp, key, Eco.Hash.bytes128 payload ])
            then
                Just payload

            else
                Nothing
    in
    if payloadWidth < 0 then
        Nothing

    else
        BD.decode (BD.map2 Tuple.pair header (BD.bytes payloadWidth)) bytes
            |> Maybe.andThen accept



-- ====== PACKED ENTRIES ======


{-| A payload that holds many small records, each under a key of its own, for a
kind with too many records for a file each (plan 05's spec records, about
53,000). The entry around it is checked and removed as a whole.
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


{-| The records of a packed payload, by key.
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


{-| Reads the fragment whose bytes hash to `hash`.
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


{-| Writes a fragment under the hash of its bytes, which the caller has
computed, and returns whether it is written.
-}
writeFragment : Store -> String -> Bytes -> Task Never Bool
writeFragment store hash bytes =
    writeFile (fragmentPath store hash) bytes



-- ====== FILES ======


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


{-| Writes a file and, when that fails, makes its directory and tries once
more: the directories of a store are made as they are needed.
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
