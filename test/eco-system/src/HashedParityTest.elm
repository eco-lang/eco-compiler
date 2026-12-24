module HashedParityTest exposing (main)

{-| Checks that the hash follows `==` and stops at the same limits on every host. The JavaScript
kernel has a hash of its own, so it could differ from the native one in either without an error.

  - The `bytes` lines log `==` on two Bytes and `==` on their `Hashed`, which must agree. In
    `bytesWindow` one of them is a part of a larger buffer that does not start at its first byte.
  - The other lines compare the hashes of two unequal values. A hash reads at most 256 list
    elements or Dict or SeqDict entries, so a difference near element 20 changes it and one near
    element 300 does not. Element 20 is also past the 16 levels of nesting at which a hash stops:
    a hash that counted each list cell as a level would miss it. In `hashedInListSameHash` the
    elements are `Hashed`.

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


{-| Returns the result of `==` on the two values, and of `==` on their `Hashed`.
-}
both : a -> a -> List Bool
both a b =
    [ a == b, hashed a == hashed b ]


{-| Returns Bytes with the given values.
-}
bytesOf : List Int -> Bytes
bytesOf xs =
    Encode.encode (Encode.sequence (List.map Encode.unsignedInt8 xs))


{-| Returns the `n` bytes that follow the first `skip` of `bytes`, read with `Bytes.Decode.bytes`.
-}
dropBytes : Int -> Int -> Bytes -> Bytes
dropBytes skip n bytes =
    Decode.decode (Decode.map2 (\_ b -> b) (Decode.bytes skip) (Decode.bytes n)) bytes
        |> Maybe.withDefault bytes


{-| Returns `List.range 0 399` with element `i` replaced by -1.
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


{-| Returns whether the two values, which need not be equal, have the same hash.
-}
sameHash : a -> a -> Bool
sameHash a b =
    TestHash.hash a == TestHash.hash b


{-| Logs what the `CHECK` lines compare.
-}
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
