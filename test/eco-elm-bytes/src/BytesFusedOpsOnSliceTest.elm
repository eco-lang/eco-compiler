module BytesFusedOpsOnSliceTest exposing (main)

{-| `Bytes` cut from a larger buffer with `Bytes.Decode.bytes` can be stored natively as a slice,
which refers to the buffer's bytes, and not as a buffer of its own. The test is meant to guard a
fused decoder, one that the compiler turns into direct reads, when its input is a slice. It does
not check this: in the program eco compiles, the `map2` on the slice is not fused, and the
runtime's own decoder runs it.

The buffer is 50 bytes: the big-endian 16-bit values 258 and 772, then 46 zero bytes. Its first 40
bytes are cut off, which is long enough for a slice, and a `map2` of two `unsignedInt16 BE` reads
is run on them. The result must be `258 * 10000 + 772`, which is 2580772.

The slice starts at the start of the buffer, so a decoder that ignored a slice's offset would
still pass.

-}

-- CHECK: fused_pair: 2580772

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


main =
    let
        buffer =
            E.encode
                (E.sequence
                    (E.unsignedInt16 BE 258
                        :: E.unsignedInt16 BE 772
                        :: List.repeat 46 (E.unsignedInt8 0)
                    )
                )

        decoder =
            D.map2 (\a b -> a * 10000 + b) (D.unsignedInt16 BE) (D.unsignedInt16 BE)

        pair =
            D.decode (D.bytes 40) buffer
                |> Maybe.andThen (\s -> D.decode decoder s)
                |> Maybe.withDefault -1

        _ =
            Debug.log "fused_pair" pair
    in
    text "done"
