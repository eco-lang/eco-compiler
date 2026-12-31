module BytesFusionDecoderArgumentOnceTest exposing (main)

{-| The arguments of a decoder are evaluated once.

`run` gives `D.string` a length that a function computes, and `runLet` gives a decoder a length bound by a `let` around it and reads
that again in a callback. The function logs, so the output shows how often it ran.


## eco

A fused `Bytes.decode` is found by looking into the decoder argument after the argument was compiled. Inlining `D.string` leaves a
`let` for the length in it, whose value the fused code must take over: a second evaluation gives the right result, and only
the log shows it.

-}

-- CHECK: slow: 25
-- CHECK-NEXT: slow: 45
-- CHECK-NEXT: argument: Just "hello"
-- CHECK-NEXT: slow: 23
-- CHECK-NEXT: slow: 43
-- CHECK-NEXT: let: Just ("hel",111)
-- CHECK-MLIR: eco.string.utf8_decode

import Bytes exposing (Bytes)
import Bytes.Decode as D
import Bytes.Encode as E
import Html


slow : Int -> Int
slow n =
    if n > 40 then
        n

    else
        slow (Debug.log "slow" (n + 20))


run : Int -> Bytes -> Maybe String
run k bytes =
    D.decode (D.string (slow k - 40)) bytes


runLet : Int -> Bytes -> Maybe ( String, Int )
runLet k bytes =
    let
        length =
            slow k - 40
    in
    D.decode (D.map2 (\s n -> ( s, n + length )) (D.string length) D.unsignedInt8) bytes


main =
    let
        bytes =
            E.encode (E.string "hello world")

        _ =
            Debug.log "argument" (run 5 bytes)

        _ =
            Debug.log "let" (runLet 3 bytes)
    in
    Html.text "done"
