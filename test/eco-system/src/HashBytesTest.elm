module HashBytesTest exposing (main)

{-| Checks that Bytes which are equal by `==` have the same hash, whatever form they are stored in.
Without that, a `SeqDict` with Bytes as keys could miss a key it holds.

The two values have the same 64 bytes. One is a whole buffer. The other is decoded out of a larger
buffer with `Bytes.Decode.bytes`, which natively gives a slice of that buffer for 32 bytes or more.
The checks are that they are equal, that their hashes are, and that a `SeqDict` keyed by the first
finds the second.

-}

-- CHECK: equal: True
-- CHECK: sameHash: True
-- CHECK: inDict: True

import Bytes exposing (Bytes)
import Bytes.Decode as Decode
import Bytes.Encode as Encode
import SeqDict
import System
import Task
import TestHash


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| Returns the encoders of 64 bytes that depend on `seed`.
-}
payload : Int -> List Encode.Encoder
payload seed =
    List.map (\i -> Encode.unsignedInt8 (modBy 256 (i * 37 + seed))) (List.range 0 63)


{-| Logs what the `CHECK` lines compare.
-}
report : () -> ()
report () =
    let
        whole : Bytes
        whole =
            Encode.encode (Encode.sequence (payload 5))

        larger : Bytes
        larger =
            Encode.encode (Encode.sequence (List.map Encode.unsignedInt8 (List.range 1 8) ++ payload 5))

        slice : Bytes
        slice =
            Decode.decode (Decode.map2 (\_ b -> b) (Decode.bytes 8) (Decode.bytes 64)) larger
                |> Maybe.withDefault whole

        dict =
            SeqDict.singleton whole "found"

        _ =
            Debug.log "equal" (whole == slice)

        _ =
            Debug.log "sameHash" (TestHash.hash whole == TestHash.hash slice)

        _ =
            Debug.log "inDict" (SeqDict.get slice dict == Just "found")
    in
    ()
