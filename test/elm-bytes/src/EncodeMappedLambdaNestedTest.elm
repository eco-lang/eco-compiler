module EncodeMappedLambdaNestedTest exposing (main)

{-| A fused `Bytes.Encode.sequence (List.map f xs)` whose item lambda binds a `let` that a nested
closure reads: `scale` is read inside the `List.foldl` callback that computes the written value.

## eco

The fused path compiles the item's writes from its body, and the closure that defines the lambda
must be generated too, so the nested callback is reached from both. One lambda id must identify one
body. Substituting `scale` into the callback for the fused path would change its body but not its
id, and one id would then have two bodies. `letInNode`
(compiler/src/Compiler/GenerateMlir/BytesFusion/Reify.elm) binds `scale` around the write instead
and leaves the callback as written.

-}

-- CHECK: sums: [12,24]

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


{-| One element of the encoded list. It is written as one number, the sum of `vs` times twice `k`.
-}
type alias Item =
    { k : Int, vs : List Int }


{-| Encodes each item as 32 bits, with a lambda written at the `List.map` call.
-}
encodeItems : List Item -> Bytes
encodeItems items =
    E.encode
        (E.sequence
            (List.map
                (\item ->
                    let
                        scale =
                            item.k * 2
                    in
                    E.unsignedInt32 BE (List.foldl (\v acc -> acc + v * scale) 0 item.vs)
                )
                items
            )
        )


{-| Reads back two 32-bit numbers, or gives `[]` if the decode fails.
-}
decodeTwo : Bytes -> List Int
decodeTwo bytes =
    D.decode (D.map2 (\a b -> [ a, b ]) (D.unsignedInt32 BE) (D.unsignedInt32 BE)) bytes
        |> Maybe.withDefault []


main =
    let
        _ =
            Debug.log "sums" (decodeTwo (encodeItems [ { k = 1, vs = [ 1, 2, 3 ] }, { k = 3, vs = [ 4 ] } ]))
    in
    text ""
