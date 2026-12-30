module Codec.Archive.ZipReader exposing (Entry, entries)

{-| Packages are downloaded as ZIP archives, and this module unpacks one that is
held in memory.

A ZIP archive is read from its end. Its last part, the _end-of-central-directory
record_, says where the _central directory_ is: a list with one header for each
entry, giving the entry's name, its compressed size, its compression method and
the offset of its _local header_. The local header is followed by the entry's
data. `entries` follows that chain, so it lists the entries in the central
directory's order.

Two compression methods are read: stored (method 0, the data as it is) and
deflated (method 8). The read is all or nothing, so one entry that cannot be read
makes the whole archive fail. Zip64, the extension of the format for large
archives, is not supported, nor is an archive split over several disks.

The data read is not verified. It is not compared with the CRC-32 checksum or the
uncompressed size, and the flags, which say among other things that an entry is
encrypted, are skipped, so an archive with damaged data can be read without an
error.

@docs Entry, entries

-}

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as Decode exposing (Decoder, Step(..))
import Codec.Utf8 as Utf8
import Flate


{-| One entry of an archive, with its contents decompressed.

`name` is the entry's path within the archive, read as UTF-8. An entry for a
directory, whose name by convention ends in `/`, is an `Entry` like any other.

-}
type alias Entry =
    { name : String
    , data : Bytes
    }


{-| Returns the entries of an archive in the order of its central directory, or
`Nothing` if the directory or any entry cannot be read. The module docstring says
what is not supported and what is not checked.
-}
entries : Bytes -> Maybe (List Entry)
entries archive =
    findEndOfCentralDirectory archive
        |> Maybe.andThen
            (\( count, offset ) ->
                decodeAt offset (Decode.loop ( count, [] ) centralEntryStep) archive
            )
        |> Maybe.andThen (traverse (readEntry archive))



-- ====== END OF CENTRAL DIRECTORY ======


{-| Returns the number of entries and the offset of the central directory, from
the end-of-central-directory record nearest the end of the archive that
`endOfCentralDirectory` accepts.

The record is the last 22 bytes of an archive without a comment. An archive
comment, at most 65535 bytes, comes after it, so the search goes back from the
end over that many bytes.

-}
findEndOfCentralDirectory : Bytes -> Maybe ( Int, Int )
findEndOfCentralDirectory archive =
    let
        last : Int
        last =
            Bytes.width archive - 22

        search : Int -> Maybe ( Int, Int )
        search offset =
            if offset < 0 || offset < last - 65535 then
                Nothing

            else
                case decodeAt offset endOfCentralDirectory archive of
                    Just (Just found) ->
                        Just found

                    _ ->
                        search (offset - 1)
    in
    search last


{-| A decoder for an end-of-central-directory record, giving the entry count and
the central directory's offset. It gives `Nothing` if the signature does not
match, if the record describes an archive split over several disks, or if the
count or the offset is the largest number its field holds, which in a Zip64
archive means that the real value is elsewhere.
-}
endOfCentralDirectory : Decoder (Maybe ( Int, Int ))
endOfCentralDirectory =
    Decode.unsignedInt32 LE
        |> Decode.andThen
            (\signature ->
                if signature /= 0x06054B50 then
                    Decode.succeed Nothing

                else
                    Decode.map5
                        (\disk cdDisk onDisk total ( _, offset ) ->
                            if disk /= 0 || cdDisk /= 0 || onDisk /= total || total == 0xFFFF || offset == 0xFFFFFFFF then
                                Nothing

                            else
                                Just ( total, offset )
                        )
                        (Decode.unsignedInt16 LE)
                        (Decode.unsignedInt16 LE)
                        (Decode.unsignedInt16 LE)
                        (Decode.unsignedInt16 LE)
                        (Decode.map2 Tuple.pair (Decode.unsignedInt32 LE) (Decode.unsignedInt32 LE))
            )



-- ====== CENTRAL DIRECTORY ======


{-| What a central directory header says about one entry.

`method` is the number of the compression method, `compressedSize` is in bytes,
and `localOffset` is where the entry's local header starts, counted from the
start of the archive.

-}
type alias CentralEntry =
    { method : Int
    , compressedSize : Int
    , localOffset : Int
    , name : String
    }


{-| Produces the decoder for one step of the loop over the central directory,
where `n` headers are still to be read and `acc` holds those already read, most
recent first. The loop ends with the headers in the directory's order.
-}
centralEntryStep : ( Int, List CentralEntry ) -> Decoder (Step ( Int, List CentralEntry ) (List CentralEntry))
centralEntryStep ( n, acc ) =
    if n <= 0 then
        Decode.succeed (Done (List.reverse acc))

    else
        centralEntry |> Decode.map (\entry -> Loop ( n - 1, entry :: acc ))


