module Compiler.GenerateMlir.Bundle exposing
    ( Fragment, encodeFragment, encode
    , magic, formatVersion
    )

{-| The bytecode of one part of a program can be kept from one build to the next
only if it does not depend on the other parts. This module encodes each part
separately, and defines the file that holds them all.

The parts are the output units of `Compiler.GenerateMlir.Units`. A _fragment_ is
one unit encoded as an MLIR bytecode module of its own, with its own string, type
and attribute tables. A fragment can be parsed alone, but it need not pass MLIR's
verifier alone, because it may refer to symbols that other fragments define. A
_bundle_ is a file of fragments behind an index.

The reader is the back end's `eco::loadProgramModule`
(runtime/src/codegen/EcoProgramModule.h). It moves the top-level ops of the
fragments into one module, in the order of the bundle. Where fragments define
the same symbol, it keeps the first op and fails if another differs from it in
more than source locations.

The file, with its integers little-endian:

    "ECOB"                      4 bytes
    version                     u32, `formatVersion`
    nUnits                      u32
    per fragment, in the order given to `encode`:
        kind                    u32  (the `Units.UnitId`'s first component)
        bucket                  u32  (its third)
        nameLength              u32
        name                    nameLength bytes of UTF-8 (its second)
        offset                  u64  from the start of the file
        length                  u64
        hash                    16 bytes, `Eco.Hash.bytes128` of the fragment's bytes
    zero bytes to a multiple of 8
    the fragments, each followed by zero bytes to a multiple of 8

The file's contents depend only on the fragments and their order. The reader
does not compare a fragment with its hash.

@docs Fragment, encodeFragment, encode
@docs magic, formatVersion

-}

import Bytes exposing (Bytes)
import Bytes.Encode as BE
import Compiler.GenerateMlir.Units as Units
import Eco.Hash
import Mlir.Bytecode.StreamEncode as StreamEncode
import Mlir.Loc as Loc
import Mlir.Mlir exposing (MlirOp)


{-| One unit's fragment: the unit's id, its bytecode module, and the hash of the
module's bytes, in the hexadecimal digits of `Eco.Hash.bytes128`.
-}
type alias Fragment =
    { unit : Units.UnitId
    , bytes : Bytes
    , hash : String
    }


{-| The first four bytes of a bundle, by which the reader tells one from a single
MLIR module.
-}
magic : String
magic =
    "ECOB"


{-| The version of the bundle format this module writes. The reader refuses a
bundle with any version but the one it knows, so the two must change together.
-}
formatVersion : Int
formatVersion =
    1


{-| Encodes `ops`, the top-level ops of the unit `unit`, as one bytecode module
with tables of its own, and hashes it.
-}
encodeFragment : Units.UnitId -> List MlirOp -> Fragment
encodeFragment unit ops =
    let
        bytes =
            StreamEncode.assembleModule "eco" (StreamEncode.collectAndEncodeOps ops StreamEncode.emptyStreamTables) Loc.unknown
    in
    { unit = unit, bytes = bytes, hash = Eco.Hash.bytes128 bytes }


{-| Returns the bundle of `fragments`, in the order given, in the format the
module docstring describes.
-}
encode : List Fragment -> Bytes
encode fragments =
    let
        entrySize { unit } =
            let
                ( _, name, _ ) =
                    unit
            in
            12 + BE.getStringWidth name + 8 + 8 + 16

        headerSize =
            align8 (12 + List.sum (List.map entrySize fragments))

        ( revEntries, revBodies, _ ) =
            List.foldl
                (\frag ( entries, bodies, offset ) ->
                    let
                        ( kind, name, bucket ) =
                            frag.unit

                        bytes =
                            frag.bytes

                        len =
                            Bytes.width bytes

                        padded =
                            align8 len
                    in
                    ( indexEntry kind name bucket offset len frag.hash :: entries
                    , padding (padded - len) :: BE.bytes bytes :: bodies
                    , offset + padded
                    )
                )
                ( [], [], headerSize )
                fragments

        indexSize =
            12 + List.sum (List.map entrySize fragments)
    in
    BE.encode
        (BE.sequence
            (BE.string magic
                :: u32 formatVersion
                :: u32 (List.length fragments)
                :: List.reverse revEntries
                ++ padding (headerSize - indexSize)
                :: List.reverse revBodies
            )
        )


{-| Produces the encoder for one fragment's index entry: its unit's kind, name and
bucket, the offset and length of its bytes in the file, and its hash.
-}
indexEntry : Int -> String -> Int -> Int -> Int -> String -> BE.Encoder
indexEntry kind name bucket offset len hashHex =
    BE.sequence
        [ u32 kind
        , u32 bucket
        , u32 (BE.getStringWidth name)
        , BE.string name
        , u64 offset
        , u64 len
        , hexBytes hashHex
        ]


{-| Produces the encoder for `n` as four bytes, the low byte first.
-}
u32 : Int -> BE.Encoder
u32 n =
    BE.unsignedInt32 Bytes.LE n


{-| Produces the encoder for `n`, which must not be negative, as eight bytes, the
low byte first.
-}
u64 : Int -> BE.Encoder
u64 n =
    BE.sequence [ u32 (modBy 4294967296 n), u32 (n // 4294967296) ]


{-| Produces the encoder for the bytes that `hex` spells, two hexadecimal digits a
byte.

The digits `a` to `f` must be in lower case: any other character that is not a
decimal digit is read as 0. The last digit of an odd number of them is dropped.

-}
hexBytes : String -> BE.Encoder
hexBytes hex =
    let
        digit c =
            let
                code =
                    Char.toCode c
            in
            if code >= 48 && code <= 57 then
                code - 48

            else if code >= 97 && code <= 102 then
                code - 87

            else
                0

        go chars acc =
            case chars of
                hi :: lo :: rest ->
                    go rest (BE.unsignedInt8 (digit hi * 16 + digit lo) :: acc)

                _ ->
                    List.reverse acc
    in
    BE.sequence (go (String.toList hex) [])


{-| Produces the encoder for `n` zero bytes.
-}
padding : Int -> BE.Encoder
padding n =
    BE.sequence (List.repeat n (BE.unsignedInt8 0))


{-| Returns the smallest multiple of 8 that is not below `n`, for an `n` that is not
negative.
-}
align8 : Int -> Int
align8 n =
    ((n + 7) // 8) * 8
