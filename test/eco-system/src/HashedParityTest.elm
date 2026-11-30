module HashedParityTest exposing (main)

{-| `Hash.hashed` follows `==` on JavaScript as it does natively, and its walk stops at the native
bounds (src/Eco/Kernel/FNV.js; runtime/src/allocator/ValueHash.cpp).

  - Bytes: `==` and the hash read the bytes, through a window's own offset (`Bytes.Decode.bytes`).
  - A list's elements count one level and one item each, so element 20 counts (the JavaScript walk
    used to stop 16 cons cells down) and element 300 does not (256 items in all). A `Dict` and a
    `SeqDict` stop after 256 entries too. Each line compares the hashes of two unequal values.

-}

-- CHECK: bytesDifferent: [False,False]
-- CHECK: bytesWindow: [True,True]
-- CHECK: bytesEmpty: [False,False]
-- CHECK: listEarlySameHash: False
-- CHECK: listLateSameHash: True
-- CHECK: hashedInListSameHash: False
-- CHECK: dictEarlySameHash: False
-- CHECK: dictLateSameHash: True
-- CHECK: seqDictEarlySameHash: False
-- CHECK: seqDictLateSameHash: True

import Bytes exposing (Bytes)
import Bytes.Decode as Decode
import Bytes.Encode as Encode
import Dict
import Hash exposing (hashed)
import SeqDict
import System
import Task
import TestHash


main : Platform.Program System.Environment () ()
main =
    System.simpleProgram (\_ -> Task.succeed (report ()))


{-| `==` on the two values, and `==` on their `Hashed`.
-}
both : a -> a -> List Bool
both a b =
    [ a == b, hashed a == hashed b ]


bytesOf : List Int -> Bytes
bytesOf xs =
    Encode.encode (Encode.sequence (List.map Encode.unsignedInt8 xs))


{-| The last `n` bytes of `bytes`, as a window on its buffer.
-}
dropBytes : Int -> Int -> Bytes -> Bytes
dropBytes skip n bytes =
    Decode.decode (Decode.map2 (\_ b -> b) (Decode.bytes skip) (Decode.bytes n)) bytes
        |> Maybe.withDefault bytes


{-| `List.range 0 399` with element `i` replaced by -1.
-}
changedAt : Int -> List Int
changedAt i =
    List.indexedMap
        (\j x ->
            if j == i then
                -1

            else
                x
        )
        (List.range 0 399)


sameHash : a -> a -> Bool
sameHash a b =
    TestHash.hash a == TestHash.hash b


report : () -> ()
report () =
    let
        payload =
            List.range 0 39

        _ =
            Debug.log "bytesDifferent" (both (bytesOf payload) (bytesOf (List.reverse payload)))

        _ =
            Debug.log "bytesWindow" (both (bytesOf payload) (dropBytes 8 40 (bytesOf (List.range 1 8 ++ payload))))

        _ =
            Debug.log "bytesEmpty" (both (bytesOf []) (bytesOf [ 0 ]))

        _ =
            Debug.log "listEarlySameHash" (sameHash (changedAt 20) (changedAt 21))

        _ =
            Debug.log "listLateSameHash" (sameHash (changedAt 300) (changedAt 301))

        hashedList i =
            List.map hashed (changedAt i)

        _ =
            Debug.log "hashedInListSameHash" (sameHash (hashedList 20) (hashedList 21))

        dictOf i =
            Dict.fromList (List.map (\k -> ( k, k )) (changedAt i))

        _ =
            Debug.log "dictEarlySameHash" (sameHash (dictOf 20) (dictOf 21))

        _ =
            Debug.log "dictLateSameHash" (sameHash (dictOf 300) (dictOf 301))

        seqDictOf i =
            SeqDict.fromList (List.indexedMap (\k v -> ( k, v )) (changedAt i))

        _ =
            Debug.log "seqDictEarlySameHash" (sameHash (seqDictOf 20) (seqDictOf 21))

        _ =
            Debug.log "seqDictLateSameHash" (sameHash (seqDictOf 300) (seqDictOf 301))
    in
    ()