{-| A decoder for one central directory header: 46 bytes, then the name, extra
field and comment.

It fails on a wrong signature, and when a size or the offset is the largest
number its field holds, which in a Zip64 archive means that the real value is
elsewhere.

-}
centralEntry : Decoder CentralEntry
centralEntry =
    Decode.unsignedInt32 LE
        |> Decode.andThen
            (\signature ->
                if signature /= 0x02014B50 then
                    Decode.fail

                else
                    -- version made by, version needed, flags
                    skip 6
                        |> Decode.andThen (\_ -> Decode.unsignedInt16 LE)
                        |> Decode.andThen
                            (\method ->
                                -- time, date, crc-32
                                skip 8
                                    |> Decode.andThen (\_ -> Decode.map2 Tuple.pair (Decode.unsignedInt32 LE) (Decode.unsignedInt32 LE))
                                    |> Decode.andThen
                                        (\( compressedSize, size ) ->
                                            Decode.map3 (\a b c -> ( a, b, c ))
                                                (Decode.unsignedInt16 LE)
                                                (Decode.unsignedInt16 LE)
                                                (Decode.unsignedInt16 LE)
                                                |> Decode.andThen
                                                    (\( nameLength, extraLength, commentLength ) ->
                                                        -- disk number start, internal and external attributes
                                                        skip 8
                                                            |> Decode.andThen (\_ -> Decode.unsignedInt32 LE)
                                                            |> Decode.andThen
                                                                (\localOffset ->
                                                                    Decode.bytes nameLength
                                                                        |> Decode.andThen
                                                                            (\nameBytes ->
                                                                                skip (extraLength + commentLength)
                                                                                    |> Decode.andThen
                                                                                        (\_ ->
                                                                                            if compressedSize == 0xFFFFFFFF || size == 0xFFFFFFFF || localOffset == 0xFFFFFFFF then
                                                                                                Decode.fail

                                                                                            else
                                                                                                Decode.succeed
                                                                                                    { method = method
                                                                                                    , compressedSize = compressedSize
                                                                                                    , localOffset = localOffset
                                                                                                    , name = Utf8.decode nameBytes
                                                                                                    }
                                                                                        )
                                                                            )
                                                                )
                                                    )
                                        )
                            )
            )



-- ====== ENTRY DATA ======


{-| Returns the entry a central directory header describes, with its data taken
from `archive` and decompressed, or `Nothing` if the local header or the data
cannot be read or the compression method is neither stored nor deflated.

The data starts after the local header. That header has a name and an extra field
of its own, whose lengths may differ from the central directory's, so its length
is read from it.

-}
readEntry : Bytes -> CentralEntry -> Maybe Entry
readEntry archive entry =
    decodeAt entry.localOffset localHeader archive
        |> Maybe.andThen
            (\headerLength ->
                decodeAt (entry.localOffset + headerLength) (Decode.bytes entry.compressedSize) archive
            )
        |> Maybe.andThen
            (\raw ->
                case entry.method of
                    0 ->
                        Just raw

                    8 ->
                        Flate.inflate raw

                    _ ->
                        Nothing
            )
        |> Maybe.map (\data -> { name = entry.name, data = data })


{-| A decoder for the length in bytes of a local header: 30 bytes and the name
and extra field that follow them. It fails on a wrong signature.
-}
localHeader : Decoder Int
localHeader =
    Decode.unsignedInt32 LE
        |> Decode.andThen
            (\signature ->
                if signature /= 0x04034B50 then
                    Decode.fail

                else
                    skip 22
                        |> Decode.andThen (\_ -> Decode.map2 (\n e -> 30 + n + e) (Decode.unsignedInt16 LE) (Decode.unsignedInt16 LE))
            )



-- ====== HELPERS ======


{-| Runs `decoder` on the bytes from `offset` on, giving `Nothing` if it fails or
if `offset` is outside `bytes`.
-}
decodeAt : Int -> Decoder a -> Bytes -> Maybe a
decodeAt offset decoder bytes =
    if offset < 0 || offset > Bytes.width bytes then
        Nothing

    else
        Decode.decode (skip offset |> Decode.andThen (\_ -> decoder)) bytes


{-| Produces a decoder that skips `n` bytes.
-}
skip : Int -> Decoder ()
skip n =
    Decode.bytes n |> Decode.map (\_ -> ())


{-| Applies `f` to each element, giving `Nothing` if any result is `Nothing`.
-}
traverse : (a -> Maybe b) -> List a -> Maybe (List b)
traverse f list =
    List.foldr (\x acc -> Maybe.map2 (::) (f x) acc) (Just []) list
