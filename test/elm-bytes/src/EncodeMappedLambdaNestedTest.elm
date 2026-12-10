module EncodeMappedLambdaNestedTest exposing (main)

{-| A fused `Bytes.Encode.sequence (List.map f xs)` whose item lambda binds a `let` that a nested
closure reads: `scale` is read inside the `List.foldl` callback that computes the written value.

## eco

The fused path compiles the item's writes from its body, and the closure that defines the lambda
must be generated too (PR #54 part 1). Substituting `scale` into the nested callback
(`Reify.inlineSpineLets`) would change that callback's body but not its lambda id, so generating the
lambda as written as well would give one id two bodies (MONO_019); binding `scale` around the write
instead leaves the callback as written (plans/fused-encoder-item-bindings.md).

-}

-- CHECK: sums: [12,24]

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Html exposing (text)


type alias Item =
    { k : Int, vs : List Int }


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
