module Compiler.GenerateMlir.Bundle exposing
    ( Fragment, encodeFragment, encode
    , magic, formatVersion
    )

{-| The front end's bytecode output as a _bundle_ of fragments
(plans/incremental-front-end-04-mlir-fragment-cache.md, "The output: a
bundle", step C2).

Each output unit (`Compiler.GenerateMlir.Units`) is encoded as one MLIR
bytecode module of its own, a _fragment_, with its own string, type and
attribute tables. A fragment parses on its own but does not verify on its own:
calls into other units have no local declaration. The back end's loader
(`eco::loadProgramModule`, runtime/src/codegen/EcoProgramModule.h) splices the
fragments' top-level ops into one module in bundle order, keeping the first of
the copies of a kernel declaration, type descriptor or re-queued lambda that
several units carry, and verifies the result once.

The file, all integers little-endian:

    "ECOB"                      4 bytes
    version                     u32, `formatVersion`
    nUnits                      u32
    per unit, in unit order (`Units.UnitId`, the link unit last):
        kind                    u32  (the UnitId's first component)
        bucket                  u32  (its third)
        nameLength              u32
        name                    nameLength bytes of UTF-8 (its second)
        offset                  u64  from the start of the file
        length                  u64
        hash                    16 bytes, `Eco.Hash.bytes128` of the fragment's bytes
    zero bytes to a multiple of 8
    the fragments, each starting at a multiple of 8, zero bytes between

The header holds no timestamp, path, cache key or stamp, so the bundle is a
pure function of the fragments (P9), and a build with the fragment cache on,
off or on the JS host writes the same file. The fragment hash is for the front
end; the back end recomputes what it keys on.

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


{-| One unit's fragment: its id, its bytecode module, and the hash of the
module's bytes (`Eco.Hash.bytes128`).
-}
type alias Fragment =
    { unit : Units.UnitId
    , bytes : Bytes
    , hash : String
    }


{-| The first four bytes of a bundle. -}
magic : String
magic =
    "ECOB"


{-| The version of the bundle format this module writes. -}
formatVersion : Int
formatVersion =
    1


{-| Encodes the ops of the unit `unit` as one bytecode module, with encoder
tables of its own.
-}
encodeFragment : Units.UnitId -> List MlirOp -> Fragment
encodeFragment unit ops =
    let
        bytes =
            StreamEncode.assembleModule "eco" (StreamEncode.collectAndEncodeOps ops StreamEncode.emptyStreamTables) Loc.unknown
    in
    { unit = unit, bytes = bytes, hash = Eco.Hash.bytes128 bytes }


{-| The bundle of `fragments`, which are in unit order. -}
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


u32 : Int -> BE.Encoder
u32 n =
    BE.unsignedInt32 Bytes.LE n


u64 : Int -> BE.Encoder
u64 n =
    BE.sequence [ u32 (modBy 4294967296 n), u32 (n // 4294967296) ]


{-| The bytes a string of hex digits spells, two digits a byte. -}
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


padding : Int -> BE.Encoder
padding n =
    BE.sequence (List.repeat n (BE.unsignedInt8 0))


align8 : Int -> Int
align8 n =
    ((n + 7) // 8) * 8
