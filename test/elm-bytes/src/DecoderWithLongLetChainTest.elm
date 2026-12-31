module DecoderWithLongLetChainTest exposing (main)

{-| Checks that a decoder whose `andThen` callback has a chain of forty `let`s, each reading the one before twice, compiles at all.

To join the decoder into one loop over the bytes, the compiler looks through such definitions. If it puts each in place of its two uses, the
work and the code double with every `let`, and forty of them are never done.

-}

-- CHECK: from input: Just 658
-- CHECK: from outside: Just 882

import Bytes exposing (Bytes)
import Bytes.Decode as D
import Bytes.Encode as E
import Html


input : Bytes
input =
    E.encode (E.sequence (List.map E.unsignedInt8 (List.range 1 200)))


{-| The chain starts from a decoded byte.
-}
fromInput : Int -> Maybe Int
fromInput k =
    D.decode
        (D.andThen
            (\b ->
                let
                    a0 =
                        modBy 7 (k + b)

                    a1 =
                        modBy 1000 (a0 + a0)

                    a2 =
                        modBy 1000 (a1 + a1)

                    a3 =
                        modBy 1000 (a2 + a2)

                    a4 =
                        modBy 1000 (a3 + a3)

                    a5 =
                        modBy 1000 (a4 + a4)

                    a6 =
                        modBy 1000 (a5 + a5)

                    a7 =
                        modBy 1000 (a6 + a6)

                    a8 =
                        modBy 1000 (a7 + a7)

                    a9 =
                        modBy 1000 (a8 + a8)

                    a10 =
                        modBy 1000 (a9 + a9)

                    a11 =
                        modBy 1000 (a10 + a10)

                    a12 =
                        modBy 1000 (a11 + a11)

                    a13 =
                        modBy 1000 (a12 + a12)

                    a14 =
                        modBy 1000 (a13 + a13)

                    a15 =
                        modBy 1000 (a14 + a14)

                    a16 =
                        modBy 1000 (a15 + a15)

                    a17 =
                        modBy 1000 (a16 + a16)

                    a18 =
                        modBy 1000 (a17 + a17)

                    a19 =
                        modBy 1000 (a18 + a18)

                    a20 =
                        modBy 1000 (a19 + a19)

                    a21 =
                        modBy 1000 (a20 + a20)

                    a22 =
                        modBy 1000 (a21 + a21)

                    a23 =
                        modBy 1000 (a22 + a22)

                    a24 =
                        modBy 1000 (a23 + a23)

                    a25 =
                        modBy 1000 (a24 + a24)

                    a26 =
                        modBy 1000 (a25 + a25)

                    a27 =
                        modBy 1000 (a26 + a26)

                    a28 =
                        modBy 1000 (a27 + a27)

                    a29 =
                        modBy 1000 (a28 + a28)

                    a30 =
                        modBy 1000 (a29 + a29)

                    a31 =
                        modBy 1000 (a30 + a30)

                    a32 =
                        modBy 1000 (a31 + a31)

                    a33 =
                        modBy 1000 (a32 + a32)

                    a34 =
                        modBy 1000 (a33 + a33)

                    a35 =
                        modBy 1000 (a34 + a34)

                    a36 =
                        modBy 1000 (a35 + a35)

                    a37 =
                        modBy 1000 (a36 + a36)

                    a38 =
                        modBy 1000 (a37 + a37)

                    a39 =
                        modBy 1000 (a38 + a38)

                    a40 =
                        modBy 1000 (a39 + a39)
                in
                D.map (\c -> c + a40) D.unsignedInt8
            )
            D.unsignedInt8
        )
        input


{-| The chain starts from a value known before decoding.
-}
fromOutside : Int -> Maybe Int
fromOutside k =
    D.decode
        (D.andThen
            (\b ->
                let
                    a0 =
                        modBy 7 (k + 1)

                    a1 =
                        modBy 1000 (a0 + a0)

                    a2 =
                        modBy 1000 (a1 + a1)

                    a3 =
                        modBy 1000 (a2 + a2)

                    a4 =
                        modBy 1000 (a3 + a3)

                    a5 =
                        modBy 1000 (a4 + a4)

                    a6 =
                        modBy 1000 (a5 + a5)

                    a7 =
                        modBy 1000 (a6 + a6)

                    a8 =
                        modBy 1000 (a7 + a7)

                    a9 =
                        modBy 1000 (a8 + a8)

                    a10 =
                        modBy 1000 (a9 + a9)

                    a11 =
                        modBy 1000 (a10 + a10)

                    a12 =
                        modBy 1000 (a11 + a11)

                    a13 =
                        modBy 1000 (a12 + a12)

                    a14 =
                        modBy 1000 (a13 + a13)

                    a15 =
                        modBy 1000 (a14 + a14)

                    a16 =
                        modBy 1000 (a15 + a15)

                    a17 =
                        modBy 1000 (a16 + a16)

                    a18 =
                        modBy 1000 (a17 + a17)

                    a19 =
                        modBy 1000 (a18 + a18)

                    a20 =
                        modBy 1000 (a19 + a19)

                    a21 =
                        modBy 1000 (a20 + a20)

                    a22 =
                        modBy 1000 (a21 + a21)

                    a23 =
                        modBy 1000 (a22 + a22)

                    a24 =
                        modBy 1000 (a23 + a23)

                    a25 =
                        modBy 1000 (a24 + a24)

                    a26 =
                        modBy 1000 (a25 + a25)

                    a27 =
                        modBy 1000 (a26 + a26)

                    a28 =
                        modBy 1000 (a27 + a27)

                    a29 =
                        modBy 1000 (a28 + a28)

                    a30 =
                        modBy 1000 (a29 + a29)

                    a31 =
                        modBy 1000 (a30 + a30)

                    a32 =
                        modBy 1000 (a31 + a31)

                    a33 =
                        modBy 1000 (a32 + a32)

                    a34 =
                        modBy 1000 (a33 + a33)

                    a35 =
                        modBy 1000 (a34 + a34)

                    a36 =
                        modBy 1000 (a35 + a35)

                    a37 =
                        modBy 1000 (a36 + a36)

                    a38 =
                        modBy 1000 (a37 + a37)

                    a39 =
                        modBy 1000 (a38 + a38)

                    a40 =
                        modBy 1000 (a39 + a39)
                in
                D.map (\c -> c + a40) D.unsignedInt8
            )
            D.unsignedInt8
        )
        input


main : Html.Html msg
main =
    let
        _ =
            Debug.log "from input" (fromInput 5)

        _ =
            Debug.log "from outside" (fromOutside 4)
    in
    Html.text ""
