module EncodeInlinedLetTest exposing (main)

{-| A fused `Bytes.Encode.encode` of an encoder function whose body binds lets, called directly
rather than through `List.map`.

`encodeHeader` reads `let packed = ...` in a write; `encodeBumped` first destructures
`let (Header h) = bump header`, whose path names a generated variable, then binds `packed` from it.
`halves` binds a Float `let` of the same name `packed`, which neither encoder may pick up.

## eco

Fusion looks through the lets of an inlined encoder function to find its writes, so the write that
reads `packed` must still get its binding (`letInNode` in
compiler/src/Compiler/GenerateMlir/BytesFusion/Reify.elm).

-}

-- CHECK: plain: Just (258,1000)
-- CHECK: bumped: Just (772,2001)
-- CHECK: halves: [0.5,1.5]

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


{-| The value to encode: `kind` and `flags` are packed into 16 bits, and `size` takes 32.
-}
type Header
    = Header { kind : Int, flags : Int, size : Int }


{-| Encodes a header, with a `let` that one write reads.
-}
encodeHeader : Header -> E.Encoder
encodeHeader (Header h) =
    let
        packed =
            h.kind * 256 + h.flags
    in
    E.sequence [ E.unsignedInt16 BE packed, E.unsignedInt32 BE h.size ]


{-| Adds 1 to the size.
-}
bump : Header -> Header
bump (Header h) =
    Header { h | size = h.size + 1 }


{-| Encodes the bumped header, with a destructuring `let` before the one that the write reads.
-}
encodeBumped : Header -> E.Encoder
encodeBumped header =
    let
        (Header h) =
            bump header

        packed =
            h.kind * 256 + h.flags
    in
    E.sequence [ E.unsignedInt16 BE packed, E.unsignedInt32 BE h.size ]


{-| Halves each number, through a Float `let` also named `packed`.
-}
halves : List Float -> List Float
halves xs =
    List.map
        (\x ->
            let
                packed =
                    x / 2
            in
            packed
        )
        xs


{-| Reads back the packed 16 bits and the size.
-}
decodeHeader : Bytes -> Maybe ( Int, Int )
decodeHeader bytes =
    D.decode (D.map2 Tuple.pair (D.unsignedInt16 BE) (D.unsignedInt32 BE)) bytes


main =
    let
        _ =
            Debug.log "plain" (decodeHeader (E.encode (encodeHeader (Header { kind = 1, flags = 2, size = 1000 }))))

        _ =
            Debug.log "bumped" (decodeHeader (E.encode (encodeBumped (Header { kind = 3, flags = 4, size = 2000 }))))

        _ =
            Debug.log "halves" (halves [ 1, 3 ])
    in
    text ""
