module BytesLoopFusionReversedTest exposing (main)

{-| A count-based `Bytes.Decode.loop` that ends with `Done (List.reverse acc)` decodes four 16-bit numbers in order.


## eco

Checks that such a loop is fused. The inliner leaves `succeed` as `Decoder (\_v0 offset -> ...)`, with a parameter that has the name of
the step function's own, and the list is a part of that one. A matcher that no longer knows the list there gives up the
fusion, and the output is still right: only the CHECK-MLIR line, a bounds check of fused code, shows it.

-}

-- CHECK: decoded: Just [1,2,3,4]
-- CHECK-MLIR: eco.span.require

import Bytes exposing (Bytes, Endianness(..))
import Bytes.Decode as D
import Bytes.Encode as E
import Html


decode : Bytes -> Maybe (List Int)
decode bytes =
    D.decode
        (D.loop ( 4, [] )
            (\( n, acc ) ->
                if n <= 0 then
                    D.succeed (D.Done (List.reverse acc))

                else
                    D.map (\x -> D.Loop ( n - 1, x :: acc )) (D.unsignedInt16 LE)
            )
        )
        bytes


main =
    let
        _ =
            Debug.log "decoded" (decode (E.encode (E.sequence (List.map (E.unsignedInt16 LE) [ 1, 2, 3, 4 ]))))
    in
    Html.text "done"
